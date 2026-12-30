// Copyright (c) 2026 KSLengYu
// SPDX-License-Identifier: MIT
/*
 * XeGfx external DP XNU integration:
 *   - boot-arg gates: xegfxextdp=probe|arm|desktop, xegfxextport=<0..3>, xegfxextmode=<WxH@Hz>
 *   - read-only OpRegion/VBT reader
 *   - wired 36 MiB scanout buffer + GGTT mapping (only when arm or desktop)
 *   - XeGfxExtDisplay nub published under GFX0 (only when desktop)
 *   - sysctls: debug.xegfx_extdp_mode, debug.xegfx_extdp_status, debug.xegfx_extdp_ctrl
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLocks.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/c++/OSNumber.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <string.h>

#include "xg_extdp.h"

static int gExtMode = XG_EXTDP_BOOT_OFF;
static int gExtPortOverride = -1;
static int gExtModeIdxOverride = -1;
static struct xg_extdp_opts gExtOpts = { 0u, -1, -1, -1, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
static xg_u32 gExtPipeCrc0 = 0u, gExtPipeCrc1 = 0u;
static xg_u32 gExtPipeCrcCtlRb0 = 0u, gExtPipeCrcCtlRb1 = 0u;
static int gExtPipeCrcOk = 0, gExtCrcArmRc = 0;
static bool gExtStage4Done = false;
static bool gExtNubPublished = false;
static volatile bool gExtSuspended = false;
static bool gExtWasActiveBeforeSuspend = false;
static int gExtSavedTc = -1;
static int gExtSavedModeIdx = -1;
static thread_call_t gExtResumeCall = nullptr;
static volatile bool gExtResumePending = false;
static IOLock *gExtLock = nullptr;

static IOBufferMemoryDescriptor *gExtBuf = nullptr;
static IOMemoryMap *gExtMap = nullptr;
static void *gExtKva = nullptr;
static xg_u64 gExtPhys = 0;
static bool gExtContig = false;
static xg_u32 gExtGgtt = 0;
static xg_u64 gExtPhysPages[XG_EXTDP_SCANOUT_BYTES / 4096u];

static xg_u8 *gExtVbt = nullptr;
static xg_u32 gExtVbtLen = 0;
static struct xg_extdp_probe_report gExtLastProbe;
static bool gExtHasProbe = false;
static char gExtStatus[16384] = "extdp: disabled (boot with xegfxextdp=probe|arm|desktop)\n";
static char gExtWatchBuf[3072] = "";
static char gExtDdcBuf[128] = "";

static inline bool
ext_eq(const char *a, const char *b)
{
	return strcmp(a, b) == 0;
}

static inline bool
ext_starts(const char *s, const char *pfx)
{
	return strncmp(s, pfx, strlen(pfx)) == 0;
}

static inline int
ext_parse_uint(const char *s, int *out)
{
	int v = 0, any = 0;
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		s++;
		any = 1;
	}
	if (!any)
		return -1;
	*out = v;
	return 0;
}

static inline const char *
ext_find_kv(const char *cmd, const char *key)
{
	size_t kl = strlen(key);
	const char *p = cmd;
	while (*p) {
		if ((p == cmd || p[-1] == ' ') && strncmp(p, key, kl) == 0 && p[kl] == '=')
			return p + kl + 1;
		p++;
	}
	return nullptr;
}

static void
ext_flush_wc(void *kva, size_t bytes)
{
	if (!kva || !bytes)
		return;
	unsigned char *p = (unsigned char *)((uintptr_t)kva & ~(uintptr_t)63);
	unsigned char *end = (unsigned char *)kva + bytes;
	for (; p < end; p += 64)
		__asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
	__asm__ volatile("sfence" ::: "memory");
}

static IOPCIDevice *
ext_find_igpu(void)
{
	OSDictionary *m = IOService::serviceMatching("IOPCIDevice");
	OSIterator *it = m ? IOService::getMatchingServices(m) : nullptr;
	IOPCIDevice *found = nullptr;

	OSSafeReleaseNULL(m);
	if (!it)
		return nullptr;
	while (OSObject *o = it->getNextObject()) {
		IOPCIDevice *p = OSDynamicCast(IOPCIDevice, o);
		if (p && p->configRead16(kIOPCIConfigVendorID) == 0x8086 &&
		    p->configRead8(kIOPCIConfigClassCode + 2) == 0x03) {
			uint8_t sub = p->configRead8(kIOPCIConfigClassCode + 1);
			if (sub == 0x00 || sub == 0x80) {
				found = p;
				found->retain();
				break;
			}
		}
	}
	it->release();
	return found;
}

/* Strictly read-only Intel OpRegion / VBT extraction */
static void
ext_read_vbt_ro(void)
{
	if (gExtVbt)
		return;
	IOPCIDevice *gpu = ext_find_igpu();
	if (!gpu)
		return;
	uint32_t asls = gpu->configRead32(0xFC);
	gpu->release();
	if (asls == 0 || asls == 0xFFFFFFFFu)
		return;
	IODeviceMemory *opm = IODeviceMemory::withRange((IOPhysicalAddress)asls, 8192u);
	if (!opm)
		return;
	IOMemoryMap *map = opm->map(kIOMapInhibitCache);
	opm->release();
	if (!map)
		return;
	const xg_u8 *op = (const xg_u8 *)map->getVirtualAddress();
	static const char sig[17] = "IntelGraphicsMem";
	if (memcmp(op, sig, 16) == 0) {
		xg_u8 minor = op[22], major = op[23];
		xg_u32 mboxes = xgd_le32(op + 88);
		xg_u64 rvda = (xg_u64)xgd_le32(op + 0x300 + 186) |
			      ((xg_u64)xgd_le32(op + 0x300 + 190) << 32);
		xg_u32 rvds = xgd_le32(op + 0x300 + 194);
		if (major >= 2u && rvda && rvds && rvds <= (1u << 20)) {
			xg_u64 phys = rvda;
			if (major > 2u || minor >= 1u) {
				if (rvda >= 8192u)
					phys = (xg_u64)asls + rvda;
				else
					phys = 0;
			}
			if (phys) {
				IODeviceMemory *vm = IODeviceMemory::withRange((IOPhysicalAddress)phys, rvds);
				IOMemoryMap *vmap = vm ? vm->map(kIOMapInhibitCache) : nullptr;
				if (vm) vm->release();
				if (vmap) {
					gExtVbt = (xg_u8 *)IOMalloc(rvds);
					if (gExtVbt) {
						memcpy(gExtVbt, (const void *)vmap->getVirtualAddress(), rvds);
						gExtVbtLen = rvds;
					}
					vmap->release();
				}
			}
		}
		if (!gExtVbt) {
			xg_u32 sz = ((mboxes & (1u << 4)) ? 0x1C00u : 8192u) - 0x400u;
			gExtVbt = (xg_u8 *)IOMalloc(sz);
			if (gExtVbt) {
				memcpy(gExtVbt, op + 0x400u, sz);
				gExtVbtLen = sz;
			}
		}
	}
	map->release();
}

static void ext_free_scanout_buf(void);

static bool
ext_ensure_scanout_buf(void)
{
	if (gExtBuf && gExtKva && gExtGgtt)
		return true;
	const xg_u32 bytes = XG_EXTDP_SCANOUT_BYTES;
	const xg_u32 npages = bytes / 4096u;
	if (!gExtBuf) {
		/* Try physically contiguous first so getApertureRange can hand out a direct range */
		gExtBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
		    kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous,
		    bytes, 0x7FFFFFF000ULL);
		if (gExtBuf) {
			gExtContig = true;
		} else {
			gExtBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(
			    kernel_task, kIODirectionInOut, bytes, 0x7FFFFFF000ULL);
			gExtContig = false;
		}
		if (!gExtBuf) {
			IOLog("XeGfxExtDP: failed to allocate %u B scanout buffer\n", bytes);
			return false;
		}
		if (gExtBuf->prepare() != kIOReturnSuccess) {
			gExtBuf->release();
			gExtBuf = nullptr;
			return false;
		}
		gExtMap = gExtBuf->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
		if (!gExtMap) {
			gExtBuf->complete();
			gExtBuf->release();
			gExtBuf = nullptr;
			return false;
		}
		gExtKva = (void *)gExtMap->getVirtualAddress();
		bzero(gExtKva, bytes);
		ext_flush_wc(gExtKva, bytes);
		if (gExtContig) {
			IOByteCount seg = 0;
			gExtPhys = gExtBuf->getPhysicalSegment(0, &seg, kIOMemoryMapperNone);
		} else {
			gExtPhys = 0;
		}
		for (xg_u32 k = 0; k < npages; ) {
			IOByteCount len = 0;
			addr64_t pa = gExtBuf->getPhysicalSegment((IOByteCount)k << 12, &len, kIOMemoryMapperNone);
			if (!pa || (pa & 0xFFFu) || len < 4096u) {
				IOLog("XeGfxExtDP: scanout page %u invalid pa=0x%llx len=%llu\n",
				    k, (unsigned long long)pa, (unsigned long long)len);
				bzero(gExtPhysPages, sizeof(gExtPhysPages));
				ext_free_scanout_buf();
				return false;
			}
			xg_u32 run = (xg_u32)(len >> 12);
			if (k + run > npages) run = npages - k;
			for (xg_u32 s = 0; s < run; s++)
				gExtPhysPages[k + s] = pa + ((addr64_t)s << 12);
			k += run;
		}
	}
	if (!gExtGgtt) {
		int rc = xg_i915_extdp_map_ggtt(gExtPhysPages, npages, &gExtGgtt);
		if (rc != 0) {
			IOLog("XeGfxExtDP: GGTT map failed rc=%d\n", rc);
			return false;
		}
	}
	return true;
}

