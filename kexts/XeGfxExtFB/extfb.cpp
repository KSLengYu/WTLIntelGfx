// Copyright (c) 2026 KSLengYu
// SPDX-License-Identifier: MIT
/*
 * XeGfxIntelExtFramebuffer: standalone non-IONDRV IOFramebuffer for Display 14
 * external DisplayPort output on Pipe B/C via XeGfxExtDisplay nub.
 *
 * Class name intentionally contains "Intel" so CoreDisplay identifies the GPU
 * vendor and pairs it with XeGfxAGDC / XeGfxAccel for IOPresentment.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOSubMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/graphics/IOFramebuffer.h>
#include <IOKit/graphics/IODisplay.h>
#include <IOKit/i2c/IOI2CInterface.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/OSAtomic.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <mach/kmod.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <string.h>

#include "xg_extdp.h"
#include "nvrm_vram_abi.h"

#define XEFB_LOG(fmt, ...) IOLog("XeGfxExtFB: " fmt "\n", ##__VA_ARGS__)
#define XEFB_GUARD_VAR     "xegfxextfb-starts"
#define XEFB_TIMING_TAG    0x4b350001u
#define XEFB_MAX_MODES     (XGD_MAX_MODES + 2)
#define XEFB_PIPE_FRMCNT(p) (0x70040u + (uint32_t)(p) * 0x1000u)

extern "C" kern_return_t _start(kmod_info_t *ki, void *d);
extern "C" kern_return_t _stop(kmod_info_t *ki, void *d);
extern "C" { KMOD_EXPLICIT_DECL(org.watchthelight.XeGfxExtFB, "0.1.0", _start, _stop) }
extern "C" kern_return_t _start(kmod_info_t *, void *) { return KERN_SUCCESS; }
extern "C" kern_return_t _stop(kmod_info_t *, void *)  { return KERN_SUCCESS; }

static IOPMPowerState kExtFbPowerStates[2] = {
	{ kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 },
};

static unsigned
xefbGuardStarts(IORegistryEntry *o)
{
	OSObject *v = o->copyProperty(XEFB_GUARD_VAR);
	OSData *d = OSDynamicCast(OSData, v);
	unsigned n = (d && d->getLength() >= 1) ? *(const unsigned char *)d->getBytesNoCopy() : 0;
	if (v) v->release();
	return n;
}

static bool
xefbGuardTripped(void)
{
	IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (!o) return false;
	bool t = xefbGuardStarts(o) >= 2;
	o->release();
	return t;
}

static void
xefbGuardCount(void)
{
	IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (!o) return;
	unsigned char n = (unsigned char)(xefbGuardStarts(o) + 1);
	if (OSData *d = OSData::withBytes(&n, 1)) {
		(void)o->setProperty(XEFB_GUARD_VAR, d);
		d->release();
	}
	o->release();
}

static bool
xefbGuardClear(void)
{
	IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane);
	if (!o) return false;
	bool ok = false;
	unsigned char z = 0;
	if (OSData *d = OSData::withBytes(&z, 1)) {
		ok = o->setProperty(XEFB_GUARD_VAR, d);
		d->release();
	}
	o->release();
	return ok;
}

struct ExtModeEntry {
	IODisplayModeID id;
	int hw_idx;
	bool hidpi;
	UInt32 nom_w, nom_h;
	UInt32 pix_w, pix_h;
	UInt32 refresh16;
	struct xg_extdp_timing timing;
};

class XeGfxIntelExtFramebuffer : public IOFramebuffer {
	OSDeclareDefaultStructors(XeGfxIntelExtFramebuffer)
private:
	IOService *fNub = nullptr;
	IOPCIDevice *fPCI = nullptr;
	IOMemoryMap *fMMIO = nullptr;
	volatile uint32_t *fRegs = nullptr;
	IOLock *fLock = nullptr;

	struct xg_extdp_info fInfo = {};
	ExtModeEntry fModes[XEFB_MAX_MODES];
	IOItemCount fModeCount = 0;
	IODisplayModeID fCurMode = 1;
	IODisplayModeID fDefMode = 1;
	bool fConnected = false;
	bool fActive = false;
	volatile bool fStopping = false;
	uint32_t fPipeIdx = 2u;

	struct Irq { IOFBInterruptProc proc = nullptr; OSObject *target = nullptr; void *ref = nullptr; };
	Irq fVbl, fConnect;
	bool fVblEnabled = true;
	int fVblToken = 1, fConnectToken = 2;
	uint32_t fLastFrm = 0;
	uint64_t fFrameNs = 16666667ull;
	uint64_t fVblFired = 0;
	thread_call_t fVblCall = nullptr;
	thread_call_t fHpdCall = nullptr;
	thread_call_t fGuardCall = nullptr;
	IOCommandGate *fPowerGate = nullptr;
	IONotifier *fPmNote = nullptr;
	IONotifier *fSleepTap = nullptr;
	volatile bool fSystemSleep = false;
	volatile bool fSysSlept = false;
	volatile bool fNeedWakeSync = false;
	volatile SInt32 fWillSleepOff = 0;
	uint64_t fWakeAbs = 0;
	int fLastHpdMask = 0;
	char fStatus[256] = "idle";

	const OSSymbol *fSymInfo = nullptr;
	const OSSymbol *fSymEnable = nullptr;
	const OSSymbol *fSymDisable = nullptr;
	const OSSymbol *fSymSetMode = nullptr;
	const OSSymbol *fSymPoll = nullptr;
	const OSSymbol *fSymI2c = nullptr;

	void rebuildModesLocked(void);
	void publishTimingLocked(const struct xg_extdp_timing &t);
	void updateStatusLocked(void);
	void fireConnect(void);
	IOReturn ddcPowerGated(void *on, void *, void *, void *);
	void ddcSetPowered(bool on);
	void familyDidWake(void);
	IOReturn familyDidWakeGated(void *, void *, void *, void *);
	const ExtModeEntry *findModeLocked(IODisplayModeID id) const;

	static void vblTick(thread_call_param_t p0, thread_call_param_t);
	static void hpdTick(thread_call_param_t p0, thread_call_param_t);
	static void guardClearTick(thread_call_param_t p0, thread_call_param_t);
	static IOReturn pmSleepWakeHandler(void *target, void *, UInt32 messageType, IOService *, void *, vm_size_t);
	static IOReturn sleepTap(OSObject *self, void *, IOFramebuffer *, IOIndex event, void *info);

public:
	void kickHotplug(void);
	void copyStatus(char *out, size_t n);

	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;

	IOReturn enableController() override { return kIOReturnSuccess; }
	bool isConsoleDevice() override { return false; }
	const char *getPixelFormats() override { return IO32BitDirectPixels "\0"; }
	IOItemCount getDisplayModeCount() override;
	IOReturn getDisplayModes(IODisplayModeID *allDisplayModes) override;
	IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info) override;
	UInt64 getPixelFormatsForDisplayMode(IODisplayModeID, IOIndex) override { return 0; }
	IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation *pi) override;
	IOReturn getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info) override;
	IOReturn getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth) override;
	IOReturn getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth) override;
	IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) override;
	IOReturn setStartupDisplayMode(IODisplayModeID, IOIndex) override { return kIOReturnSuccess; }
	IOItemCount getConnectionCount() override { return 1; }
	IODeviceMemory *getApertureRange(IOPixelAperture aperture) override;
	IODeviceMemory *getVRAMRange() override { return getApertureRange(kIOFBSystemAperture); }
	bool hasDDCConnect(IOIndex) override;
	IOReturn getDDCBlock(IOIndex, UInt32 blockNumber, IOSelect, IOOptionBits, UInt8 *data, IOByteCount *length) override;
	IOReturn doI2CRequest(UInt32 bus, struct IOI2CBusTiming *timing, struct IOI2CRequest *request) override;
	IOReturn getAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t *value) override;
	IOReturn setAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t value) override;
	IOReturn getAttribute(IOSelect attr, uintptr_t *value) override;
	IOReturn setAttribute(IOSelect attr, uintptr_t value) override;
	IOReturn connectFlags(IOIndex, IODisplayModeID, IOOptionBits *flags) override;
	IOReturn setPowerState(unsigned long ordinal, IOService *) override;
	IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **iref) override;
	IOReturn unregisterInterrupt(void *iref) override;
	IOReturn setInterruptState(void *iref, UInt32 state) override;
	IOReturn setGammaTable(UInt32, UInt32, UInt32, void *) override { return kIOReturnSuccess; }
	IOReturn setGammaTable(UInt32, UInt32, UInt32, void *, bool) override { return kIOReturnSuccess; }
	IOReturn setCLUTWithEntries(IOColorEntry *, UInt32, UInt32, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn setApertureEnable(IOPixelAperture, IOOptionBits) override { return kIOReturnSuccess; }
	IOReturn callPlatformFunction(const OSSymbol *fn, bool wait, void *p1, void *p2, void *p3, void *p4) override;
};

OSDefineMetaClassAndStructors(XeGfxIntelExtFramebuffer, IOFramebuffer)

static XeGfxIntelExtFramebuffer *gExtFbInstance = nullptr;

static int
xegfx_extfb_status_sysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
	char b[256] = "no extfb";
	if (gExtFbInstance)
		gExtFbInstance->copyStatus(b, sizeof(b));
	return SYSCTL_OUT(req, b, strlen(b) + 1);
}

static int
xegfx_extfb_hotplug_sysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
	int v = 0;
	int err = sysctl_handle_int(nullptr, &v, 0, req);
	if (err || !req->newptr)
		return err;
	if (v == 1 && gExtFbInstance)
		gExtFbInstance->kickHotplug();
	return 0;
}

SYSCTL_PROC(_debug, OID_AUTO, xegfx_extfb_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    nullptr, 0, xegfx_extfb_status_sysctl, "A", "XeGfxExtFB external DP framebuffer status");
SYSCTL_PROC(_debug, OID_AUTO, xegfx_extfb_hotplug, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    nullptr, 0, xegfx_extfb_hotplug_sysctl, "I", "write 1 to force XeGfxExtFB hotplug poll");

void
XeGfxIntelExtFramebuffer::copyStatus(char *out, size_t n)
{
	if (!fLock) {
		strlcpy(out, fStatus, n);
		return;
	}
	IOLockLock(fLock);
	updateStatusLocked();
	strlcpy(out, fStatus, n);
	IOLockUnlock(fLock);
}

void
XeGfxIntelExtFramebuffer::updateStatusLocked(void)
{
	snprintf(fStatus, sizeof(fStatus),
	    "conn=%u active=%u TC%u pipe=%c %ux%u pitch=%u modes=%u cur=%u vbl=%llu hpd=0x%x",
	    (unsigned)fConnected, (unsigned)fActive, (unsigned)(fInfo.tc + 1u),
	    (char)('A' + (fPipeIdx < 4u ? fPipeIdx : 2u)),
	    (unsigned)fInfo.width, (unsigned)fInfo.height, (unsigned)fInfo.pitch,
	    (unsigned)fModeCount, (unsigned)fCurMode, (unsigned long long)fVblFired,
	    (unsigned)fLastHpdMask);
}

void
XeGfxIntelExtFramebuffer::publishTimingLocked(const struct xg_extdp_timing &t)
{
	uint32_t htot = (uint32_t)t.hactive + t.hblank;
	uint32_t vtot = (uint32_t)t.vactive + t.vblank;
	uint32_t k5[13] = {
		XEFB_TIMING_TAG,
		t.clock_khz * 1000u,
		t.hactive,
		(uint32_t)t.hactive + t.hso,
		(uint32_t)t.hactive + t.hso + t.hsw,
		htot,
		t.vactive,
		(uint32_t)t.vactive + t.vso,
		(uint32_t)t.vactive + t.vso + t.vsw,
		vtot,
		t.refresh_mhz,
		t.hpos ? 1u : 0u,
		t.vpos ? 1u : 0u,
	};
	if (OSData *d = OSData::withBytes(k5, sizeof(k5))) {
		setProperty("NVRMTiming", d);
		d->release();
	}
	if (t.refresh_mhz > 0)
		fFrameNs = 1000000000000ull / t.refresh_mhz;
}

void
XeGfxIntelExtFramebuffer::rebuildModesLocked(void)
{
	fModeCount = 0;
	fDefMode = 1;
	if (!fInfo.active || fInfo.modes.count == 0) {
		ExtModeEntry &e = fModes[0];
		bzero(&e, sizeof(e));
		e.id = 1;
		e.hw_idx = -1;
		e.nom_w = e.pix_w = 1920u;
		e.nom_h = e.pix_h = 1080u;
		e.refresh16 = 60u << 16;
		e.timing.clock_khz = 148500u;
		e.timing.hactive = 1920u; e.timing.hblank = 280u; e.timing.hso = 88u; e.timing.hsw = 44u;
		e.timing.vactive = 1080u; e.timing.vblank = 45u; e.timing.vso = 4u; e.timing.vsw = 5u;
		e.timing.refresh_mhz = 60000u;
		fModeCount = 1;
		fCurMode = 1;
		return;
	}
	for (xg_u32 i = 0; i < fInfo.modes.count && fModeCount < XEFB_MAX_MODES - 1; i++) {
		const struct xg_extdp_timing &t = fInfo.modes.list[i];
		ExtModeEntry &e = fModes[fModeCount];
		bzero(&e, sizeof(e));
		e.id = (IODisplayModeID)(fModeCount + 1);
		e.hw_idx = (int)i;
		e.hidpi = false;
		e.nom_w = e.pix_w = t.hactive;
		e.nom_h = e.pix_h = t.vactive;
		e.refresh16 = (UInt32)(((uint64_t)t.refresh_mhz << 16) / 1000u);
		e.timing = t;
		if (i == fInfo.active_mode_idx) {
			fDefMode = e.id;
			fCurMode = e.id;
		}
		fModeCount++;
	}
}

const ExtModeEntry *
XeGfxIntelExtFramebuffer::findModeLocked(IODisplayModeID id) const
{
	for (IOItemCount i = 0; i < fModeCount; i++)
		if (fModes[i].id == id)
			return &fModes[i];
	return nullptr;
}

void
XeGfxIntelExtFramebuffer::fireConnect(void)
{
	if (fConnect.proc)
		fConnect.proc(fConnect.target, fConnect.ref);
}

void
XeGfxIntelExtFramebuffer::vblTick(thread_call_param_t p0, thread_call_param_t)
{
	XeGfxIntelExtFramebuffer *me = (XeGfxIntelExtFramebuffer *)p0;
	if (!me || me->fStopping)
		return;
	if (me->fSystemSleep) {
		uint64_t dl = 0;
		clock_interval_to_deadline(50000u, kMicrosecondScale, &dl);
		if (!me->fStopping && me->fVblCall)
			thread_call_enter_delayed(me->fVblCall, dl);
		return;
	}
	bool fire = false;
	if (me->fActive && me->fRegs) {
		uint32_t f = me->fRegs[XEFB_PIPE_FRMCNT(me->fPipeIdx) / 4];
		if (f != me->fLastFrm) {
			me->fLastFrm = f;
			fire = true;
		}
	} else {
		fire = true;
	}
	if (fire && me->fVblEnabled && me->fVbl.proc) {
		me->fVbl.proc(me->fVbl.target, me->fVbl.ref);
		me->fVblFired++;
	}
	uint64_t dl = 0;
	uint32_t wait_us = (me->fActive && me->fRegs) ? 500u : (uint32_t)(me->fFrameNs / 1000ull);
	if (wait_us < 250u) wait_us = 250u;
	clock_interval_to_deadline(wait_us, kMicrosecondScale, &dl);
	if (!me->fStopping && me->fVblCall)
		thread_call_enter_delayed(me->fVblCall, dl);
}

void
XeGfxIntelExtFramebuffer::guardClearTick(thread_call_param_t, thread_call_param_t)
{
	bool ok = xefbGuardClear();
	XEFB_LOG("boot guard cleared after 120 s uptime (ok=%d)", ok ? 1 : 0);
}

void
XeGfxIntelExtFramebuffer::kickHotplug(void)
{
	if (!fStopping && fHpdCall)
		thread_call_enter(fHpdCall);
}

IOReturn
XeGfxIntelExtFramebuffer::pmSleepWakeHandler(void *target, void *, UInt32 messageType,
					     IOService *, void *, vm_size_t)
{
	XeGfxIntelExtFramebuffer *me = (XeGfxIntelExtFramebuffer *)target;
	if (!me || me->fStopping)
		return kIOReturnSuccess;
	if (messageType == kIOMessageSystemWillSleep) {
		me->fSystemSleep = true;
		me->fSysSlept = true;
		me->fNeedWakeSync = false;
		me->fActive = false;
		XEFB_LOG("S3 will sleep: paused VBL/HPD (wasConn=%u)", (unsigned)me->fConnected);
	} else if (messageType == kIOMessageSystemHasPoweredOn) {
		me->fWakeAbs = mach_absolute_time();
		me->fNeedWakeSync = me->fConnected;
		me->fSystemSleep = false;
		if (me->fHpdCall) {
			uint64_t dl = 0;
			clock_interval_to_deadline(350u, kMillisecondScale, &dl);
			thread_call_enter_delayed(me->fHpdCall, dl);
		}
		XEFB_LOG("S3 powered on: resuming HPD/VBL sync (wasConn=%u)", (unsigned)me->fConnected);
	}
	return kIOReturnSuccess;
}

void
XeGfxIntelExtFramebuffer::hpdTick(thread_call_param_t p0, thread_call_param_t)
{
	XeGfxIntelExtFramebuffer *me = (XeGfxIntelExtFramebuffer *)p0;
	if (!me || me->fStopping || !me->fNub || !me->fSymPoll)
		return;
	if (me->fSystemSleep) {
		uint64_t dl = 0;
		clock_interval_to_deadline(500u, kMillisecondScale, &dl);
		if (!me->fStopping && me->fHpdCall)
			thread_call_enter_delayed(me->fHpdCall, dl);
		return;
	}
	int mask = 0;
	if (me->fNub->callPlatformFunction(me->fSymPoll, false, &mask, nullptr, nullptr, nullptr) != kIOReturnSuccess) {
		uint64_t dl = 0;
		clock_interval_to_deadline(300u, kMillisecondScale, &dl);
		if (!me->fStopping && me->fHpdCall)
			thread_call_enter_delayed(me->fHpdCall, dl);
		return;
	}
	uint64_t wakeMs = 0;
	if (me->fNeedWakeSync) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(mach_absolute_time() - me->fWakeAbs, &ns);
		wakeMs = ns / 1000000ull;
	}
	bool changed = false;
	bool wokeSync = false;
	bool hotplugIn = false;
	uint32_t syncPipeIdx = 2u;
	IOLockLock(me->fLock);
	bool wasConn = me->fConnected;
	bool wasActive = me->fActive;
	me->fLastHpdMask = mask;
	if (mask != 0 && wasConn && !wasActive) {
		IOLockUnlock(me->fLock);
		struct xg_extdp_info inf;
		if (me->fNub->callPlatformFunction(me->fSymInfo, false, &inf, nullptr, nullptr, nullptr) == kIOReturnSuccess &&
		    inf.active != 0) {
			uint32_t pipeIdx = (inf.pipe_idx >= 1u && inf.pipe_idx < 4u) ? (uint32_t)inf.pipe_idx : 2u;
			IOLockLock(me->fLock);
			bool geoChanged = (inf.width != me->fInfo.width || inf.height != me->fInfo.height ||
					   memcmp(inf.edid, me->fInfo.edid, 128) != 0);
			me->fInfo = inf;
			me->fPipeIdx = pipeIdx;
			me->fActive = true;
			me->fNeedWakeSync = false;
			if (me->fRegs)
				me->fLastFrm = me->fRegs[XEFB_PIPE_FRMCNT(me->fPipeIdx) / 4];
			if (geoChanged) {
				me->rebuildModesLocked();
				me->publishTimingLocked(inf.active_mode);
				changed = true;
			}
			me->updateStatusLocked();
			IOLockUnlock(me->fLock);
			syncPipeIdx = pipeIdx;
			wokeSync = true;
			me->setProperty("XeGfxExtPipe", (unsigned long long)pipeIdx, 32);
			XEFB_LOG("S3 wake sync: Pipe %c active (TC%u %ux%u changed=%u)",
			    (char)('A' + pipeIdx), (unsigned)(inf.tc + 1u),
			    (unsigned)inf.width, (unsigned)inf.height, (unsigned)geoChanged);
			IOLockLock(me->fLock);
		} else if (me->fNeedWakeSync && wakeMs < 4500ull) {
			uint64_t dl = 0;
			clock_interval_to_deadline(300u, kMillisecondScale, &dl);
			if (!me->fStopping && me->fHpdCall)
				thread_call_enter_delayed(me->fHpdCall, dl);
			return;
		} else {
			struct xg_extdp_mode_req req = { -1, -1 };
			int rc = -1;
			if (me->fNub->callPlatformFunction(me->fSymEnable, false, &req, &rc, nullptr, nullptr) == kIOReturnSuccess && rc == 0)
				(void)me->fNub->callPlatformFunction(me->fSymInfo, false, &inf, nullptr, nullptr, nullptr);
			else
				bzero(&inf, sizeof(inf));
			uint32_t pipeIdx = (inf.pipe_idx >= 1u && inf.pipe_idx < 4u) ? (uint32_t)inf.pipe_idx : 2u;
			IOLockLock(me->fLock);
			if (inf.active != 0) {
				me->fInfo = inf;
				me->fPipeIdx = pipeIdx;
				me->fActive = true;
				if (me->fRegs)
					me->fLastFrm = me->fRegs[XEFB_PIPE_FRMCNT(me->fPipeIdx) / 4];
				me->updateStatusLocked();
				syncPipeIdx = pipeIdx;
				wokeSync = true;
			}
			me->fNeedWakeSync = false;
			IOLockUnlock(me->fLock);
			if (inf.active != 0)
				me->setProperty("XeGfxExtPipe", (unsigned long long)pipeIdx, 32);
			XEFB_LOG("S3 wake fallback enable: Pipe %c active=%u",
			    (char)('A' + pipeIdx), (unsigned)(inf.active != 0));
			IOLockLock(me->fLock);
		}
	} else if (mask == 0 && wasConn) {
		if (me->fNeedWakeSync && wakeMs < 4500ull) {
			IOLockUnlock(me->fLock);
			uint64_t dl = 0;
			clock_interval_to_deadline(300u, kMillisecondScale, &dl);
			if (!me->fStopping && me->fHpdCall)
				thread_call_enter_delayed(me->fHpdCall, dl);
			return;
		}
		me->fNeedWakeSync = false;
		IOLockUnlock(me->fLock);
		(void)me->fNub->callPlatformFunction(me->fSymDisable, false, nullptr, nullptr, nullptr, nullptr);
		IOLockLock(me->fLock);
		me->fConnected = false;
		me->fActive = false;
		me->fInfo.active = 0;
		me->rebuildModesLocked();
		me->updateStatusLocked();
		changed = true;
		XEFB_LOG("hotplug OUT: Pipe %c disabled", (char)('A' + (me->fPipeIdx < 4u ? me->fPipeIdx : 2u)));
	} else if (mask != 0 && !wasConn) {
		me->fNeedWakeSync = false;
		struct xg_extdp_mode_req req = { -1, -1 };
		int rc = -1;
		IOLockUnlock(me->fLock);
		if (me->fNub->callPlatformFunction(me->fSymEnable, false, &req, &rc, nullptr, nullptr) == kIOReturnSuccess && rc == 0) {
			struct xg_extdp_info inf;
			if (me->fNub->callPlatformFunction(me->fSymInfo, false, &inf, nullptr, nullptr, nullptr) == kIOReturnSuccess) {
				uint32_t pipeIdx = (inf.pipe_idx >= 1u && inf.pipe_idx < 4u) ? (uint32_t)inf.pipe_idx : 2u;
				IOLockLock(me->fLock);
				me->fInfo = inf;
				me->fPipeIdx = pipeIdx;
				me->fConnected = true;
				me->fActive = (inf.active != 0);
				if (me->fRegs && me->fActive)
					me->fLastFrm = me->fRegs[XEFB_PIPE_FRMCNT(me->fPipeIdx) / 4];
				me->rebuildModesLocked();
				me->publishTimingLocked(inf.active_mode);
				me->updateStatusLocked();
				changed = true;
				hotplugIn = true;
				IOLockUnlock(me->fLock);
				me->setProperty("XeGfxExtPipe", (unsigned long long)pipeIdx, 32);
				XEFB_LOG("hotplug IN: TC%u pipe=%c %ux%u", (unsigned)(inf.tc + 1u), (char)('A' + pipeIdx), (unsigned)inf.width, (unsigned)inf.height);
			}
		}
		IOLockLock(me->fLock);
	} else if (mask != 0 && wasConn && wasActive) {
		me->fNeedWakeSync = false;
	}
	IOLockUnlock(me->fLock);
	if (wokeSync || hotplugIn) {
		(void)syncPipeIdx;
		me->ddcSetPowered(true);
		if (wokeSync) {
			if (!me->pagingState && (me->fSysSlept || me->fWillSleepOff > 0)) {
				me->fSysSlept = false;
				me->familyDidWake();
			} else {
				me->handleEvent(kIOFBNotifyDidPowerOn);
			}
		}
	}
	if (changed)
		me->fireConnect();
	uint64_t dl = 0;
	clock_interval_to_deadline(me->fNeedWakeSync ? 300u : 1000u, kMillisecondScale, &dl);
	if (!me->fStopping && me->fHpdCall)
		thread_call_enter_delayed(me->fHpdCall, dl);
}

static void
xefbMarkDone(IOService *provider)
{
	if (!provider) return;
	if (IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider->getProvider()))
		pci->setProperty("xegfx-extdp-done", kOSBooleanTrue);
}

IOService *
XeGfxIntelExtFramebuffer::probe(IOService *provider, SInt32 *score)
{
	int off = 0;
	if (!provider || !provider->getProperty("xegfx-extdp-nub"))
		return nullptr;
	if (PE_parse_boot_argn("-xegfxextfboff", &off, sizeof(off))) {
		XEFB_LOG("disabled by -xegfxextfboff");
		xefbMarkDone(provider);
		return nullptr;
	}
	if (xefbGuardTripped()) {
		XEFB_LOG("boot guard tripped (%s >= 2); declining", XEFB_GUARD_VAR);
		xefbMarkDone(provider);
		return nullptr;
	}
	if (score) *score = 60000;
	return IOFramebuffer::probe(provider, score);
}

bool
XeGfxIntelExtFramebuffer::start(IOService *provider)
{
	fNub = provider;
	fPCI = OSDynamicCast(IOPCIDevice, provider->getProvider());
	if (!fPCI)
		return false;
	fLock = IOLockAlloc();
	if (!fLock)
		return false;
	fSymInfo = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_GET_INFO);
	fSymEnable = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_ENABLE);
	fSymDisable = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_DISABLE);
	fSymSetMode = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_SET_MODE);
	fSymPoll = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_POLL_HPD);
	fSymI2c = OSSymbol::withCStringNoCopy(XG_EXTDP_FN_I2C);

	xefbGuardCount();
	fMMIO = fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
	if (fMMIO && fMMIO->getLength() >= 0x80000u)
		fRegs = (volatile uint32_t *)fMMIO->getVirtualAddress();

	(void)fNub->callPlatformFunction(fSymInfo, false, &fInfo, nullptr, nullptr, nullptr);
	if (!fInfo.active && fInfo.connected) {
		struct xg_extdp_mode_req req = { -1, -1 };
		int rc = -1;
		if (fNub->callPlatformFunction(fSymEnable, false, &req, &rc, nullptr, nullptr) == kIOReturnSuccess && rc == 0)
			(void)fNub->callPlatformFunction(fSymInfo, false, &fInfo, nullptr, nullptr, nullptr);
		else
			XEFB_LOG("initial enable failed rc=%d (staying ready for hotplug)", rc);
	}
	fPipeIdx = (fInfo.pipe_idx >= 1u && fInfo.pipe_idx < 4u) ? (uint32_t)fInfo.pipe_idx : 2u;
	fConnected = (fInfo.active != 0) || (fInfo.connected != 0);
	fActive = (fInfo.active != 0);
	if (fRegs && fActive)
		fLastFrm = fRegs[XEFB_PIPE_FRMCNT(fPipeIdx) / 4];

	IOLockLock(fLock);
	rebuildModesLocked();
	if (fActive)
		publishTimingLocked(fInfo.active_mode);
	else if (fModeCount > 0)
		publishTimingLocked(fModes[0].timing);
	updateStatusLocked();
	IOLockUnlock(fLock);

	setProperty("IOFBDependentID", fPCI->getRegistryEntryID(), 64);
	setProperty("IOFBDependentIndex", 1ULL, 32);
	setLocation("1");
	setProperty("XeGfxExtPipe", (unsigned long long)fPipeIdx, 32);
	if (OSArray *i2cArr = OSArray::withCapacity(1)) {
		if (OSDictionary *d = OSDictionary::withCapacity(4)) {
			OSNumber *idNum = OSNumber::withNumber(0ULL, 32);
			OSNumber *busNum = OSNumber::withNumber((unsigned long long)kIOI2CBusTypeI2C, 32);
			OSNumber *txNum = OSNumber::withNumber(7ULL, 32);
			OSNumber *flNum = OSNumber::withNumber((unsigned long long)kIOI2CUseSubAddressCommFlag, 32);
			if (idNum) { d->setObject(kIOI2CInterfaceIDKey, idNum); idNum->release(); }
			if (busNum) { d->setObject(kIOI2CBusTypeKey, busNum); busNum->release(); }
			if (txNum) { d->setObject(kIOI2CTransactionTypesKey, txNum); txNum->release(); }
			if (flNum) { d->setObject(kIOI2CSupportedCommFlagsKey, flNum); flNum->release(); }
			i2cArr->setObject(d);
			d->release();
		}
		setProperty(kIOFBI2CInterfaceInfoKey, i2cArr);
		i2cArr->release();
	}
	if (!IOFramebuffer::start(provider)) {
		OSSafeReleaseNULL(fMMIO);
		fRegs = nullptr;
		IOLockFree(fLock);
		fLock = nullptr;
		fPCI->setProperty("xegfx-extdp-done", kOSBooleanTrue);
		return false;
	}
	registerPowerDriver(this, kExtFbPowerStates, 2);
	ddcSetPowered(true);
	fSleepTap = addFramebufferNotification(&XeGfxIntelExtFramebuffer::sleepTap, this, nullptr);
	fPCI->setProperty("xegfx-extfb-started", kOSBooleanTrue);

	gExtFbInstance = this;
	sysctl_register_oid(&sysctl__debug_xegfx_extfb_status);
	sysctl_register_oid(&sysctl__debug_xegfx_extfb_hotplug);

	fGuardCall = thread_call_allocate(guardClearTick, this);
	if (fGuardCall) {
		uint64_t dl = 0;
		clock_interval_to_deadline(120u, kSecondScale, &dl);
		thread_call_enter_delayed(fGuardCall, dl);
	}
	fHpdCall = thread_call_allocate(hpdTick, this);
	if (fHpdCall) {
		uint64_t dl = 0;
		clock_interval_to_deadline(1000u, kMillisecondScale, &dl);
		thread_call_enter_delayed(fHpdCall, dl);
	}
	fPmNote = registerPrioritySleepWakeInterest(&XeGfxIntelExtFramebuffer::pmSleepWakeHandler, this, nullptr);
	XEFB_LOG("started (%s)", fStatus);
	return true;
}

void
XeGfxIntelExtFramebuffer::stop(IOService *provider)
{
	fStopping = true;
	if (fPmNote) {
		fPmNote->remove();
		fPmNote = nullptr;
	}
	if (gExtFbInstance == this) {
		sysctl_unregister_oid(&sysctl__debug_xegfx_extfb_status);
		sysctl_unregister_oid(&sysctl__debug_xegfx_extfb_hotplug);
		gExtFbInstance = nullptr;
	}
	thread_call_t *calls[3] = { &fVblCall, &fHpdCall, &fGuardCall };
	for (int i = 0; i < 3; i++) {
		if (*calls[i]) {
			thread_call_cancel(*calls[i]);
			while (!thread_call_free(*calls[i])) {
				thread_call_cancel(*calls[i]);
				IOSleep(5);
			}
			*calls[i] = nullptr;
		}
	}
	OSSafeReleaseNULL(fMMIO);
	fRegs = nullptr;
	if (fLock) {
		IOLockFree(fLock);
		fLock = nullptr;
	}
	if (fPowerGate) {
		if (IOWorkLoop *wl = getWorkLoop())
			wl->removeEventSource(fPowerGate);
		OSSafeReleaseNULL(fPowerGate);
	}
	if (fSleepTap) {
		fSleepTap->remove();
		fSleepTap = nullptr;
	}
	IOFramebuffer::stop(provider);
}

IOItemCount
XeGfxIntelExtFramebuffer::getDisplayModeCount(void)
{
	IOLockLock(fLock);
	IOItemCount n = fModeCount;
	IOLockUnlock(fLock);
	return n;
}

IOReturn
XeGfxIntelExtFramebuffer::getDisplayModes(IODisplayModeID *allDisplayModes)
{
	if (!allDisplayModes)
		return kIOReturnBadArgument;
	IOLockLock(fLock);
	for (IOItemCount i = 0; i < fModeCount; i++)
		allDisplayModes[i] = fModes[i].id;
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info)
{
	if (!info)
		return kIOReturnBadArgument;
	IOLockLock(fLock);
	const ExtModeEntry *e = findModeLocked(mode);
	if (!e) {
		IOLockUnlock(fLock);
		return kIOReturnBadArgument;
	}
	bzero(info, sizeof(*info));
	info->nominalWidth = e->nom_w;
	info->nominalHeight = e->nom_h;
	info->refreshRate = e->refresh16;
	info->maxDepthIndex = 0;
	info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeValidForHiResFlag |
		      (e->id == fDefMode ? (kDisplayModeDefaultFlag | kDisplayModeNativeFlag) : 0u);
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getPixelInformation(IODisplayModeID mode, IOIndex depth,
					      IOPixelAperture aperture, IOPixelInformation *pi)
{
	if (!pi || depth != 0 || aperture != kIOFBSystemAperture)
		return kIOReturnUnsupportedMode;
	IOLockLock(fLock);
	const ExtModeEntry *e = findModeLocked(mode);
	if (!e) {
		IOLockUnlock(fLock);
		return kIOReturnUnsupportedMode;
	}
	UInt32 pitch = (e->pix_w * 4u + 63u) & ~63u;
	bzero(pi, sizeof(*pi));
	pi->bytesPerRow = pitch;
	pi->activeWidth = e->pix_w;
	pi->activeHeight = e->pix_h;
	pi->bitsPerPixel = 32;
	pi->pixelType = kIORGBDirectPixels;
	pi->componentCount = 3;
	pi->bitsPerComponent = 8;
	pi->componentMasks[0] = 0x00FF0000u;
	pi->componentMasks[1] = 0x0000FF00u;
	pi->componentMasks[2] = 0x000000FFu;
	strlcpy(pi->pixelFormat, IO32BitDirectPixels, sizeof(pi->pixelFormat));
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info)
{
	if (!info)
		return kIOReturnBadArgument;
	IOLockLock(fLock);
	const ExtModeEntry *e = findModeLocked(mode);
	if (!e) {
		IOLockUnlock(fLock);
		return kIOReturnUnsupportedMode;
	}
	bzero(info, sizeof(*info));
	info->appleTimingID = kIOTimingIDInvalid;
	IODetailedTimingInformationV2 &d = info->detailedInfo.v2;
	d.pixelClock = d.minPixelClock = d.maxPixelClock = (UInt64)e->timing.clock_khz * 1000ull;
	d.horizontalActive = e->timing.hactive;
	d.horizontalBlanking = e->timing.hblank;
	d.horizontalSyncOffset = e->timing.hso;
	d.horizontalSyncPulseWidth = e->timing.hsw;
	d.verticalActive = e->timing.vactive;
	d.verticalBlanking = e->timing.vblank;
	d.verticalSyncOffset = e->timing.vso;
	d.verticalSyncPulseWidth = e->timing.vsw;
	info->flags = kIODetailedTimingValid;
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth)
{
	IOLockLock(fLock);
	if (mode) *mode = fCurMode;
	if (depth) *depth = 0;
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth)
{
	return getCurrentDisplayMode(mode, depth);
}

IOReturn
XeGfxIntelExtFramebuffer::setDisplayMode(IODisplayModeID mode, IOIndex depth)
{
	if (depth != 0)
		return kIOReturnUnsupported;
	IOLockLock(fLock);
	const ExtModeEntry *e = findModeLocked(mode);
	if (!e) {
		IOLockUnlock(fLock);
		return kIOReturnUnsupportedMode;
	}
	int hw_idx = e->hw_idx;
	bool need_hw = fActive && hw_idx >= 0 && (xg_u32)hw_idx != fInfo.active_mode_idx;
	struct xg_extdp_timing t = e->timing;
	IOLockUnlock(fLock);

	if (need_hw && fNub && fSymSetMode) {
		int rc = -1;
		if (fNub->callPlatformFunction(fSymSetMode, false, &hw_idx, &rc, nullptr, nullptr) != kIOReturnSuccess || rc != 0)
			return kIOReturnError;
		struct xg_extdp_info inf;
		if (fNub->callPlatformFunction(fSymInfo, false, &inf, nullptr, nullptr, nullptr) == kIOReturnSuccess) {
			IOLockLock(fLock);
			fInfo = inf;
			fPipeIdx = (inf.pipe_idx >= 1u && inf.pipe_idx < 4u) ? (uint32_t)inf.pipe_idx : 2u;
			fActive = (inf.active != 0);
			if (fRegs && fActive)
				fLastFrm = fRegs[XEFB_PIPE_FRMCNT(fPipeIdx) / 4];
			t = inf.active_mode;
			IOLockUnlock(fLock);
		}
	}
	IOLockLock(fLock);
	fCurMode = mode;
	publishTimingLocked(t);
	updateStatusLocked();
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IODeviceMemory *
XeGfxIntelExtFramebuffer::getApertureRange(IOPixelAperture aperture)
{
	if (aperture != kIOFBSystemAperture)
		return nullptr;
	IOLockLock(fLock);
	IOByteCount bytes = (fInfo.pitch && fInfo.height) ?
			    (IOByteCount)((uint64_t)fInfo.pitch * fInfo.height) :
			    (IOByteCount)(1920u * 4u * 1080u);
	if (fInfo.scanout_bytes && (uint64_t)bytes > fInfo.scanout_bytes)
		bytes = (IOByteCount)fInfo.scanout_bytes;
	IODeviceMemory *mem = nullptr;
	if (fInfo.contiguous && fInfo.scanout_phys) {
		mem = IODeviceMemory::withRange((IOPhysicalAddress)fInfo.scanout_phys, bytes);
	} else if (fInfo.scanout_md) {
		IOMemoryDescriptor *sub = IOSubMemoryDescriptor::withSubRange(
		    (IOMemoryDescriptor *)fInfo.scanout_md, 0, bytes, kIODirectionInOut);
		mem = (IODeviceMemory *)sub;
	}
	IOLockUnlock(fLock);
	return mem;
}

bool
XeGfxIntelExtFramebuffer::hasDDCConnect(IOIndex)
{
	IOLockLock(fLock);
	bool ok = (fConnected && fInfo.edid_len >= 128u);
	IOLockUnlock(fLock);
	return ok;
}

IOReturn
XeGfxIntelExtFramebuffer::getDDCBlock(IOIndex, UInt32 blockNumber, IOSelect, IOOptionBits,
				      UInt8 *data, IOByteCount *length)
{
	if (!data || !length || blockNumber < 1)
		return kIOReturnUnsupported;
	IOLockLock(fLock);
	if (blockNumber > fInfo.edid_len / 128u) {
		IOLockUnlock(fLock);
		return kIOReturnUnsupported;
	}
	IOByteCount n = (*length < 128u) ? *length : 128u;
	memcpy(data, fInfo.edid + (blockNumber - 1u) * 128u, n);
	*length = n;
	IOLockUnlock(fLock);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::doI2CRequest(UInt32 bus, struct IOI2CBusTiming *, struct IOI2CRequest *request)
{
	if (!request)
		return kIOReturnBadArgument;
	if (bus != 0 || !fNub || !fSymI2c) {
		request->result = (bus != 0) ? kIOReturnUnsupported : kIOReturnNotReady;
		if (request->completion) request->completion(request);
		return kIOReturnSuccess;
	}
	if (request->sendBytes > XGD_I2C_MAX_BYTES || request->replyBytes > XGD_I2C_MAX_BYTES) {
		request->result = kIOReturnBadArgument;
		if (request->completion) request->completion(request);
		return kIOReturnSuccess;
	}
	struct xg_extdp_i2c_req req;
	bzero(&req, sizeof(req));
	req.send_tx_type = (xg_u32)request->sendTransactionType;
	req.reply_tx_type = (xg_u32)request->replyTransactionType;
	req.send_addr = request->sendAddress;
	req.reply_addr = request->replyAddress;
	if (request->commFlags & kIOI2CUseSubAddressCommFlag) {
		req.has_sub = 1u;
		req.send_sub = request->sendSubAddress;
	}
	if (request->minReplyDelay) {
		uint64_t ns = 0;
		absolutetime_to_nanoseconds(request->minReplyDelay, &ns);
		uint64_t us = ns / 1000ull;
		if (us > 200000ull) us = 200000ull;
		req.min_delay_us = (xg_u32)us;
	}
	if (req.send_tx_type != XGD_I2C_NONE && request->sendBytes > 0) {
		if (!request->sendBuffer) {
			request->result = kIOReturnBadArgument;
			if (request->completion) request->completion(request);
			return kIOReturnSuccess;
		}
		req.send_len = request->sendBytes;
		memcpy(req.send_buf, (const void *)request->sendBuffer, request->sendBytes);
	}
	if (req.reply_tx_type != XGD_I2C_NONE && request->replyBytes > 0) {
		if (!request->replyBuffer) {
			request->result = kIOReturnBadArgument;
			if (request->completion) request->completion(request);
			return kIOReturnSuccess;
		}
		req.reply_len = request->replyBytes;
	}
	int rc = -1;
	IOReturn kr = fNub->callPlatformFunction(fSymI2c, false, &req, &rc, nullptr, nullptr);
	request->sendBytes = req.send_len;
	request->replyBytes = req.reply_len;
	if (kr == kIOReturnSuccess && rc == 0) {
		if (req.reply_len > 0 && request->replyBuffer)
			memcpy((void *)request->replyBuffer, req.reply_buf, req.reply_len);
		request->result = kIOReturnSuccess;
	} else {
		request->result = (rc == -ENXIO || kr == kIOReturnNotResponding) ?
				  kIOReturnNotResponding : kIOReturnIOError;
	}
	if (request->completion)
		request->completion(request);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::getAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t *value)
{
	if (idx != 0)
		return kIOReturnBadArgument;
	if (attr == kConnectionSupportsHLDDCSense)
		return kIOReturnSuccess;
	if (attr == kConnectionSupportsAppleSense || attr == kConnectionSupportsLLDDCSense)
		return kIOReturnUnsupported;
	if (!value)
		return kIOReturnBadArgument;
	switch (attr) {
	case kConnectionEnable:
	case kConnectionCheckEnable:
		IOLockLock(fLock);
		*value = fConnected ? 1u : 0u;
		IOLockUnlock(fLock);
		return kIOReturnSuccess;
	case kConnectionFlags:
		/* External display: never set kIOConnectionBuiltIn */
		*value = 0u;
		return kIOReturnSuccess;
	case kConnectionColorModesSupported:
	case kConnectionColorMode:
		*value = 0x00000001u;
		return kIOReturnSuccess;
	case kConnectionColorDepthsSupported:
	case kConnectionControllerColorDepth:
	case kConnectionControllerDepthsSupported:
		*value = 0x00000002u;
		return kIOReturnSuccess;
	default:
		return IOFramebuffer::getAttributeForConnection(idx, attr, value);
	}
}