static void
ext_free_scanout_buf(void)
{
	xg_i915_extdp_unmap_ggtt();
	gExtGgtt = 0;
	if (gExtMap) {
		gExtMap->release();
		gExtMap = nullptr;
	}
	gExtKva = nullptr;
	gExtPhys = 0;
	gExtContig = false;
	if (gExtBuf) {
		gExtBuf->complete();
		gExtBuf->release();
		gExtBuf = nullptr;
	}
}

static void
ext_fmt_add(int *off, int cap, const char *fmt, ...)
{
	va_list ap;
	if (*off >= cap - 1)
		return;
	va_start(ap, fmt);
	int n = vsnprintf(gExtStatus + *off, (size_t)(cap - *off), fmt, ap);
	va_end(ap);
	if (n > 0)
		*off = (*off + n < cap) ? (*off + n) : (cap - 1);
}

static void
ext_format_status(void)
{
	struct xg_extdp_ctx c;
	xg_i915_extdp_get_ctx(&c);
	static const char *const kBoot[] = { "off", "probe", "arm", "desktop" };
	static const char *const kMode[] = { "none", "dp-alt", "tbt-alt", "legacy" };
	int off = 0;
	const int cap = (int)sizeof(gExtStatus);

	ext_fmt_add(&off, cap,
	    "extdp mode=%s(%d) port_ovr=%d active=%u err=%d ggtt=0x%08x contig=%u\n",
	    kBoot[gExtMode & 3], gExtMode, gExtPortOverride,
	    (unsigned)c.active, c.last_err, (unsigned)gExtGgtt, (unsigned)gExtContig);
	if (c.active) {
		const struct xg_extdp_timing *t = &c.active_mode;
		struct xg_extdp_diag d = c.post_diag;
		struct xg_extdp_diag live;
		if (xg_i915_extdp_read_diag(&live, 1) == 0)
			d = live;
		ext_fmt_add(&off, cap,
		    "pipeB: TC%u (%s) %ux%u@%u.%03uHz pitch=%u modes=%u sel=%u link=%uKHz x%u cr=%u eq=%u rev=%u lttpr=%u(nt=%u) eqp=%u ssc=%u vb=%u bpc=%u sync=%u clat=%u pa=%u tr=%02x/%02x/%02x/%02x ltr=%02x/%02x/%02x/%02x frm=%u->%u name='%s'\n",
		    (unsigned)(c.tc + 1u), kMode[c.tc_mode & 3],
		    (unsigned)t->hactive, (unsigned)t->vactive,
		    (unsigned)(t->refresh_mhz / 1000u), (unsigned)(t->refresh_mhz % 1000u),
		    (unsigned)c.pitch, (unsigned)c.modes.count, (unsigned)c.mode_idx,
		    (unsigned)c.link_rate_khz, (unsigned)c.lanes,
		    (unsigned)c.cr_ok, (unsigned)c.eq_ok,
		    (unsigned)c.lane_reversal, (unsigned)c.lttpr_count, (unsigned)c.lttpr_nt,
		    (unsigned)c.eq_pat_used, (unsigned)c.ssc_enabled, (unsigned)c.vblank_vactive,
		    (unsigned)c.bpc_used, (unsigned)c.msa_sync_used, (unsigned)c.ctx_lat_used, (unsigned)c.pa_parity_used,
		    (unsigned)c.train_byte[0], (unsigned)c.train_byte[1],
		    (unsigned)c.train_byte[2], (unsigned)c.train_byte[3],
		    (unsigned)c.lttpr_train_byte[0], (unsigned)c.lttpr_train_byte[1],
		    (unsigned)c.lttpr_train_byte[2], (unsigned)c.lttpr_train_byte[3],
		    (unsigned)c.frm_start, (unsigned)c.frm_after,
		    c.modes.name);
		ext_fmt_add(&off, cap,
		    "timing: clk=%uKHz h=%u/%u/%u/%u v=%u/%u/%u/%u pol=%u/%u\n",
		    (unsigned)t->clock_khz,
		    (unsigned)t->hactive, (unsigned)t->hblank, (unsigned)t->hso, (unsigned)t->hsw,
		    (unsigned)t->vactive, (unsigned)t->vblank, (unsigned)t->vso, (unsigned)t->vsw,
		    (unsigned)t->hpos, (unsigned)t->vpos);
		ext_fmt_add(&off, cap,
		    "diag: tconf=%08x func=%08x clk=%08x tp=%08x/%08x pclk=%08x mn=%08x/%08x/%08x/%08x ctxlat=%u pctl=%08x live=%08x dsl=%u frm=%u iir=%08x pm=%08x/%08x dpcd200=%02x/%02x/%02x/%02x/%02x/%02x(ok=%u)\n",
		    (unsigned)d.trans_conf, (unsigned)d.trans_ddi_func, (unsigned)d.trans_clk_sel,
		    (unsigned)d.dp_tp_ctl, (unsigned)d.dp_tp_stat, (unsigned)d.pclk_ctl,
		    (unsigned)d.data_m1, (unsigned)d.data_n1, (unsigned)d.link_m1, (unsigned)d.link_n1,
		    (unsigned)d.ctx_lat, (unsigned)d.plane_ctl, (unsigned)d.plane_surflive,
		    (unsigned)(d.pipe_dsl & 0xFFFFFu), (unsigned)d.pipe_frm, (unsigned)d.pipe_iir,
		    (unsigned)d.pmdemand0, (unsigned)d.pmdemand1,
		    (unsigned)d.dpcd_200[0], (unsigned)d.dpcd_200[1], (unsigned)d.dpcd_200[2],
		    (unsigned)d.dpcd_200[3], (unsigned)d.dpcd_200[4], (unsigned)d.dpcd_200[5],
		    (unsigned)d.dpcd_ok);
		ext_fmt_add(&off, cap,
		    "dpcd: cap=%02x/%02x/%02x/%02x/%02x/%02x lttpr=%02x/%02x/%02x/%02x/%02x/%02x cfg=%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x pwr=%02x(ext=%u)\n",
		    (unsigned)c.dpcd[0], (unsigned)c.dpcd[1], (unsigned)c.dpcd[2],
		    (unsigned)c.dpcd[3], (unsigned)c.dpcd[4], (unsigned)c.dpcd[5],
		    (unsigned)c.lttpr_caps[0], (unsigned)c.lttpr_caps[1], (unsigned)c.lttpr_caps[2],
		    (unsigned)c.lttpr_caps[3], (unsigned)c.lttpr_caps[4], (unsigned)c.lttpr_caps[5],
		    (unsigned)d.dpcd_100[0], (unsigned)d.dpcd_100[1], (unsigned)d.dpcd_100[2],
		    (unsigned)d.dpcd_100[3], (unsigned)d.dpcd_100[4], (unsigned)d.dpcd_100[5],
		    (unsigned)d.dpcd_100[6], (unsigned)d.dpcd_100[7], (unsigned)d.dpcd_100[8],
		    (unsigned)d.dpcd_600, (unsigned)d.dpcd_ext_ok);
		ext_fmt_add(&off, cap,
		    "dpcd2: raw=%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x ext=%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x(p=%u) mstm=%02x/%02x edp=%02x esi=%02x/%02x/%02x/%02x/%02x/%02x lphy=%02x/%02x/%02x/%02x/%02x edid18=%02x/%02x/%02x(ok=%u)\n",
		    (unsigned)c.dpcd_raw[0], (unsigned)c.dpcd_raw[1], (unsigned)c.dpcd_raw[2], (unsigned)c.dpcd_raw[3],
		    (unsigned)c.dpcd_raw[4], (unsigned)c.dpcd_raw[5], (unsigned)c.dpcd_raw[6], (unsigned)c.dpcd_raw[7],
		    (unsigned)c.dpcd_raw[8], (unsigned)c.dpcd_raw[9], (unsigned)c.dpcd_raw[10], (unsigned)c.dpcd_raw[11],
		    (unsigned)c.dpcd_raw[12], (unsigned)c.dpcd_raw[13], (unsigned)c.dpcd_raw[14], (unsigned)c.dpcd_raw[15],
		    (unsigned)c.dpcd_ext[0], (unsigned)c.dpcd_ext[1], (unsigned)c.dpcd_ext[2], (unsigned)c.dpcd_ext[3],
		    (unsigned)c.dpcd_ext[4], (unsigned)c.dpcd_ext[5], (unsigned)c.dpcd_ext[6], (unsigned)c.dpcd_ext[7],
		    (unsigned)c.dpcd_ext[8], (unsigned)c.dpcd_ext[9], (unsigned)c.dpcd_ext[10], (unsigned)c.dpcd_ext[11],
		    (unsigned)c.dpcd_ext[12], (unsigned)c.dpcd_ext[13], (unsigned)c.dpcd_ext[14], (unsigned)c.dpcd_ext[15],
		    (unsigned)c.dpcd_ext_present,
		    (unsigned)d.dpcd_021, (unsigned)d.dpcd_111, (unsigned)d.dpcd_10a,
		    (unsigned)d.dpcd_esi[0], (unsigned)d.dpcd_esi[1], (unsigned)d.dpcd_esi[2],
		    (unsigned)d.dpcd_esi[3], (unsigned)d.dpcd_esi[4], (unsigned)d.dpcd_esi[5],
		    (unsigned)d.lttpr_phy1[0], (unsigned)d.lttpr_phy1[1], (unsigned)d.lttpr_phy1[2],
		    (unsigned)d.lttpr_phy1[3], (unsigned)d.lttpr_phy1[4],
		    (unsigned)c.edid[18], (unsigned)c.edid[19], (unsigned)c.edid[20],
		    (unsigned)d.dpcd_extra_ok);
		ext_fmt_add(&off, cap,
		    "diag2: dc=%08x pb2=%08x pb3=%08x msa=%08x dip=%08x pchk=%08x pica=%08x tcss=%08x adj=%02x/%02x sym=%04x/%04x/%04x/%04x\n",
		    (unsigned)d.dc_state, (unsigned)d.pb2, (unsigned)d.pb3,
		    (unsigned)d.msa_misc_b, (unsigned)d.dip_ctl, (unsigned)d.plane_chicken_b,
		    (unsigned)d.pica_now, (unsigned)d.tcss_now,
		    (unsigned)d.dpcd_200[6], (unsigned)d.dpcd_200[7],
		    (unsigned)((xg_u16)d.dpcd_210[0] | ((xg_u16)d.dpcd_210[1] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[2] | ((xg_u16)d.dpcd_210[3] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[4] | ((xg_u16)d.dpcd_210[5] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[6] | ((xg_u16)d.dpcd_210[7] << 8)));
		ext_fmt_add(&off, cap,
		    "diag3: pb1=%08x ddi=%08x htot=%08x hblk=%08x hsyn=%08x vtot=%08x vblk=%08x vsyn=%08x src=%08x misc=%08x misc2=%08x chk=%08x\n",
		    (unsigned)d.pb1, (unsigned)d.ddi_buf,
		    (unsigned)d.htotal, (unsigned)d.hblank, (unsigned)d.hsync,
		    (unsigned)d.vtotal, (unsigned)d.vblank, (unsigned)d.vsync,
		    (unsigned)d.pipesrc, (unsigned)d.pipe_misc, (unsigned)d.pipe_misc2,
		    (unsigned)d.pipe_chicken);
		ext_fmt_add(&off, cap,
		    "diag4: chkt=%08x vrr=%08x dss1=%08x dss2=%08x aud2=%08x pdmc=%08x cg0=%08x arb=%08x/%08x dbox=%08x gam=%08x csc=%08x pcol=%08x\n",
		    (unsigned)d.chicken_trans_b, (unsigned)d.vrr_ctl_b,
		    (unsigned)d.dss1_b, (unsigned)d.dss2_b, (unsigned)d.aud_dp2_b,
		    (unsigned)d.pipedmc_ctl, (unsigned)d.clkgate0,
		    (unsigned)d.disp_arb, (unsigned)d.disp_arb2,
		    (unsigned)d.dbox_b, (unsigned)d.gamma_b, (unsigned)d.csc_b, (unsigned)d.pcol_b);
		ext_fmt_add(&off, cap,
		    "diag5: valf=%u comp=%08x c20(ok=%u)=%02x/%02x/%02x txctl=%02x/%02x/%02x/%02x vdr=%02x/%02x/%02x sram=%04x/%04x/%04x/%04x/%04x\n",
		    (unsigned)d.ddi_valfreq, (unsigned)d.dp_comp_ctl_b, (unsigned)d.c20_ok,
		    (unsigned)d.c20_serdes, (unsigned)d.c20_cwidth, (unsigned)d.c20_ovrd,
		    (unsigned)d.c20_txctl[0], (unsigned)d.c20_txctl[1],
		    (unsigned)d.c20_txctl[2], (unsigned)d.c20_txctl[3],
		    (unsigned)d.c20_vdr[0], (unsigned)d.c20_vdr[1], (unsigned)d.c20_vdr[2],
		    (unsigned)d.c20_tx0, (unsigned)d.c20_tx1, (unsigned)d.c20_cmn0,
		    (unsigned)d.c20_mpllb0, (unsigned)d.c20_mpllb1);
		ext_fmt_add(&off, cap,
		    "oui(ok=%u): sink=%02x%02x%02x(%02x%02x%02x%02x%02x%02x) br=%02x%02x%02x lphy=%02x/%02x/%02x/%02x/%02x crc(ok=%u)=%04x/%04x/%04x/%02x\n",
		    (unsigned)d.oui_ok,
		    (unsigned)d.sink_oui[0], (unsigned)d.sink_oui[1], (unsigned)d.sink_oui[2],
		    (unsigned)d.sink_oui[3], (unsigned)d.sink_oui[4], (unsigned)d.sink_oui[5],
		    (unsigned)d.sink_oui[6], (unsigned)d.sink_oui[7], (unsigned)d.sink_oui[8],
		    (unsigned)d.branch_oui[0], (unsigned)d.branch_oui[1], (unsigned)d.branch_oui[2],
		    (unsigned)d.lttpr_phy_cfg[0], (unsigned)d.lttpr_phy_cfg[1],
		    (unsigned)d.lttpr_phy_cfg[2], (unsigned)d.lttpr_phy_cfg[3], (unsigned)d.lttpr_phy_cfg[4],
		    (unsigned)d.sink_crc_ok,
		    (unsigned)d.sink_crc[0], (unsigned)d.sink_crc[1], (unsigned)d.sink_crc[2],
		    (unsigned)d.sink_crc_misc);
		ext_fmt_add(&off, cap,
		    "lttpr_st: %02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x/%02x(ok=%u)\n",
		    (unsigned)d.lttpr_st[0], (unsigned)d.lttpr_st[1], (unsigned)d.lttpr_st[2],
		    (unsigned)d.lttpr_st[3], (unsigned)d.lttpr_st[4], (unsigned)d.lttpr_st[5],
		    (unsigned)d.lttpr_st[6], (unsigned)d.lttpr_st[7], (unsigned)d.lttpr_st[8],
		    (unsigned)d.lttpr_st[9], (unsigned)d.lttpr_st[10], (unsigned)d.lttpr_st[11],
		    (unsigned)d.lttpr_st[12], (unsigned)d.lttpr_st_ok);
		ext_fmt_add(&off, cap,
		    "diag6: isr=%08x vrr=%08x/%08x/%08x/%08x(pre=%x/%x/%x/%x) pcfg=%08x idle=%u(%08x) dsc=%02x/%02x/%02x fec=%02x/%02x/%02x t270=%02x(arm=%d) pcrc=%08x->%08x(ok=%d) r5=tpo%u/ps%u/ne%u/im%u/tu%u/nd%u\n",
		    (unsigned)d.pipe_isr_b,
		    (unsigned)d.vrr_vmax_b, (unsigned)d.vrr_vmin_b,
		    (unsigned)d.vrr_flip_b, (unsigned)d.trans_push_b,
		    (unsigned)c.pre_vrr_vmax, (unsigned)c.pre_vrr_vmin,
		    (unsigned)c.pre_vrr_flip, (unsigned)c.pre_trans_push,
		    (unsigned)d.pica_cfg, (unsigned)c.idle_done_ok, (unsigned)c.tp_stat_idle,
		    (unsigned)c.dpcd_dsc_cap, (unsigned)c.dpcd_dsc_pre, (unsigned)d.dpcd_160,
		    (unsigned)c.dpcd_fec_cap, (unsigned)c.dpcd_fec_pre, (unsigned)d.dpcd_120,
		    (unsigned)d.dpcd_270, gExtCrcArmRc,
		    (unsigned)gExtPipeCrc0, (unsigned)gExtPipeCrc1, gExtPipeCrcOk,
		    (unsigned)c.tp_order_used, (unsigned)c.port_sel_used,
		    (unsigned)c.no_enh_used, (unsigned)c.ign_msa_used,
		    (unsigned)c.tu_used, (unsigned)c.no_d3_used);
		ext_fmt_add(&off, cap,
		    "diag7: pipe=%c isrB_burst=%04x isrA_burst=%04x ier=%08x/%08x imrB=%08x crcCtlRb=%08x/%08x crc2B=%08x wmB=%08x/%08x/sagv=%08x pbufB=%08x ltB=%08x r6=np%u/db%u/w%u/pp%u/pc%u\n",
		    (c.pipe_idx == 2u) ? 'C' : 'B',
		    (unsigned)d.isr_b_burst, (unsigned)d.isr_a_burst,
		    (unsigned)d.pipe_ier_a, (unsigned)d.pipe_ier_b,
		    (unsigned)d.pipe_imr_b,
		    (unsigned)gExtPipeCrcCtlRb0, (unsigned)gExtPipeCrcCtlRb1,
		    (unsigned)d.crc_res2_b,
		    (unsigned)d.wm_b0, (unsigned)d.wm_b1, (unsigned)d.wm_b_sagv,
		    (unsigned)d.pbuf_b, (unsigned)d.ltime_b,
		    (unsigned)c.no_plane_used, (unsigned)c.dbox_pa_used,
		    (unsigned)c.wm0_only_used, (unsigned)c.plane_pa_used,
		    (unsigned)(c.pipe_idx == 2u ? 1u : 0u));
		ext_fmt_add(&off, cap,
		    "aud: en=%u sads=%u spk=0x%02x eld=%uB pbuf=%08x freq=%08x vld=%08x cfg=%08x dip=%08x be=%08x chk=%08x ts=%u/%u pconv=%08x\n",
		    (unsigned)c.audio_enabled, (unsigned)c.audio_sads,
		    (unsigned)c.audio_spk_alloc, (unsigned)c.eld_len,
		    (unsigned)d.aud_pin_buf, (unsigned)d.aud_freq, (unsigned)d.aud_pin_vld,
		    (unsigned)d.aud_cfg, (unsigned)d.aud_dip, (unsigned)d.aud_be,
		    (unsigned)d.aud_chk, (unsigned)d.aud_ts_m, (unsigned)d.aud_ts_n,
		    (unsigned)d.aud_pipe_conv);
		if (gExtDdcBuf[0] != '\0')
			ext_fmt_add(&off, cap, "%s", gExtDdcBuf);
	} else if (c.last_err != 0) {
		ext_fmt_add(&off, cap,
		    "last_fail: err=%d TC%u(%s) pin=%u(%uL) dpcd=%02x/%02x/%02x edid=%uB modes=%u rate=%uKHz x%u cr=%u eq=%u frm=%u->%u\n",
		    c.last_err, (unsigned)(c.tc + 1u), kMode[c.tc_mode & 3],
		    (unsigned)c.pin_assign, (unsigned)c.max_tc_lanes,
		    (unsigned)c.dpcd[0], (unsigned)c.dpcd[1], (unsigned)c.dpcd[2],
		    (unsigned)c.edid_len, (unsigned)c.modes.count,
		    (unsigned)c.link_rate_khz, (unsigned)c.lanes,
		    (unsigned)c.cr_ok, (unsigned)c.eq_ok,
		    (unsigned)c.frm_start, (unsigned)c.frm_after);
	}
	{
		struct xg_extdp_diag pa;
		if (xg_i915_extdp_read_diag(&pa, 0) == 0) {
			ext_fmt_add(&off, cap,
			    "pA: tp=%08x/%08x func=%08x msa=%08x misc=%08x chk=%08x pchk=%08x dc=%08x\n",
			    (unsigned)pa.pa_tp_ctl, (unsigned)pa.pa_tp_stat,
			    (unsigned)pa.pa_func, (unsigned)pa.pa_msa,
			    (unsigned)pa.pa_misc, (unsigned)pa.pa_chk,
			    (unsigned)pa.pa_pchk, (unsigned)pa.dc_state);
			ext_fmt_add(&off, cap,
			    "pA2: htot=%08x hblk=%08x hsyn=%08x vtot=%08x vblk=%08x vsyn=%08x src=%08x clat=%u clk=%08x chkt=%08x vrr=%08x dip=%08x dss1=%08x\n",
			    (unsigned)pa.pa_htotal, (unsigned)pa.pa_hblank, (unsigned)pa.pa_hsync,
			    (unsigned)pa.pa_vtotal, (unsigned)pa.pa_vblank, (unsigned)pa.pa_vsync,
			    (unsigned)pa.pa_srcsz, (unsigned)pa.pa_ctxlat, (unsigned)pa.pa_clksel,
			    (unsigned)pa.pa_chkt, (unsigned)pa.pa_vrr, (unsigned)pa.pa_dip, (unsigned)pa.pa_dss1);
			ext_fmt_add(&off, cap,
			    "pA3: mn=%08x/%08x/%08x/%08x misc2=%08x dbox=%08x pctl=%08x pcol=%08x gam=%08x csc=%08x ddi=%08x pb1=%08x pclk=%08x\n",
			    (unsigned)pa.pa_dm1, (unsigned)pa.pa_dn1, (unsigned)pa.pa_lm1, (unsigned)pa.pa_ln1,
			    (unsigned)pa.pa_misc2, (unsigned)pa.pa_dbox, (unsigned)pa.pa_pctl, (unsigned)pa.pa_pcol,
			    (unsigned)pa.pa_gamma, (unsigned)pa.pa_csc,
			    (unsigned)pa.pa_ddi, (unsigned)pa.pa_pb1, (unsigned)pa.pa_pclk);
			{
				xg_u64 pte_a = 0ULL, pte_b = 0ULL;
				xg_i915_extdp_get_ptes(&pte_a, &pte_b);
				ext_fmt_add(&off, cap,
				    "pA4: isrA=%08x iirA=%08x ierA=%08x crcA=%08x/%08x wmA=%08x/%08x ltA=%08x lat=%08x/%08x/%08x abox=%08x/%08x/%08x bud=%08x/%08x fuse=%08x pteA=%016llx pteB=%016llx\n",
				    (unsigned)pa.pipe_isr_a, (unsigned)pa.pipe_iir_a, (unsigned)pa.pipe_ier_a,
				    (unsigned)pa.crc_ctl_a, (unsigned)pa.crc_res_a,
				    (unsigned)pa.wm_a0, (unsigned)pa.wm_a1, (unsigned)pa.ltime_a,
				    (unsigned)pa.lat_r0, (unsigned)pa.lat_r1, (unsigned)pa.lat_r2,
				    (unsigned)pa.abox0, (unsigned)pa.abox1, (unsigned)pa.abox2,
				    (unsigned)pa.buddy0, (unsigned)pa.buddy1, (unsigned)pa.fuse,
				    (unsigned long long)pte_a, (unsigned long long)pte_b);
			}
		}
	}
	if (gExtWatchBuf[0] != '\0')
		ext_fmt_add(&off, cap, "%s", gExtWatchBuf);
	{
		struct xg_extdp_td_trace td;
		xg_i915_extdp_get_td_trace(&td);
		if (td.valid) {
			ext_fmt_add(&off, cap,
			    "td_hpd(TC%u): 0=%02x/%x 1=%02x/%x 2=%02x/%x 3=%02x/%x 4=%02x/%x 5=%02x/%x 6=%02x/%x 7=%02x/%x 8=%02x/%x 9=%02x/%x 10=%02x/%x 11=%02x/%x 12=%02x/%x\n",
			    (unsigned)(td.tc + 1u),
			    (unsigned)(td.tcss[0] & 0xFFu), (unsigned)((td.pica[0] >> 16) & 0xFu),
			    (unsigned)(td.tcss[1] & 0xFFu), (unsigned)((td.pica[1] >> 16) & 0xFu),
			    (unsigned)(td.tcss[2] & 0xFFu), (unsigned)((td.pica[2] >> 16) & 0xFu),
			    (unsigned)(td.tcss[3] & 0xFFu), (unsigned)((td.pica[3] >> 16) & 0xFu),
			    (unsigned)(td.tcss[4] & 0xFFu), (unsigned)((td.pica[4] >> 16) & 0xFu),
			    (unsigned)(td.tcss[5] & 0xFFu), (unsigned)((td.pica[5] >> 16) & 0xFu),
			    (unsigned)(td.tcss[6] & 0xFFu), (unsigned)((td.pica[6] >> 16) & 0xFu),
			    (unsigned)(td.tcss[7] & 0xFFu), (unsigned)((td.pica[7] >> 16) & 0xFu),
			    (unsigned)(td.tcss[8] & 0xFFu), (unsigned)((td.pica[8] >> 16) & 0xFu),
			    (unsigned)(td.tcss[9] & 0xFFu), (unsigned)((td.pica[9] >> 16) & 0xFu),
			    (unsigned)(td.tcss[10] & 0xFFu), (unsigned)((td.pica[10] >> 16) & 0xFu),
			    (unsigned)(td.tcss[11] & 0xFFu), (unsigned)((td.pica[11] >> 16) & 0xFu),
			    (unsigned)(td.tcss[12] & 0xFFu), (unsigned)((td.pica[12] >> 16) & 0xFu));
		}
	}
	if (c.modes.count > 0) {
		ext_fmt_add(&off, cap, "modes:");
		for (xg_u32 i = 0; i < c.modes.count && i < 8u; i++) {
			const struct xg_extdp_timing *m = &c.modes.list[i];
			ext_fmt_add(&off, cap, " [%u]%ux%u@%u.%03u(%u)",
			    (unsigned)i, (unsigned)m->hactive, (unsigned)m->vactive,
			    (unsigned)(m->refresh_mhz / 1000u), (unsigned)(m->refresh_mhz % 1000u),
			    (unsigned)m->clock_khz);
		}
		ext_fmt_add(&off, cap, "\n");
	}
	if (gExtHasProbe && off < cap - 64) {
		const struct xg_extdp_probe_report *r = &gExtLastProbe;
		ext_fmt_add(&off, cap,
		    "core: cdclk=%uKHz pw2=0x%08x pica=0x%08x sde=0x%08x mbus=0x%08x(join=%u) dbuf=%08x/%08x/%08x/%08x pA_conf=0x%08x pA_buf=0x%08x\n",
		    (unsigned)r->cdclk_khz, (unsigned)r->pwr_well_ctl2,
		    (unsigned)r->pica_isr, (unsigned)r->sde_isr,
		    (unsigned)r->mbus_ctl, (unsigned)r->mbus_joined,
		    (unsigned)r->dbuf_ctl[0], (unsigned)r->dbuf_ctl[1],
		    (unsigned)r->dbuf_ctl[2], (unsigned)r->dbuf_ctl[3],
		    (unsigned)r->pipe_a_conf, (unsigned)r->pipe_a_buf_cfg);
		for (xg_u32 tc = 0; tc < XGD_MAX_TC_PORTS && off < cap - 128; tc++) {
			const struct xg_extdp_port_probe *p = &r->tc[tc];
			ext_fmt_add(&off, cap,
			    "  TC%u: %s hpd(dp=%u tbt=%u leg=%u) tcss=0x%08x pa1=0x%08x pin=%u(%uL) pb1=0x%08x ddi=0x%08x aux=0x%08x\n",
			    (unsigned)(tc + 1u), kMode[p->mode & 3],
			    (unsigned)p->pica_dpalt, (unsigned)p->pica_tbt, (unsigned)p->sde_legacy,
			    (unsigned)p->tcss_status, (unsigned)p->dflex_pa1,
			    (unsigned)p->pin_assign, (unsigned)p->max_lanes,
			    (unsigned)p->port_buf_ctl1, (unsigned)p->ddi_buf_ctl, (unsigned)p->aux_ctl);
		}
		if (r->vbt_ok && off < cap - 64) {
			ext_fmt_add(&off, cap,
			    "vbt: ver=%u bdb=%u devs=%u\n", (unsigned)r->vbt_ver, (unsigned)r->bdb_ver, (unsigned)r->vbt_dev_count);
			for (xg_u32 i = 0; i < r->vbt_dev_count && off < cap - 80; i++) {
				const struct xg_extdp_vbt_dev *d = &r->vbt_devs[i];
				int ti = xgd_dvo_port_to_tc(d->dvo_port);
				char pbuf[8];
				if (ti >= 0) snprintf(pbuf, sizeof(pbuf), "TC%d", ti + 1);
				else strlcpy(pbuf, "other", sizeof(pbuf));
				ext_fmt_add(&off, cap,
				    "  dev[%u]: handle=0x%04x type=0x%04x dvo=%u(%s) aux=0x%02x tc=%u tbt=%u dp=%u hdmi=%u rev=%u lnt=%u c23=0x%02x\n",
				    (unsigned)i, (unsigned)d->handle, (unsigned)d->device_type,
				    (unsigned)d->dvo_port, pbuf, (unsigned)d->aux_channel,
				    (unsigned)d->is_type_c, (unsigned)d->is_tbt,
				    (unsigned)d->dp_support, (unsigned)d->hdmi_support,
				    (unsigned)d->lane_reversal, (unsigned)d->lttpr_non_transparent,
				    (unsigned)d->flags_c23);
			}
		} else if (off < cap - 40) {
			ext_fmt_add(&off, cap, "vbt: unavailable\n");
		}
	}
}

static int
ext_run_probe(void)
{
	ext_read_vbt_ro();
	int rc = xg_i915_extdp_probe(gExtVbt, gExtVbtLen, &gExtLastProbe);
	gExtHasProbe = (rc == 0);
	if (rc == 0) {
		xg_u8 mask = 0u;
		for (xg_u32 i = 0; i < gExtLastProbe.vbt_dev_count; i++) {
			const struct xg_extdp_vbt_dev *d = &gExtLastProbe.vbt_devs[i];
			int ti = xgd_dvo_port_to_tc(d->dvo_port);
			if (ti >= 0 && ti < 4 && d->lane_reversal)
				mask |= (xg_u8)(1u << (xg_u32)ti);
		}
		gExtOpts.vbt_rev_mask = mask;
		xg_i915_extdp_set_opts(&gExtOpts);
	}
	ext_format_status();
	if (rc == 0)
		IOLog("XeGfxExtDP: Stage 0 read-only probe:\n%s", gExtStatus);
	return rc;
}

static void
ext_fill_info(struct xg_extdp_info *info)
{
	struct xg_extdp_ctx c;
	xg_i915_extdp_get_ctx(&c);
	bzero(info, sizeof(*info));
	info->version = 1u;
	info->active = c.active;
	info->connected = gExtSuspended ? 0u : ((xg_i915_extdp_poll_hpd() != 0) ? 1u : 0u);
	info->tc = c.tc;
	info->tc_mode = c.tc_mode;
	info->lanes = c.lanes;
	info->max_tc_lanes = c.max_tc_lanes;
	info->contiguous = gExtContig ? 1u : 0u;
	info->pipe_idx = c.pipe_idx ? c.pipe_idx : (gExtOpts.use_pipe_c ? 2u : 1u);
	info->link_rate_khz = c.link_rate_khz;
	info->width = c.active_mode.hactive;
	info->height = c.active_mode.vactive;
	info->pitch = c.pitch;
	info->surf_ggtt = gExtGgtt;
	info->scanout_phys = gExtContig ? gExtPhys : 0;
	info->scanout_kva = gExtKva;
	info->scanout_md = gExtBuf;
	info->scanout_bytes = gExtBuf ? XG_EXTDP_SCANOUT_BYTES : 0;
	info->edid_len = c.edid_len;
	memcpy(info->edid, c.edid, sizeof(info->edid));
	info->modes = c.modes;
	info->active_mode_idx = c.mode_idx;
	info->active_mode = c.active_mode;
}

static bool
ext_link_locked_now(void)
{
	struct xg_extdp_ctx c;
	struct xg_extdp_diag d;
	xg_i915_extdp_get_ctx(&c);
	if (!c.active)
		return false;
	if (xg_i915_extdp_read_diag(&d, 1) != 0 || !d.dpcd_ok)
		return false;
	if (c.lanes == 1u)
		return (d.dpcd_200[2] & 0x07u) == 0x07u;
	if (c.lanes == 2u)
		return (d.dpcd_200[2] & 0x77u) == 0x77u && (d.dpcd_200[4] & 0x01u) != 0u;
	return (d.dpcd_200[2] & 0x77u) == 0x77u &&
	       (d.dpcd_200[3] & 0x77u) == 0x77u &&
	       (d.dpcd_200[4] & 0x01u) != 0u;
}

static int
ext_do_enable(int tc_ovr, int mode_idx, bool draw_bars)
{
	if (gExtMode < XG_EXTDP_BOOT_ARM)
		return -EPERM;
	if (!ext_ensure_scanout_buf())
		return -ENOMEM;
	gExtPipeCrc0 = 0u;
	gExtPipeCrc1 = 0u;
	gExtPipeCrcCtlRb0 = 0u;
	gExtPipeCrcCtlRb1 = 0u;
	gExtPipeCrcOk = 0;
	if (draw_bars && gExtKva) {
		bzero(gExtKva, 16u * 1024u * 1024u);
		ext_flush_wc(gExtKva, 16u * 1024u * 1024u);
	}
	xg_i915_extdp_set_opts(&gExtOpts);
	int rc = xg_i915_extdp_enable(tc_ovr >= 0 ? tc_ovr : gExtPortOverride,
				      gExtGgtt, XG_EXTDP_SCANOUT_BYTES,
				      mode_idx >= 0 ? mode_idx : gExtModeIdxOverride);
	if (rc == 0) {
		IOSleep(40);
		if (!ext_link_locked_now()) {
			IOLog("XeGfxExtDP: post-enable link lost (cold-boot drop), retrying once warm\n");
			xg_i915_extdp_disable();
			IOSleep(80);
			rc = xg_i915_extdp_enable(tc_ovr >= 0 ? tc_ovr : gExtPortOverride,
						  gExtGgtt, XG_EXTDP_SCANOUT_BYTES,
						  mode_idx >= 0 ? mode_idx : gExtModeIdxOverride);
		}
	}
	if (rc == 0 && draw_bars && gExtKva) {
		struct xg_extdp_ctx c;
		int r0, r1;
		xg_i915_extdp_get_ctx(&c);
		r0 = xg_i915_extdp_pipe_crc_ex(&gExtPipeCrc0, &gExtPipeCrcCtlRb0);
		xgd_draw_smpte_bars((xg_u32 *)gExtKva,
				    c.active_mode.hactive, c.active_mode.vactive,
				    c.pitch, c.tc);
		ext_flush_wc(gExtKva, (size_t)c.active_mode.vactive * c.pitch);
		r1 = xg_i915_extdp_pipe_crc_ex(&gExtPipeCrc1, &gExtPipeCrcCtlRb1);
		gExtPipeCrcOk = (r0 == 0 ? 1 : 0) | (r1 == 0 ? 2 : 0);
	}
	ext_format_status();
	return rc;
}

/* ---------- XeGfxExtDisplay nub (published ONLY under xegfxextdp=desktop) ---------- */

class XeGfxExtDisplay : public IOService {
	OSDeclareDefaultStructors(XeGfxExtDisplay)
public:
	using IOService::callPlatformFunction;
	IOReturn callPlatformFunction(const OSSymbol *name, bool wait,
				      void *p1, void *p2, void *p3, void *p4) override;
};
OSDefineMetaClassAndStructors(XeGfxExtDisplay, IOService)

IOReturn
XeGfxExtDisplay::callPlatformFunction(const OSSymbol *name, bool wait,
				      void *p1, void *p2, void *p3, void *p4)
{
	if (!name)
		return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
	if (name->isEqualTo(XG_EXTDP_FN_GET_INFO) && p1) {
		IOLockLock(gExtLock);
		ext_fill_info((struct xg_extdp_info *)p1);
		IOLockUnlock(gExtLock);
		return kIOReturnSuccess;
	}
	if (name->isEqualTo(XG_EXTDP_FN_POLL_HPD) && p1) {
		if (gExtSuspended)
			return kIOReturnNotReady;
		*(int *)p1 = xg_i915_extdp_poll_hpd();
		return kIOReturnSuccess;
	}
	if (name->isEqualTo(XG_EXTDP_FN_ENABLE)) {
		struct xg_extdp_mode_req *req = (struct xg_extdp_mode_req *)p1;
		int tc = req ? req->tc_override : gExtPortOverride;
		int mi = req ? req->mode_idx : -1;
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			if (p2) *(int *)p2 = -EBUSY;
			return kIOReturnNotReady;
		}
		int rc = ext_do_enable(tc, mi, false);
		IOLockUnlock(gExtLock);
		if (p2) *(int *)p2 = rc;
		return rc == 0 ? kIOReturnSuccess : kIOReturnError;
	}
	if (name->isEqualTo(XG_EXTDP_FN_DISABLE)) {
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			return kIOReturnNotReady;
		}
		xg_i915_extdp_disable();
		ext_format_status();
		IOLockUnlock(gExtLock);
		return kIOReturnSuccess;
	}
	if (name->isEqualTo(XG_EXTDP_FN_SET_MODE) && p1) {
		int mi = *(int *)p1;
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			if (p2) *(int *)p2 = -EBUSY;
			return kIOReturnNotReady;
		}
		int rc = (gExtMode >= XG_EXTDP_BOOT_ARM) ? xg_i915_extdp_set_mode(mi) : -EPERM;
		if (rc == 0) {
			IOSleep(40);
			if (!ext_link_locked_now()) {
				IOLog("XeGfxExtDP: post-setmode link lost, retrying once warm\n");
				xg_i915_extdp_disable();
				IOSleep(80);
				rc = xg_i915_extdp_set_mode(mi);
			}
		}
		ext_format_status();
		IOLockUnlock(gExtLock);
		if (p2) *(int *)p2 = rc;
		return rc == 0 ? kIOReturnSuccess : kIOReturnError;
	}
	if (name->isEqualTo(XG_EXTDP_FN_TEST_BARS)) {
		struct xg_extdp_mode_req *req = (struct xg_extdp_mode_req *)p1;
		int tc = req ? req->tc_override : gExtPortOverride;
		int mi = req ? req->mode_idx : -1;
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			if (p2) *(int *)p2 = -EBUSY;
			return kIOReturnNotReady;
		}
		int rc = ext_do_enable(tc, mi, true);
		IOLockUnlock(gExtLock);
		if (p2) *(int *)p2 = rc;
		return rc == 0 ? kIOReturnSuccess : kIOReturnError;
	}
	if (name->isEqualTo(XG_EXTDP_FN_I2C) && p1) {
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			if (p2) *(int *)p2 = -EBUSY;
			return kIOReturnNotReady;
		}
		int rc = xg_i915_extdp_i2c((struct xg_extdp_i2c_req *)p1);
		IOLockUnlock(gExtLock);
		if (p2) *(int *)p2 = rc;
		return rc == 0 ? kIOReturnSuccess : (rc == -ENXIO ? kIOReturnNotResponding : kIOReturnError);
	}
	if (name->isEqualTo(XG_EXTDP_FN_AUDIO_WAKE)) {
		int enable = ((uintptr_t)p1 != 0) ? 1 : 0;
		IOLockLock(gExtLock);
		if (gExtSuspended) {
			IOLockUnlock(gExtLock);
			if (p2) *(int *)p2 = -EBUSY;
			return kIOReturnNotReady;
		}
		int rc = xg_i915_extdp_audio_wake(enable);
		IOLockUnlock(gExtLock);
		if (p2) *(int *)p2 = rc;
		return rc == 0 ? kIOReturnSuccess : kIOReturnError;
	}
	return IOService::callPlatformFunction(name, wait, p1, p2, p3, p4);
}

static void
ext_publish_nub(void)
{
	if (gExtNubPublished || gExtMode != XG_EXTDP_BOOT_DESKTOP)
		return;
	IOPCIDevice *gpu = ext_find_igpu();
	if (!gpu)
		return;
	XeGfxExtDisplay *nub = OSTypeAlloc(XeGfxExtDisplay);
	if (!nub || !nub->init()) {
		OSSafeReleaseNULL(nub);
		gpu->release();
		return;
	}
	nub->setProperty("fb-index", 1ULL, 32);
	nub->setProperty("extdp-pipe", 2ULL, 32);
	nub->setProperty("xegfx-extdp-nub", kOSBooleanTrue);
	nub->setLocation("1");
	(void)xg_i915_extdp_audio_wake(1);
	gpu->setProperty("xegfx-audio-ready", kOSBooleanTrue);
	if (nub->attach(gpu)) {
		nub->registerService();
		gExtNubPublished = true;
		IOLog("XeGfxExtDP: published %s nub under GFX0 (fb-index=1, pipe=2)\n", XG_EXTDP_NUB_CLASS);
	}
	nub->release();
	gpu->release();
}

/* ---------- Sysctls ---------- */

static int
xegfx_extdp_status_sysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
	if (!gExtLock)
		return ENXIO;
	IOLockLock(gExtLock);
	if (gExtStage4Done && gExtMode >= XG_EXTDP_BOOT_ARM && !gExtSuspended)
		ext_format_status();
	size_t n = strlen(gExtStatus) + 1;
	int err = SYSCTL_OUT(req, gExtStatus, n);
	IOLockUnlock(gExtLock);
	return err;
}