IOReturn
XeGfxIntelExtFramebuffer::setAttributeForConnection(IOIndex idx, IOSelect attr, uintptr_t value)
{
	switch (attr) {
	case kConnectionPower:
	case kConnectionColorModesSupported:
	case kConnectionColorDepthsSupported:
	case kConnectionControllerColorDepth:
	case kConnectionControllerDepthsSupported:
	case kConnectionColorMode:
	case kConnectionDisplayFlags:
	case kConnectionFlags:
		return kIOReturnSuccess;
	default:
		return IOFramebuffer::setAttributeForConnection(idx, attr, value);
	}
}

IOReturn
XeGfxIntelExtFramebuffer::getAttribute(IOSelect attr, uintptr_t *value)
{
	if (attr == kIOWindowServerActiveAttribute) {
		if (value) *value = 1;
		return kIOReturnSuccess;
	}
	if (attr == kIOHardwareCursorAttribute) {
		if (value) *value = 0;
		return kIOReturnSuccess;
	}
	return IOFramebuffer::getAttribute(attr, value);
}

IOReturn
XeGfxIntelExtFramebuffer::setAttribute(IOSelect attr, uintptr_t value)
{
	if (attr == kIOWindowServerActiveAttribute) {
		if (value) (void)xefbGuardClear();
		return kIOReturnSuccess;
	}
	if (attr == kIOPowerAttribute) {
		IOReturn r = IOFramebuffer::setAttribute(attr, value);
		ddcSetPowered(value != 0);
		handleEvent(value ? kIOFBNotifyDidPowerOn : kIOFBNotifyWillPowerOff);
		return r == kIOReturnUnsupported ? kIOReturnSuccess : r;
	}
	return IOFramebuffer::setAttribute(attr, value);
}