static void
ext_watch_run(void)
{
	static const int kMs[10] = { 0, 500, 1000, 2000, 4000, 6000, 8000, 10000, 12000, 15000 };
	char wbuf[3072];
	int woff = 0, prev = 0;
	wbuf[0] = '\0';

	gExtCrcArmRc = xg_i915_extdp_sink_crc(1, nullptr, nullptr);

	for (int i = 0; i < 10 && woff < (int)sizeof(wbuf) - 1; i++) {
		int delta = kMs[i] - prev;
		prev = kMs[i];
		if (delta > 0) {
			IOLockUnlock(gExtLock);
			IOSleep((uint32_t)delta);
			IOLockLock(gExtLock);
		}
		struct xg_extdp_ctx c;
		xg_i915_extdp_get_ctx(&c);
		if (!c.active)
			break;
		struct xg_extdp_diag d;
		if (xg_i915_extdp_read_diag(&d, 1) != 0)
			break;
		if (i == 1 && d.dpcd_200[2] == 0x77u && (d.dpcd_270 & 1u) == 0u)
			gExtCrcArmRc = xg_i915_extdp_sink_crc(1, nullptr, nullptr);
		int n = snprintf(wbuf + woff, sizeof(wbuf) - (size_t)woff,
		    "watch +%dms: frm=%u dsl=%u st=%02x/%02x/%02x s5=%02x irq=%02x cfg=%02x/%02x/%02x/%02x pwr=%02x sym=%04x/%04x/%04x/%04x l30=%02x/%02x/%02x pica=%08x tcss=%08x crc=%04x/%04x/%04x/%02x t270=%02x\n",
		    kMs[i], (unsigned)d.pipe_frm, (unsigned)(d.pipe_dsl & 0xFFFFFu),
		    (unsigned)d.dpcd_200[2], (unsigned)d.dpcd_200[3], (unsigned)d.dpcd_200[4],
		    (unsigned)d.dpcd_200[5], (unsigned)d.dpcd_200[1],
		    (unsigned)d.dpcd_100[0], (unsigned)d.dpcd_100[1],
		    (unsigned)d.dpcd_100[2], (unsigned)d.dpcd_100[8],
		    (unsigned)d.dpcd_600,
		    (unsigned)((xg_u16)d.dpcd_210[0] | ((xg_u16)d.dpcd_210[1] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[2] | ((xg_u16)d.dpcd_210[3] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[4] | ((xg_u16)d.dpcd_210[5] << 8)),
		    (unsigned)((xg_u16)d.dpcd_210[6] | ((xg_u16)d.dpcd_210[7] << 8)),
		    (unsigned)d.lttpr_st[0], (unsigned)d.lttpr_st[1], (unsigned)d.lttpr_st[2],
		    (unsigned)d.pica_now, (unsigned)d.tcss_now,
		    (unsigned)(d.sink_crc_ok ? d.sink_crc[0] : 0u),
		    (unsigned)(d.sink_crc_ok ? d.sink_crc[1] : 0u),
		    (unsigned)(d.sink_crc_ok ? d.sink_crc[2] : 0u),
		    (unsigned)(d.sink_crc_ok ? d.sink_crc_misc : 0u),
		    (unsigned)d.dpcd_270);
		if (n > 0)
			woff = (woff + n < (int)sizeof(wbuf)) ? (woff + n) : ((int)sizeof(wbuf) - 1);
	}
	{
		struct xg_extdp_ctx c_end;
		xg_i915_extdp_get_ctx(&c_end);
		if (c_end.active)
			(void)xg_i915_extdp_sink_crc(0, nullptr, nullptr);
	}
	strlcpy(gExtWatchBuf, wbuf, sizeof(gExtWatchBuf));
	ext_format_status();
}

static int
xegfx_extdp_ctrl_sysctl(struct sysctl_oid *, void *, int, struct sysctl_req *req)
{
	char cmd[192] = {};
	int err = sysctl_handle_string(nullptr, cmd, sizeof(cmd), req);
	if (err || !req->newptr)
		return err;
	if (!gExtStage4Done)
		return ENXIO;

	int tc = -1, mi = -1, rev = -1, lttpr = -1, eqp = -1, ssc = 0, vb = 0;
	int clat = 0, sync = 1, bpc = 8, rate = 0, pa = 0;
	int tpo = 0, psel = 0, noenh = 0, ignmsa = 0, tu = 0, nod3 = 0;
	int noplane = 0, dboxpa = 0, wm0 = 0, planepa = 0, pipec = 0;
	bool has_rev = false, has_lttpr = false, has_eqp = false, has_ssc = false, has_vb = false;
	bool has_clat = false, has_sync = false, has_bpc = false, has_rate = false, has_pa = false;
	bool has_tpo = false, has_psel = false, has_noenh = false, has_ignmsa = false, has_tu = false, has_nod3 = false;
	bool has_noplane = false, has_dboxpa = false, has_wm0 = false, has_planepa = false, has_pipec = false;
	const char *p;
	if ((p = ext_find_kv(cmd, "port")) != nullptr)
		(void)ext_parse_uint(p, &tc);
	if ((p = ext_find_kv(cmd, "mode")) != nullptr)
		(void)ext_parse_uint(p, &mi);
	if ((p = ext_find_kv(cmd, "rev")) != nullptr) {
		has_rev = true;
		if (ext_starts(p, "auto"))
			rev = -1;
		else if (ext_parse_uint(p, &rev) == 0)
			rev = rev ? 1 : 0;
		else
			rev = -1;
	}
	if ((p = ext_find_kv(cmd, "lttpr")) != nullptr) {
		has_lttpr = true;
		if (ext_starts(p, "nt"))
			lttpr = 1;
		else if (ext_starts(p, "tp"))
			lttpr = 0;
		else if (ext_starts(p, "auto"))
			lttpr = -1;
		else if (ext_parse_uint(p, &lttpr) == 0)
			lttpr = lttpr ? 1 : 0;
		else
			lttpr = -1;
	}
	if ((p = ext_find_kv(cmd, "eqp")) != nullptr) {
		has_eqp = true;
		if (ext_starts(p, "auto"))
			eqp = -1;
		else if (ext_parse_uint(p, &eqp) == 0 && (eqp == 2 || eqp == 3 || eqp == 4))
			;
		else
			eqp = -1;
	}
	if ((p = ext_find_kv(cmd, "ssc")) != nullptr) {
		has_ssc = true;
		if (ext_parse_uint(p, &ssc) == 0)
			ssc = ssc ? 1 : 0;
		else
			ssc = 0;
	}
	if ((p = ext_find_kv(cmd, "vblank")) != nullptr) {
		has_vb = true;
		if (ext_starts(p, "va"))
			vb = 1;
		else if (ext_parse_uint(p, &vb) == 0)
			vb = vb ? 1 : 0;
		else
			vb = 0;
	}
	if ((p = ext_find_kv(cmd, "clat")) != nullptr) {
		has_clat = true;
		clat = (ext_parse_uint(p, &clat) == 0 && clat) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "sync")) != nullptr) {
		has_sync = true;
		sync = (ext_parse_uint(p, &sync) == 0 && sync == 0) ? 0 : 1;
	}
	if ((p = ext_find_kv(cmd, "bpc")) != nullptr) {
		has_bpc = true;
		bpc = (ext_parse_uint(p, &bpc) == 0 && bpc == 10) ? 10 : 8;
	}
	if ((p = ext_find_kv(cmd, "rate")) != nullptr) {
		has_rate = true;
		if (ext_parse_uint(p, &rate) == 0) {
			if (rate > 0 && rate < 10000)
				rate *= 1000;
			if (rate != 0 && rate != 162000 && rate != 270000 &&
			    rate != 540000 && rate != 810000)
				rate = 0;
		} else {
			rate = 0;
		}
	}
	if ((p = ext_find_kv(cmd, "pa")) != nullptr) {
		has_pa = true;
		pa = (ext_parse_uint(p, &pa) == 0 && pa) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "tpo")) != nullptr) {
		has_tpo = true;
		if (ext_parse_uint(p, &tpo) != 0 || tpo < 0 || tpo > 3) tpo = 0;
	}
	if ((p = ext_find_kv(cmd, "psel")) != nullptr) {
		has_psel = true;
		if (ext_parse_uint(p, &psel) != 0 || psel < 2 || psel > 7) psel = 0;
	}
	if ((p = ext_find_kv(cmd, "noenh")) != nullptr) {
		has_noenh = true;
		noenh = (ext_parse_uint(p, &noenh) == 0 && noenh) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "ignmsa")) != nullptr) {
		has_ignmsa = true;
		ignmsa = (ext_parse_uint(p, &ignmsa) == 0 && ignmsa) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "tu")) != nullptr) {
		has_tu = true;
		if (ext_parse_uint(p, &tu) != 0 || tu < 32 || tu > 64) tu = 0;
	}
	if ((p = ext_find_kv(cmd, "nod3")) != nullptr) {
		has_nod3 = true;
		nod3 = (ext_parse_uint(p, &nod3) == 0 && nod3) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "noplane")) != nullptr) {
		has_noplane = true;
		noplane = (ext_parse_uint(p, &noplane) == 0 && noplane) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "dboxpa")) != nullptr) {
		has_dboxpa = true;
		dboxpa = (ext_parse_uint(p, &dboxpa) == 0 && dboxpa) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "wm0")) != nullptr) {
		has_wm0 = true;
		if (ext_parse_uint(p, &wm0) != 0 || wm0 < 0 || wm0 > 2) wm0 = 0;
	}
	if ((p = ext_find_kv(cmd, "planepa")) != nullptr) {
		has_planepa = true;
		planepa = (ext_parse_uint(p, &planepa) == 0 && planepa) ? 1 : 0;
	}
	if ((p = ext_find_kv(cmd, "pipec")) != nullptr) {
		has_pipec = true;
		pipec = (ext_parse_uint(p, &pipec) == 0 && pipec) ? 1 : 0;
	}

	IOLockLock(gExtLock);
	if (gExtSuspended) {
		IOLockUnlock(gExtLock);
		return EBUSY;
	}
	if (ext_eq(cmd, "probe")) {
		if (gExtMode < XG_EXTDP_BOOT_PROBE) {
			IOLockUnlock(gExtLock);
			return EPERM;
		}
		int rc = ext_run_probe();
		IOLockUnlock(gExtLock);
		return rc == 0 ? 0 : EIO;
	}
	if (gExtMode < XG_EXTDP_BOOT_ARM) {
		IOLockUnlock(gExtLock);
		IOLog("XeGfxExtDP: ctrl '%s' refused (boot with xegfxextdp=arm or desktop)\n", cmd);
		return EPERM;
	}
	int rc = 0;
	if (ext_starts(cmd, "bars")) {
		gExtWatchBuf[0] = '\0';
		gExtOpts.rev_override = has_rev ? rev : -1;
		gExtOpts.lttpr_override = has_lttpr ? lttpr : -1;
		gExtOpts.eqp_override = has_eqp ? eqp : -1;
		gExtOpts.ssc_enable = has_ssc ? ssc : 0;
		gExtOpts.vblank_vactive = has_vb ? vb : 0;
		gExtOpts.ctx_lat = has_clat ? clat : 0;
		gExtOpts.msa_sync = has_sync ? sync : 1;
		gExtOpts.bpc = has_bpc ? bpc : 8;
		gExtOpts.rate_khz = has_rate ? rate : 0;
		gExtOpts.pa_parity = has_pa ? pa : 1;
		gExtOpts.tp_order = has_tpo ? tpo : 0;
		gExtOpts.port_sel_ovr = has_psel ? psel : 0;
		gExtOpts.no_enhanced = has_noenh ? noenh : 0;
		gExtOpts.ign_msa = has_ignmsa ? ignmsa : 0;
		gExtOpts.tu_size = has_tu ? tu : 0;
		gExtOpts.no_d3_teardown = has_nod3 ? nod3 : 0;
		gExtOpts.no_plane = has_noplane ? noplane : 0;
		gExtOpts.dbox_pa = has_dboxpa ? dboxpa : 0;
		gExtOpts.wm0_only = has_wm0 ? wm0 : 0;
		gExtOpts.plane_pa = has_planepa ? planepa : 0;
		gExtOpts.use_pipe_c = has_pipec ? pipec : 1;
		rc = ext_do_enable(tc, mi, true);
	} else if (ext_starts(cmd, "enable")) {
		gExtWatchBuf[0] = '\0';
		gExtOpts.rev_override = has_rev ? rev : -1;
		gExtOpts.lttpr_override = has_lttpr ? lttpr : -1;
		gExtOpts.eqp_override = has_eqp ? eqp : -1;
		gExtOpts.ssc_enable = has_ssc ? ssc : 0;
		gExtOpts.vblank_vactive = has_vb ? vb : 0;
		gExtOpts.ctx_lat = has_clat ? clat : 0;
		gExtOpts.msa_sync = has_sync ? sync : 1;
		gExtOpts.bpc = has_bpc ? bpc : 8;
		gExtOpts.rate_khz = has_rate ? rate : 0;
		gExtOpts.pa_parity = has_pa ? pa : 1;
		gExtOpts.tp_order = has_tpo ? tpo : 0;
		gExtOpts.port_sel_ovr = has_psel ? psel : 0;
		gExtOpts.no_enhanced = has_noenh ? noenh : 0;
		gExtOpts.ign_msa = has_ignmsa ? ignmsa : 0;
		gExtOpts.tu_size = has_tu ? tu : 0;
		gExtOpts.no_d3_teardown = has_nod3 ? nod3 : 0;
		gExtOpts.no_plane = has_noplane ? noplane : 0;
		gExtOpts.dbox_pa = has_dboxpa ? dboxpa : 0;
		gExtOpts.wm0_only = has_wm0 ? wm0 : 0;
		gExtOpts.plane_pa = has_planepa ? planepa : 0;
		gExtOpts.use_pipe_c = has_pipec ? pipec : 1;
		rc = ext_do_enable(tc, mi, false);
	} else if (ext_eq(cmd, "disable")) {
		gExtWatchBuf[0] = '\0';
		xg_i915_extdp_disable();
		ext_format_status();
	} else if (ext_eq(cmd, "watch")) {
		ext_watch_run();
	} else if (ext_eq(cmd, "ddcget")) {
		xg_u16 cur = 0u, maxv = 0u;
		rc = xg_i915_extdp_ddc_vcp_get(0x10u, &cur, &maxv);
		if (rc == 0)
			snprintf(gExtDdcBuf, sizeof(gExtDdcBuf), "ddc(0x10): ok cur=%u max=%u\n",
				 (unsigned)cur, (unsigned)maxv);
		else
			snprintf(gExtDdcBuf, sizeof(gExtDdcBuf), "ddc(0x10): fail rc=%d\n", rc);
		ext_format_status();
	} else if (ext_starts(cmd, "retrain")) {
		struct xg_extdp_ctx c;
		gExtWatchBuf[0] = '\0';
		if (has_rev) gExtOpts.rev_override = rev;
		if (has_lttpr) gExtOpts.lttpr_override = lttpr;
		if (has_eqp) gExtOpts.eqp_override = eqp;
		if (has_ssc) gExtOpts.ssc_enable = ssc;
		if (has_vb) gExtOpts.vblank_vactive = vb;
		if (has_clat) gExtOpts.ctx_lat = clat;
		if (has_sync) gExtOpts.msa_sync = sync;
		if (has_bpc) gExtOpts.bpc = bpc;
		if (has_rate) gExtOpts.rate_khz = rate;
		if (has_pa) gExtOpts.pa_parity = pa;
		if (has_tpo) gExtOpts.tp_order = tpo;
		if (has_psel) gExtOpts.port_sel_ovr = psel;
		if (has_noenh) gExtOpts.no_enhanced = noenh;
		if (has_ignmsa) gExtOpts.ign_msa = ignmsa;
		if (has_tu) gExtOpts.tu_size = tu;
		if (has_nod3) gExtOpts.no_d3_teardown = nod3;
		if (has_noplane) gExtOpts.no_plane = noplane;
		if (has_dboxpa) gExtOpts.dbox_pa = dboxpa;
		if (has_wm0) gExtOpts.wm0_only = wm0;
		if (has_planepa) gExtOpts.plane_pa = planepa;
		if (has_pipec) gExtOpts.use_pipe_c = pipec;
		xg_i915_extdp_get_ctx(&c);
		xg_i915_extdp_disable();
		rc = ext_do_enable(tc >= 0 ? tc : (int)c.tc, mi >= 0 ? mi : (int)c.mode_idx, false);
	} else {
		IOLockUnlock(gExtLock);
		return EINVAL;
	}
	IOLockUnlock(gExtLock);
	return rc == 0 ? 0 : EIO;
}

SYSCTL_INT(_debug, OID_AUTO, xegfx_extdp_mode, CTLFLAG_RD | CTLFLAG_LOCKED, &gExtMode, 0,
    "XeGfx external DP boot-arg mode: 0=off, 1=probe, 2=arm, 3=desktop");
SYSCTL_PROC(_debug, OID_AUTO, xegfx_extdp_status, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED, nullptr, 0,
    xegfx_extdp_status_sysctl, "A", "Display 14 external DP read-only probe and Pipe B status");
SYSCTL_PROC(_debug, OID_AUTO, xegfx_extdp_ctrl, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, nullptr, 0,
    xegfx_extdp_ctrl_sysctl, "A", "commands: probe | bars [port=N] [mode=M|16] [rev=0|1|auto] [lttpr=nt|tp|auto] [eqp=2|3|4|auto] [ssc=0|1] [vblank=0|va] [clat=0|1] [sync=0|1] [bpc=8|10] [rate=0|162|270|540|810] [pa=0|1] | enable ... | watch | disable | retrain");

static struct sysctl_oid *const gExtOids[] = {
	&sysctl__debug_xegfx_extdp_mode,
	&sysctl__debug_xegfx_extdp_status,
	&sysctl__debug_xegfx_extdp_ctrl,
};