IOReturn
XeGfxIntelExtFramebuffer::connectFlags(IOIndex, IODisplayModeID mode, IOOptionBits *flags)
{
	if (flags) {
		IOLockLock(fLock);
		*flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeValidForHiResFlag |
			 (mode == fDefMode ? (kDisplayModeDefaultFlag | kDisplayModeNativeFlag) : 0u);
		IOLockUnlock(fLock);
	}
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::ddcPowerGated(void *on, void *, void *, void *)
{
	pendingPowerState = on ? 1 : 0;
	return kIOReturnSuccess;
}

void
XeGfxIntelExtFramebuffer::ddcSetPowered(bool on)
{
	IOWorkLoop *wl = getWorkLoop();
	if (!fPowerGate && wl) {
		fPowerGate = IOCommandGate::commandGate(this);
		if (fPowerGate && wl->addEventSource(fPowerGate) != kIOReturnSuccess)
			OSSafeReleaseNULL(fPowerGate);
	}
	if (fPowerGate) {
		fPowerGate->runAction(
		    OSMemberFunctionCast(IOCommandGate::Action, this,
			&XeGfxIntelExtFramebuffer::ddcPowerGated),
		    on ? (void *)1 : (void *)0);
	}
}

IOReturn
XeGfxIntelExtFramebuffer::sleepTap(OSObject *self, void *, IOFramebuffer *, IOIndex event, void *info)
{
	XeGfxIntelExtFramebuffer *fb = OSDynamicCast(XeGfxIntelExtFramebuffer, self);
	if (!fb || info)
		return kIOReturnSuccess;
	if (event == kIOFBNotifyWillSleep)
		OSIncrementAtomic(&fb->fWillSleepOff);
	else if (event == kIOFBNotifyDidWake && fb->fWillSleepOff > 0)
		OSDecrementAtomic(&fb->fWillSleepOff);
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::familyDidWakeGated(void *, void *, void *, void *)
{
	const SInt32 owed = fWillSleepOff;
	IOReturn r1 = deliverFramebufferNotification(kIOFBNotifyDidWake, (void *)true);
	IOReturn r2 = deliverFramebufferNotification(kIOFBNotifyDidWake, (void *)false);
	for (SInt32 i = 1; i < owed; ++i)
		r2 = deliverFramebufferNotification(kIOFBNotifyDidWake, (void *)false);
	IOReturn r3 = deliverFramebufferNotification(kIOFBNotifyDidPowerOn, (void *)false);
	pagingState = true;
	if (fPowerGate)
		fPowerGate->commandWakeup(&fServerConnect, false);
	XEFB_LOG("system wake: DidWake true + %d x false (0x%x/0x%x) for %d sleep(s), DidPowerOn (0x%x), paging on",
	    owed > 1 ? (int)owed : 1, (unsigned)r1, (unsigned)r2, (int)owed, (unsigned)r3);
	fWillSleepOff = 0;
	return kIOReturnSuccess;
}

void
XeGfxIntelExtFramebuffer::familyDidWake(void)
{
	IOWorkLoop *wl = getWorkLoop();
	if (!fPowerGate && wl) {
		fPowerGate = IOCommandGate::commandGate(this);
		if (fPowerGate && wl->addEventSource(fPowerGate) != kIOReturnSuccess)
			OSSafeReleaseNULL(fPowerGate);
	}
	if (!fPowerGate) {
		XEFB_LOG("system wake: no power gate on framebuffer workloop");
		return;
	}
	(void)fPowerGate->runAction(
	    OSMemberFunctionCast(IOCommandGate::Action, this,
		&XeGfxIntelExtFramebuffer::familyDidWakeGated));
}

IOReturn
XeGfxIntelExtFramebuffer::setPowerState(unsigned long ordinal, IOService *)
{
	if (ordinal) {
		ddcSetPowered(true);
		if (!pagingState && (fSysSlept || fWillSleepOff > 0)) {
			fSysSlept = false;
			familyDidWake();
		} else {
			handleEvent(kIOFBNotifyDidPowerOn);
		}
	} else {
		handleEvent(kIOFBNotifyWillPowerOff);
		ddcSetPowered(false);
	}
	return kIOPMAckImplied;
}

IOReturn
XeGfxIntelExtFramebuffer::registerForInterruptType(IOSelect type, IOFBInterruptProc proc,
						    OSObject *target, void *ref, void **iref)
{
	if (type == kIOFBConnectInterruptType) {
		fConnect = { proc, target, ref };
		if (iref) *iref = &fConnectToken;
		return kIOReturnSuccess;
	}
	if (type == kIOFBVBLInterruptType) {
		fVbl = { proc, target, ref };
		fVblEnabled = true;
		if (!fVblCall)
			fVblCall = thread_call_allocate(vblTick, this);
		if (fVblCall) {
			uint64_t dl = 0;
			clock_interval_to_deadline(500u, kMicrosecondScale, &dl);
			thread_call_enter_delayed(fVblCall, dl);
		}
		if (iref) *iref = &fVblToken;
		return kIOReturnSuccess;
	}
	return kIOReturnUnsupported;
}

IOReturn
XeGfxIntelExtFramebuffer::unregisterInterrupt(void *iref)
{
	if (iref == &fVblToken) {
		fVblEnabled = false;
		fVbl = {};
		return kIOReturnSuccess;
	}
	if (iref == &fConnectToken) {
		fConnect = {};
		return kIOReturnSuccess;
	}
	return kIOReturnUnsupported;
}

IOReturn
XeGfxIntelExtFramebuffer::setInterruptState(void *iref, UInt32 state)
{
	if (iref == &fVblToken) {
		fVblEnabled = (state != kDisabledInterruptState);
		return kIOReturnSuccess;
	}
	return kIOReturnSuccess;
}

IOReturn
XeGfxIntelExtFramebuffer::callPlatformFunction(const OSSymbol *fn, bool wait,
					       void *p1, void *p2, void *p3, void *p4)
{
	if (fn && fn->isEqualTo(NVRM_VRAM_FN_SCANOUT)) {
		NVRMVramRequest *r = (NVRMVramRequest *)p1;
		if (!r || r->version != NVRM_VRAM_ABI_VERSION)
			return kIOReturnBadArgument;
		IOLockLock(fLock);
		if (!fInfo.scanout_kva) {
			IOLockUnlock(fLock);
			return kIOReturnNotReady;
		}
		uint32_t w = fInfo.width;
		uint32_t h = fInfo.height;
		uint32_t p = fInfo.pitch;
		if (!w || !h || !p) {
			w = 1920u;
			h = 1080u;
			p = (w * 4u + 63u) & ~63u;
		}
		unsigned long long bytes = (unsigned long long)p * h;
		if (fInfo.scanout_bytes && bytes > fInfo.scanout_bytes) {
			IOLockUnlock(fLock);
			return kIOReturnNotReady;
		}
		r->handle = fInfo.scanout_md;
		r->kva = fInfo.scanout_kva;
		r->phys = fInfo.scanout_phys ? fInfo.scanout_phys : (0x100000000ULL + (uint64_t)fInfo.surf_ggtt);
		r->actualSize = bytes;
		r->size = bytes;
		r->width = w;
		r->height = h;
		r->pitch = p;
		IOLockUnlock(fLock);
		return kIOReturnSuccess;
	}
	return IOFramebuffer::callPlatformFunction(fn, wait, p1, p2, p3, p4);
}