static void
ext_resume_worker(thread_call_param_t, thread_call_param_t)
{
	for (int attempt = 0; attempt < 12; attempt++) {
		IOLockLock(gExtLock);
		if (gExtSuspended || !gExtResumePending) {
			IOLockUnlock(gExtLock);
			return;
		}
		int hpd = xg_i915_extdp_poll_hpd();
		if (hpd != 0) {
			int tc = (gExtSavedTc >= 0 && (hpd & (1 << gExtSavedTc))) ? gExtSavedTc : -1;
			int mi = (tc == gExtSavedTc && gExtSavedTc >= 0) ? gExtSavedModeIdx : -1;
			int rc = ext_do_enable(tc, mi, false);
			IOLog("XeGfxExtDP: S3 resume enable(tc=%d mode=%d hpd=0x%x attempt=%d) -> %d\n",
			    tc, mi, hpd, attempt + 1, rc);
			if (rc == 0) {
				gExtResumePending = false;
				gExtWasActiveBeforeSuspend = false;
				IOLockUnlock(gExtLock);
				return;
			}
			IOLockUnlock(gExtLock);
			IOSleep(350);
			continue;
		}
		IOLockUnlock(gExtLock);
		IOSleep(300);
	}
	IOLockLock(gExtLock);
	gExtResumePending = false;
	gExtWasActiveBeforeSuspend = false;
	if (!gExtSuspended)
		ext_format_status();
	IOLockUnlock(gExtLock);
	IOLog("XeGfxExtDP: S3 resume finished without active link (unplugged or no HPD)\n");
}

extern "C" void
xg_extdp_init(void)
{
	char val[32] = {};
	gExtLock = IOLockAlloc();
	gExtResumeCall = thread_call_allocate(ext_resume_worker, nullptr);
	if (PE_parse_boot_argn("xegfxextdp", val, sizeof(val))) {
		if (ext_eq(val, "probe")) gExtMode = XG_EXTDP_BOOT_PROBE;
		else if (ext_eq(val, "arm")) gExtMode = XG_EXTDP_BOOT_ARM;
		else if (ext_eq(val, "desktop")) gExtMode = XG_EXTDP_BOOT_DESKTOP;
	}
	int p = -1;
	if (PE_parse_boot_argn("xegfxextport", &p, sizeof(p)) && p >= 0 && p < 4)
		gExtPortOverride = p;
	int m = -1;
	if (PE_parse_boot_argn("xegfxextmode", &m, sizeof(m)) && m >= 0 && m < XGD_MAX_MODES)
		gExtModeIdxOverride = m;
	for (auto *o : gExtOids)
		sysctl_register_oid(o);
	if (gExtMode != XG_EXTDP_BOOT_OFF)
		IOLog("XeGfxExtDP: initialized mode=%s(%d) port_override=%d\n", val, gExtMode, gExtPortOverride);
}

static void
ext_reserve_xeflip_slots(void)
{
	xg_u32 bases[XG_XEFLIP_SLOT_COUNT] = {};
	int rc = xg_i915_xeflip_reserve_ggtt(XG_XEFLIP_SLOT_BYTES, XG_XEFLIP_SLOT_COUNT, bases);
	if (rc == 0) {
		if (IOPCIDevice *gpu = ext_find_igpu()) {
			if (OSData *d = OSData::withBytes(bases, sizeof(bases))) {
				gpu->setProperty("xegfx-xeflip-ggtt-slots", d);
				d->release();
			}
			gpu->release();
		}
		IOLog("XeGfx: published %u xeflip GGTT slots on IGPU\n", (unsigned)XG_XEFLIP_SLOT_COUNT);
	} else {
		IOLog("XeGfx: xeflip GGTT slot reservation failed rc=%d\n", rc);
	}
}

extern "C" void
xg_extdp_fini(void)
{
	for (auto *o : gExtOids)
		sysctl_unregister_oid(o);
	gExtResumePending = false;
	if (gExtResumeCall) {
		thread_call_cancel(gExtResumeCall);
		while (!thread_call_free(gExtResumeCall)) {
			thread_call_cancel(gExtResumeCall);
			IOSleep(5);
		}
		gExtResumeCall = nullptr;
	}
	if (gExtLock) {
		IOLockLock(gExtLock);
		xg_i915_extdp_disable();
		xg_i915_xeflip_free_ggtt();
		if (IOPCIDevice *gpu = ext_find_igpu()) {
			gpu->removeProperty("xegfx-xeflip-ggtt-slots");
			gpu->release();
		}
		ext_free_scanout_buf();
		if (gExtVbt) {
			IOFree(gExtVbt, gExtVbtLen);
			gExtVbt = nullptr;
			gExtVbtLen = 0;
		}
		IOLockUnlock(gExtLock);
		IOLockFree(gExtLock);
		gExtLock = nullptr;
	}
}

extern "C" void
xg_extdp_on_stage4(void)
{
	gExtStage4Done = true;
	if (gExtLock) {
		IOLockLock(gExtLock);
		ext_reserve_xeflip_slots();
		IOLockUnlock(gExtLock);
	}
	if (gExtMode == XG_EXTDP_BOOT_OFF)
		return;
	IOLockLock(gExtLock);
	(void)ext_run_probe();
	if (gExtMode >= XG_EXTDP_BOOT_ARM) {
		(void)ext_ensure_scanout_buf();
		(void)xg_i915_extdp_audio_wake(1);
		if (IOPCIDevice *gpu = ext_find_igpu()) {
			gpu->setProperty("xegfx-audio-ready", kOSBooleanTrue);
			gpu->release();
		}
		ext_format_status();
	}
	IOLockUnlock(gExtLock);
	if (gExtMode == XG_EXTDP_BOOT_DESKTOP) {
		ext_publish_nub();
		if (!gExtNubPublished) {
			if (IOPCIDevice *gpu = ext_find_igpu()) {
				gpu->setProperty("xegfx-extdp-done", kOSBooleanTrue);
				gpu->release();
			}
		}
	}
}

extern "C" void
xg_extdp_on_suspend(void)
{
	if (gExtMode < XG_EXTDP_BOOT_ARM || !gExtLock)
		return;
	gExtResumePending = false;
	if (gExtResumeCall)
		thread_call_cancel(gExtResumeCall);
	IOLockLock(gExtLock);
	gExtSuspended = true;
	struct xg_extdp_ctx c;
	xg_i915_extdp_get_ctx(&c);
	if (c.active) {
		gExtWasActiveBeforeSuspend = true;
		gExtSavedTc = (int)c.tc;
		gExtSavedModeIdx = (int)c.mode_idx;
		IOLog("XeGfxExtDP: S3 suspend saving TC%u mode=%d and tearing down Pipe %c\n",
		    (unsigned)(c.tc + 1u), (int)c.mode_idx, (c.pipe_idx == 2u) ? 'C' : 'B');
	} else {
		gExtWasActiveBeforeSuspend = false;
		gExtSavedTc = -1;
		gExtSavedModeIdx = -1;
	}
	xg_i915_extdp_suspend();
	ext_format_status();
	IOLockUnlock(gExtLock);
}

extern "C" void
xg_extdp_on_resume(void)
{
	if (!gExtLock)
		return;
	IOLockLock(gExtLock);
	xg_i915_xeflip_restore_ggtt();
	if (gExtMode < XG_EXTDP_BOOT_ARM) {
		IOLockUnlock(gExtLock);
		return;
	}
	if (gExtBuf && gExtGgtt) {
		int grc = xg_i915_extdp_restore_ggtt(gExtPhysPages, XG_EXTDP_SCANOUT_BYTES / 4096u);
		if (grc != 0)
			IOLog("XeGfxExtDP: S3 resume GGTT restore failed rc=%d\n", grc);
	}
	(void)xg_i915_extdp_audio_wake(1);
	gExtSuspended = false;
	bool needRestore = gExtWasActiveBeforeSuspend;
	if (needRestore && gExtResumeCall) {
		gExtResumePending = true;
		uint64_t dl = 0;
		clock_interval_to_deadline(200, kMillisecondScale, &dl);
		thread_call_enter_delayed(gExtResumeCall, dl);
		IOLog("XeGfxExtDP: S3 resume scheduled restore for TC%d mode=%d (ggtt=0x%08x)\n",
		    gExtSavedTc + 1, gExtSavedModeIdx, (unsigned)gExtGgtt);
	}
	IOLockUnlock(gExtLock);
}
