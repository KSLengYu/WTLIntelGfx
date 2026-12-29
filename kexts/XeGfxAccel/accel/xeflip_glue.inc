// <xeflip> Zero-copy scan-out on the Intel panel: a local addition to WTLIntelGfx v0.0.47-v0.0.48 (ThinkBook 14+ 155H, 7D55).
// Included by nvrm-accel.cpp inside its NMX_XEGFX block, after nvXeWaitVblank. The hardware half (plane checks, GGTT
// slots, PLANE_SURF and its latch) is xeflip_core.h, tested on the host by work/xeflip/test_xeflip.py.
//
// performTransaction tries nvXeFlip first for head 4 (the Intel panel). It answers true when the frame is on the panel
// (or kept back, as the copy path keeps frames whose pixels are not in memory yet) and false when the frame should be
// copied as before; the reason is in debug.nvaccel_xeflip_last_why. After a copied frame nvXeFlipHome shows the boot
// framebuffer again. When no frame came for nvaccel_xeflip_idle_ms the idle call copies the frame on screen into the
// boot framebuffer and shows that, so a WindowServer that stops (or exits) leaves its last picture, not a frozen slot.
// Off by default:  sudo sysctl -w debug.nvaccel_xeflip=1  (0 goes back to copying from the next frame).
#define XF_PAUSE(n) IOSleep(1)
#include "xeflip_core.h"

static const int kXfScaleBufs = 3;
static int gXeFlip = 0, gXeFlipScaler = 0, gXeFlipScaleFlush = 0, gXeFlipThreads = 16, gXeFlipGpuScale = 1, gXeFlipGpuClflush = 0, gXeFlipAsyncFlip = 1, gXeFlipAsyncWorker = 1, gXeFlipPipeline = 1, gXeFlipIdleMs = 1000, gXfLastWhy = 0, gXfMapUs = 0, gXfFlipUs = 0, gXfScaleUs = 0, gXfLogs = 0;
static volatile int gXeFlipPanelPark = 0;
static volatile int gXfShuttingDown = 0;
static int gXfShutdownCount = 0;
static volatile int gXfRestoreOnWake = 0;
static struct thread_call *gXfWakeCall = nullptr;
struct NVXeFlipAsync {
    bool started;
    bool active;
    NVAccel *a;
    IOService *fb;
    unsigned head;
    NVDisplayPipe *pipe;
    NVDisplayPipe *waitPipe;
    IOSurface *pending;
    const void *volatile busyPipe;
    volatile SInt32 busy;
};
static NVXeFlipAsync gXfAs = {};
static IOLock *gXfAsLock = nullptr;
static IOBufferMemoryDescriptor *gXfScaleBuf[kXfScaleBufs];
static IOMemoryMap *gXfScaleMap[kXfScaleBufs];
static unsigned int *gXfScaleKva[kXfScaleBufs];
static unsigned gXfScaleW, gXfScaleH, gXfScalePitch;
static int gXfScaleIdx;
static struct xf gXf;
static xf_u64 gXfPte[XF_SLOTS][XF_SLOT_PAGES];
static xf_u64 gXfPhys[XF_SLOT_PAGES];
static IOMemoryDescriptor *gXfMd[XF_SLOTS];         // retained and prepared while its slot maps it
static unsigned long long gXfGeo[XF_SLOTS][3];      // width, height, row pitch of the surface in each slot
static int gXfIs10[XF_SLOTS];                       // 1 = 10-bit 'l10r' pixel data in slot
static IOLock *gXfLock;
static struct thread_call *gXfIdleCall;
static IOService *gXfFb;                            // framebuffer of the last flip (held by the accelerator)
static uint64_t gXfLastFlip;
static SInt64 gCntXfFlips, gCntXfGpuFlips, gCntXfMaps, gCntXfHomes, gCntXfIdleHomes, gCntXfKept, gCntXfCopied, gCntXfAsync, gCntXfAsyncDrop;
static char gXfGgtt[192] = "not placed yet (written when debug.nvaccel_xeflip goes to 1)";
static struct xf gXfExt;
static xf_u64 gXfExtPte[XF_SLOTS][XF_SLOT_PAGES];
static xf_u64 gXfExtPhys[XF_SLOT_PAGES];
static IOMemoryDescriptor *gXfExtMd[XF_SLOTS];
static unsigned long long gXfExtGeo[XF_SLOTS][3];
static int gXfExtIs10[XF_SLOTS];
static IOLock *gXfExtLock;
static IOService *gXfExtFb;
static int gXfExtPipe = 2;
static SInt64 gCntXfExtFlips;
static char gXfExtGgtt[192] = "not placed yet (Pipe C external DP)";
static bool xfHomeWithCopy(NVAccel *a);
static void xfRelease(int i);
static IOLock *xfLock(void);
static IOLock *xfExtLock(void)
{
    if (!gXfExtLock) { IOLock *l = IOLockAlloc(); if (l && !OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&gXfExtLock)) IOLockFree(l); }
    return gXfExtLock;
}
static void xfExtRelease(int i)
{
    if (gXfExtMd[i]) { gXfExtMd[i]->complete(); gXfExtMd[i]->release(); gXfExtMd[i] = nullptr; }
    gXfExt.s[i].key = 0;
    gXfExtIs10[i] = 0;
}
static bool nvXeFlipAsyncBusy(const void *pipe)
{
    return gXfAs.busyPipe == pipe && __atomic_load_n(&gXfAs.busy, __ATOMIC_ACQUIRE) != 0;
}
static void nvXeFlipAsyncDrain(void)
{
    IOLock *l = gXfAsLock;
    if (!l) return;
    IOLockLock(l);
    IOSurface *dropS = gXfAs.pending; gXfAs.pending = nullptr;
    NVDisplayPipe *dropP = gXfAs.pipe; gXfAs.pipe = nullptr;
    NVDisplayPipe *dropW = gXfAs.waitPipe; gXfAs.waitPipe = nullptr;
    if (__atomic_exchange_n(&gXfAs.busy, 0, __ATOMIC_ACQ_REL))
        IOLockWakeup(l, (event_t)&gXfAs.busy, false);
    IOLockUnlock(l);
    if (dropS) ((OSObject *)dropS)->release();
    if (dropP) ((OSObject *)dropP)->release();
    if (dropW) {
        _ZN18IOAccelDisplayPipe26signalTransactionInterruptEPv(dropW, nullptr);
        ((OSObject *)dropW)->release();
    }

    IOLockLock(l);
    uint64_t dl = 0; clock_interval_to_deadline(300, kMillisecondScale, &dl);
    while ((gXfAs.active || gXfAs.pending != nullptr || __atomic_load_n(&gXfAs.busy, __ATOMIC_ACQUIRE)) &&
           mach_absolute_time() < dl) {
        uint64_t next = 0; clock_interval_to_deadline(1, kMillisecondScale, &next);
        if (next > dl) next = dl;
        if (gXfAs.active || gXfAs.pending != nullptr || __atomic_load_n(&gXfAs.busy, __ATOMIC_ACQUIRE))
            IOLockSleepDeadline(l, (event_t)&gXfAs.active, next, THREAD_UNINT);
    }
    IOLockUnlock(l);
}
// switching on (0 -> 1) places the slots again: scan the GGTT for ranges that hold only scratch (xf_place). Here, in
// the sysctl's thread, not in WindowServer's frame path: the scan reads about 700,000 entries once.
static void xfPlaceNow(void)
{
    NVAccel *a = NVAccel::gAccel;
    if (!gXeMmio && a && a->fPCI) gXeMmio = a->fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (!gXeMmio || gXeMmio->getLength() < 0x1000000) { snprintf(gXfGgtt, sizeof gXfGgtt, "no BAR0 mapping: not placed"); return; }
    IOLock *l = xfLock(); if (!l) return;
    IOLockLock(l);
    if (gXf.boot && gXf.front != gXf.boot && !xfHomeWithCopy(a)) {
        IOLockUnlock(l); snprintf(gXfGgtt, sizeof gXfGgtt, "a slot is on screen and the boot framebuffer did not come back: not placed"); return;
    }
    for (int i = 0; i < XF_SLOTS; i++) xfRelease(i);
    gXf.bar = (volatile xf_u8 *)gXeMmio->getVirtualAddress(); gXf.pte = gXfPte;
    if (a && a->fPCI) {
        OSObject *prop = a->fPCI->copyProperty("xegfx-xeflip-ggtt-slots");
        OSData *data = OSDynamicCast(OSData, prop);
        if (data && data->getLength() >= (unsigned)(2 * XF_SLOTS * sizeof(xf_u32))) {
            const xf_u32 *resSlots = (const xf_u32 *)data->getBytesNoCopy();
            bool valid = true;
            for (int i = 0; i < 2 * XF_SLOTS; i++) {
                if (!resSlots[i] || (resSlots[i] & 0xfffu)) { valid = false; break; }
            }
            if (valid) {
                gXf.scratch = 0; gXf.scratch_known = 0; gXf.placed = 1;
                for (int i = 0; i < XF_SLOTS; i++) {
                    gXf.base[i] = resSlots[i];
                    gXf.s[i].key = 0; gXf.s[i].lru = 0; gXf.s[i].pages = 0; gXf.s[i].state = 0; gXf.s[i].clear = 0;
                }
                snprintf(gXfGgtt, sizeof gXfGgtt, "4 slot(s) %08x %08x %08x %08x; scratch 0; i915-reserved",
                         gXf.base[0], gXf.base[1], gXf.base[2], gXf.base[3]);
                IOLockUnlock(l);
                if (IOLock *el = xfExtLock()) {
                    IOLockLock(el);
                    for (int i = 0; i < XF_SLOTS; i++) xfExtRelease(i);
                    gXfExt.bar = (volatile xf_u8 *)gXeMmio->getVirtualAddress();
                    gXfExt.pte = gXfExtPte;
                    gXfExt.pipe = gXfExtPipe;
                    gXfExt.scratch = 0; gXfExt.scratch_known = 0; gXfExt.placed = 1;
                    for (int i = 0; i < XF_SLOTS; i++) {
                        gXfExt.base[i] = resSlots[XF_SLOTS + i];
                        gXfExt.s[i].key = 0; gXfExt.s[i].lru = 0; gXfExt.s[i].pages = 0; gXfExt.s[i].state = 0; gXfExt.s[i].clear = 0;
                    }
                    snprintf(gXfExtGgtt, sizeof gXfExtGgtt, "4 slot(s) %08x %08x %08x %08x; i915-reserved",
                             gXfExt.base[0], gXfExt.base[1], gXfExt.base[2], gXfExt.base[3]);
                    IOLockUnlock(el);
                }
                if (prop) prop->release();
                ALOG("xeflip: GGTT reserved: %s | ext: %s", gXfGgtt, gXfExtGgtt);
                gXfLogs = 0;
                return;
            }
        }
        if (prop) prop->release();
    }
    char map[XF_MAP_CHUNKS + 1]; int cand = 0, uni = 0;
    const uint64_t t0 = mach_absolute_time();
    const int n = xf_place(&gXf, map, &cand, &uni);
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
    snprintf(gXfGgtt, sizeof gXfGgtt, "%d slot(s) %08x %08x %08x %08x; scratch %llx; %d/%d ranges free; %llu ms; map %s",
             n, gXf.base[0], gXf.base[1], gXf.base[2], gXf.base[3], gXf.scratch, uni, cand, ns / 1000000ull, map);
    IOLockUnlock(l);
    if (IOLock *el = xfExtLock()) {
        IOLockLock(el);
        for (int i = 0; i < XF_SLOTS; i++) xfExtRelease(i);
        gXfExt.bar = (volatile xf_u8 *)gXeMmio->getVirtualAddress();
        gXfExt.pte = gXfExtPte;
        gXfExt.pipe = gXfExtPipe;
        char emap[XF_MAP_CHUNKS + 1]; int ecand = 0, euni = 0;
        int en = xf_place_avoid(&gXfExt, gXf.base, XF_SLOTS, emap, &ecand, &euni);
        if (en < 2 && n >= 4) {
            IOLockLock(l);
            int donateIdx = XF_SLOTS - 1;
            while (en < 2 && donateIdx >= 2) {
                const xf_u32 donated = gXf.base[donateIdx];
                if (donated) {
                    gXf.base[donateIdx] = 0;
                    gXf.s[donateIdx].state = 2;
                    gXfExt.base[en] = donated;
                    gXfExt.s[en].state = 0;
                    en++;
                }
                donateIdx--;
            }
            snprintf(gXfGgtt, sizeof gXfGgtt, "%d slot(s) %08x %08x %08x %08x; scratch %llx; %d/%d ranges free; %llu ms; map %s",
                     donateIdx + 1, gXf.base[0], gXf.base[1], gXf.base[2], gXf.base[3], gXf.scratch, uni, cand, ns / 1000000ull, map);
            IOLockUnlock(l);
        }
        snprintf(gXfExtGgtt, sizeof gXfExtGgtt, "%d slot(s) %08x %08x %08x %08x; %d/%d free",
                 en, gXfExt.base[0], gXfExt.base[1], gXfExt.base[2], gXfExt.base[3], euni, ecand);
        IOLockUnlock(el);
    }
    ALOG("xeflip: GGTT scan: %s | ext: %s", gXfGgtt, gXfExtGgtt);
    gXfLogs = 0;
}
static bool xfHasUsableSlots(void)
{
    IOLock *l = gXfLock;
    if (!l) return false;
    IOLockLock(l);
    int ok = 0;
    if (gXf.placed) {
        for (int i = 0; i < XF_SLOTS; i++)
            if (gXf.base[i] && gXf.s[i].state != 2) ok++;
    }
    IOLockUnlock(l);
    return ok >= 2;
}
static int nvxeflip_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gXeFlip;
    int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || req->newptr == 0) return err;
    if (!v && gXeFlip) {
        gXeFlip = 0;
        nvXeFlipAsyncDrain();
        nvSurfClearAllScaledCompanions();
        if (gXfIdleCall) thread_call_cancel(gXfIdleCall);
        if (IOLock *l = gXfLock) {
            IOLockLock(l);
            const bool wasSlotted = (gXf.boot && gXf.front != gXf.boot);
            if (xfHomeWithCopy(NVAccel::gAccel)) {
                if (wasSlotted) OSAddAtomic64(1, &gCntXfHomes);
                for (int i = 0; i < XF_SLOTS; i++) xfRelease(i);
            }
            IOLockUnlock(l);
        }
        if (IOLock *el = gXfExtLock) {
            IOLockLock(el);
            if (gXfExt.bar && gXfExt.boot && gXfExt.front != gXfExt.boot)
                (void)xf_home(&gXfExt);
            for (int i = 0; i < XF_SLOTS; i++) xfExtRelease(i);
            IOLockUnlock(el);
        }
        return 0;
    }
    if (v && __atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE)) return EBUSY;
    if (v && !gXeFlip) { gXeFlip = 0; nvXeFlipAsyncDrain(); if (!xfHasUsableSlots()) xfPlaceNow(); }
    gXeFlip = v ? 1 : 0;
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, nvaccel_xeflip, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
            nvxeflip_sysctl, "I", "1 = the Intel panel scans WindowServer's composited surface directly (no copy; "
            "places the slots first); 0 = copy every frame (default)");
static int nvxeflip_panel_park_sysctl SYSCTL_HANDLER_ARGS
{
    int v = __atomic_load_n(&gXeFlipPanelPark, __ATOMIC_ACQUIRE);
    int err = sysctl_handle_int(oidp, &v, 0, req);
    if (err || req->newptr == 0) return err;
    if (v) {
        __atomic_store_n(&gXeFlipPanelPark, 1, __ATOMIC_RELEASE);
        nvXeFlipAsyncDrain();
        nvSurfClearAllScaledCompanions();
        if (gXfIdleCall) thread_call_cancel(gXfIdleCall);
        if (IOLock *l = gXfLock) {
            IOLockLock(l);
            if (gXf.bar && gXf.boot && gXf.front != gXf.boot) {
                if (xfHomeWithCopy(NVAccel::gAccel))
                    OSAddAtomic64(1, &gCntXfHomes);
            }
            for (int i = 0; i < XF_SLOTS; i++) xfRelease(i);
            gXf.boot = 0;
            gXf.front = 0;
            gXf.wm_saved = 0;
            gXf.scaler_on = 0;
            IOLockUnlock(l);
        }
    } else {
        if (IOLock *l = gXfLock) {
            IOLockLock(l);
            gXf.boot = 0;
            gXf.front = 0;
            gXf.wm_saved = 0;
            gXf.scaler_on = 0;
            IOLockUnlock(l);
        }
        __atomic_store_n(&gXeFlipPanelPark, 0, __ATOMIC_RELEASE);
    }
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, nvaccel_xeflip_panel_park, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, NULL, 0,
            nvxeflip_panel_park_sysctl, "I", "1 = park/home internal Pipe A xeflip only while keeping external Pipe C zero-copy active; 0 = active");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_scaler, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipScaler, 0,
           "1 = enable Display 14 hardware plane scaler for non-native HiDPI surfaces; 0 = CPU scaled copy fallback");
SYSCTL_STRING(_debug, OID_AUTO, nvaccel_xeflip_ggtt, CTLFLAG_RD | CTLFLAG_LOCKED, gXfGgtt, sizeof gXfGgtt,
              "the last slot placement: slots, scratch entry, uniform ranges, a map of the GGTT in 64 MiB ('.' scratch, "
              "'~' stale data, no real entry; '#' real entries; 's' slot)");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_idle_ms, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipIdleMs, 0,
           "no frame for this long: copy the frame on screen into the boot framebuffer and show that (min 100)");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_last_why, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXfLastWhy, 0,
           "why the last frame was copied: -1 no pipe, -2 plane format, -3 pitch, -4 no slot, -5 slot range in use, -6 too big, "
           "-7 no latch, -8 no BAR0, -9 pixel format, -10 geometry, -11 surface memory");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_map_us, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXfMapUs, 0, "last surface mapped into a slot, us");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_flip_us, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXfFlipUs, 0, "last flip until the panel took it, us");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_scale_us, CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXfScaleUs, 0, "last anti-aliased SWAR downscale duration, us");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_scale_flush, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipScaleFlush, 0, "0 = movntiq+sfence (default, zero-RFO NT stores); 1 = WB+clflushopt+sfence; 2 = WB+clflush+mfence");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_threads, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipThreads, 0, "parallel kernel threads for AA downscaling (1..16, default 16)");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_gpu_scale, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipGpuScale, 0, "1 = flip GPU-downscaled companion IOSurface (0 CPU, default 1); 0 = kernel CPU SWAR scale");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_gpu_clflush, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipGpuClflush, 0, "1 = clflushopt GPU companion IOSurface before flip");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_gpu_flips, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfGpuFlips, "frames flipped directly from GPU-downscaled companion IOSurface");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_async_flip, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipAsyncFlip, 0, "1 = non-blocking PLANE_SURF write on steady-mode flips (default); 0 = wait SURFLIVE");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_async_worker, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipAsyncWorker, 0, "1 = run xeflip wait+scale+flip on async kernel worker; 0 = synchronous on WindowServer thread");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_pipeline, CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_KERN, &gXeFlipPipeline, 0, "1 = allow 1 xeflip frame in flight ahead of WindowServer completion (default); 0 = wait each frame before signaling");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_async_flips, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfAsync, "xeflip frames completed on async kernel worker");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_async_drop, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfAsyncDrop, "xeflip frames replaced in async queue before scaling");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_flips, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfFlips, "frames shown straight from the surface (zero copy)");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_ext_flips, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfExtFlips, "Pipe C external DP frames shown zero-copy");
SYSCTL_STRING(_debug, OID_AUTO, nvaccel_xeflip_ext_ggtt, CTLFLAG_RD | CTLFLAG_LOCKED, gXfExtGgtt, sizeof gXfExtGgtt, "Pipe C external DP GGTT slots");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_maps, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfMaps, "surfaces mapped into a GGTT slot");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_homes, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfHomes, "boot framebuffer shown again after a copied frame");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_idle_homes, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfIdleHomes, "boot framebuffer shown again after an idle panel (frame copied first)");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_kept, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfKept, "frames kept back: the surface's newest pixels were not in memory yet");
SYSCTL_QUAD(_debug, OID_AUTO, nvaccel_xeflip_copied, CTLFLAG_RD | CTLFLAG_LOCKED, &gCntXfCopied, "frames handed to the copy path (see last_why)");
SYSCTL_INT(_debug, OID_AUTO, nvaccel_xeflip_shutdowns, CTLFLAG_RD | CTLFLAG_LOCKED, &gXfShutdownCount, 0, "count of xeflip disarms via shutdown/sleep notifier");

static void nvXeFlipSysctls(void)
{
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip);          sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_panel_park); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_scaler);   sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_idle_ms);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_last_why); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_map_us);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_flip_us);  sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_scale_us); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_scale_flush); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_threads); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_async_flip); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_flips);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_gpu_scale); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_gpu_clflush); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_gpu_flips);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_maps);     sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_homes);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_idle_homes); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_kept);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_copied);   sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_ggtt);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_async_worker); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_pipeline); sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_async_flips);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_async_drop);   sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_shutdowns);
    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_ext_flips);    sysctl_register_oid(&sysctl__debug_nvaccel_xeflip_ext_ggtt);
}

static bool xfNo(int why)
{
    gXfLastWhy = why; OSAddAtomic64(1, &gCntXfCopied);
    if (gXfLogs < 16) { gXfLogs++; ALOG("xeflip: frame copied instead (reason %d, see debug.nvaccel_xeflip_last_why)", why); }
    return false;
}
static IOLock *xfLock(void)
{
    if (!gXfLock) { IOLock *l = IOLockAlloc(); if (l && !OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&gXfLock)) IOLockFree(l); }
    return gXfLock;
}
// lock held: the slot's surface is let go (its range keeps our entries until the slot is mapped again)
static void xfRelease(int i)
{
    if (gXfMd[i]) { gXfMd[i]->complete(); gXfMd[i]->release(); gXfMd[i] = nullptr; }
    gXf.s[i].key = 0;
    gXfIs10[i] = 0;
}
static int xfScaleBufIdxForMd(IOMemoryDescriptor *md)
{
    if (!md) return -1;
    for (int b = 0; b < kXfScaleBufs; b++) if (md == gXfScaleBuf[b]) return b;
    return -1;
}
// lock held: copy the frame on screen into the boot framebuffer, then show the boot framebuffer
static bool xfHomeWithCopy(NVAccel *a)
{
    if (!gXf.bar || !gXf.boot || gXf.front == gXf.boot) return true;
    const int i = xf_slot_of(&gXf, gXf.front);
    if (a && gXfFb && i >= 0 && i < XF_SLOTS && gXfMd[i]) {
        struct NVRMVramRequest q; bzero(&q, sizeof q); q.version = NVRM_VRAM_ABI_VERSION;
        if (a->askFramebufferForScanout(&q, gXfFb) == kIOReturnSuccess && q.kva && q.pitch) {
            const int sb = xfScaleBufIdxForMd(gXfMd[i]);
            IOMemoryMap *m = (sb >= 0 && gXfScaleKva[sb]) ? nullptr : gXfMd[i]->map(kIOMapReadOnly);
            const unsigned char *src = (sb >= 0 && gXfScaleKva[sb]) ? (const unsigned char *)gXfScaleKva[sb] : (m ? (const unsigned char *)m->getVirtualAddress() : nullptr);
            const unsigned long long srcLen = (sb >= 0 && gXfScaleKva[sb]) ? (unsigned long long)gXfScaleH * gXfScalePitch : (m ? m->getLength() : 0ULL);
            if (src) {
                const unsigned long long w = gXfGeo[i][0], h = gXfGeo[i][1], p = gXfGeo[i][2];
                const bool slot10 = (gXfIs10[i] != 0);
                const unsigned long long rows = h < q.height ? h : q.height;
                const unsigned long long words = (4 * w < q.pitch ? 4 * w : q.pitch) / 4;
                unsigned char *dst = (unsigned char *)q.kva;
                if (w == q.width && h == q.height && srcLen >= rows * p) {
                    if (slot10) {
                        const unsigned int *s32 = (const unsigned int *)src;
                        unsigned int *d32 = (unsigned int *)dst;
                        const unsigned long spr32 = (unsigned long)(p / 4), dpr32 = (unsigned long)(q.pitch / 4);
                        for (unsigned long long y = 0; y < rows; y++) {
                            const unsigned int *sp = s32 + (unsigned long)y * spr32;
                            unsigned int *dp = d32 + (unsigned long)y * dpr32;
                            for (unsigned long long x = 0; x < words; x++) dp[x] = nvXeL10rToBgra(sp[x]);
                        }
                    } else {
                        const unsigned long long row = words * 4;
                        for (unsigned long long y = 0; y < rows; y++) memcpy(dst + y * q.pitch, src + y * p, (size_t)row);
                    }
                } else if (w && h && q.width && q.height && srcLen >= h * p && q.pitch >= 4u * q.width) {
                    const unsigned int *s32 = (const unsigned int *)src;
                    unsigned int *d32 = (unsigned int *)dst;
                    const unsigned long spr32 = (unsigned long)(p / 4), dpr32 = (unsigned long)(q.pitch / 4);
                    for (unsigned y = 0; y < q.height; y++) {
                        unsigned sy = (unsigned)(((unsigned long long)y * h) / q.height);
                        if (sy >= h) sy = (unsigned)h - 1;
                        const unsigned int *sp = s32 + (unsigned long)sy * spr32;
                        unsigned int *dp = d32 + (unsigned long)y * dpr32;
                        unsigned long long xacc = 0, xstep = ((unsigned long long)w << 32) / q.width;
                        for (unsigned x = 0; x < q.width; x++) {
                            unsigned sx = (unsigned)(xacc >> 32);
                            if (sx >= w) sx = (unsigned)w - 1;
                            dp[x] = slot10 ? nvXeL10rToBgra(sp[sx]) : sp[sx];
                            xacc += xstep;
                        }
                    }
                }
                if (m) m->release();
                if (sb >= 0 && gXfScaleKva[sb] && gXfScaleH && gXfScalePitch)
                    nvXeIopClflushOpt(gXfScaleKva[sb], (size_t)gXfScaleH * gXfScalePitch);
            }
        }
    }
    return xf_home(&gXf) != 0;
}
static void xfIdle(void *, void *)
{
    IOLock *l = gXfLock;
    if (!l) return;
    IOLockLock(l);
    uint64_t ns = 0; absolutetime_to_nanoseconds(mach_absolute_time() - gXfLastFlip, &ns);
    const uint64_t idle = (uint64_t)(gXeFlipIdleMs < 100 ? 100 : gXeFlipIdleMs) * 1000000ull;
    const int curSlot = xf_slot_of(&gXf, gXf.front);
    if (curSlot >= 0 && (xfScaleBufIdxForMd(gXfMd[curSlot]) >= 0 || (gXeFlipGpuScale && nvSurfIsScaledCompanionMd(gXfMd[curSlot])))) { IOLockUnlock(l); return; }
    if (gXf.boot && gXf.front != gXf.boot && ns + 2000000ull >= idle) {
        if (xfHomeWithCopy(NVAccel::gAccel)) {
            OSAddAtomic64(1, &gCntXfIdleHomes);
            for (int i = 0; i < XF_SLOTS; i++) xfRelease(i);
        }
    }
    IOLockUnlock(l);
}
static void xfArmIdle(void)
{
    if (!gXfIdleCall) gXfIdleCall = thread_call_allocate(xfIdle, nullptr);
    if (!gXfIdleCall) return;
    uint64_t dl = 0; clock_interval_to_deadline((uint32_t)(gXeFlipIdleMs < 100 ? 100 : gXeFlipIdleMs), kMillisecondScale, &dl);
    thread_call_enter_delayed(gXfIdleCall, dl);
}

// lock held: ensure triple-buffered native-size scanout buffers exist for zero-tear AA scaling
static bool xfEnsureScaleBufs(unsigned pw, unsigned ph, unsigned pitch)
{
    bool allReady = (gXfScaleW == pw && gXfScaleH == ph && gXfScalePitch == pitch);
    for (int b = 0; b < kXfScaleBufs && allReady; b++) if (!gXfScaleBuf[b]) allReady = false;
    if (allReady) return true;
    const size_t bytes = (size_t)ph * pitch;
    for (int b = 0; b < kXfScaleBufs; b++) {
        if (gXfScaleMap[b]) { gXfScaleMap[b]->release(); gXfScaleMap[b] = nullptr; }
        gXfScaleKva[b] = nullptr;
        if (gXfScaleBuf[b]) { gXfScaleBuf[b]->complete(); gXfScaleBuf[b]->release(); gXfScaleBuf[b] = nullptr; }
    }
    for (int b = 0; b < kXfScaleBufs; b++) {
        IOBufferMemoryDescriptor *md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, bytes, 0x7ffffff000ull);
        if (!md || md->prepare() != kIOReturnSuccess) { if (md) md->release(); goto fail; }
        IOMemoryMap *m = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
        if (!m) { md->complete(); md->release(); goto fail; }
        gXfScaleBuf[b] = md; gXfScaleMap[b] = m; gXfScaleKva[b] = (unsigned int *)m->getVirtualAddress();
        bzero(gXfScaleKva[b], bytes);
        nvXeIopClflushOpt(gXfScaleKva[b], bytes);
    }
    gXfScaleW = pw; gXfScaleH = ph; gXfScalePitch = pitch;
    return true;
fail:
    for (int b = 0; b < kXfScaleBufs; b++) {
        if (gXfScaleMap[b]) { gXfScaleMap[b]->release(); gXfScaleMap[b] = nullptr; }
        gXfScaleKva[b] = nullptr;
        if (gXfScaleBuf[b]) { gXfScaleBuf[b]->complete(); gXfScaleBuf[b]->release(); gXfScaleBuf[b] = nullptr; }
    }
    gXfScaleW = gXfScaleH = gXfScalePitch = 0;
    return false;
}

// true: the frame is on the panel (or kept back); false: copy it as before
static bool nvXeFlipRunSync(NVAccel *a, IOService *fb, unsigned head, IOSurface *s, NVDisplayPipe *pipe)
{
    if (!gXeFlip || __atomic_load_n(&gXeFlipPanelPark, __ATOMIC_ACQUIRE) || __atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE) || head != 4 || !s || !a) return false;
    if (!gXeMmio && a->fPCI) gXeMmio = a->fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (!gXeMmio || gXeMmio->getLength() < 0x1000000) return xfNo(-8);
    const unsigned fmt = s->getPixelFormat();
    const int is10 = (fmt == 0x6c313072u) ? 1 : 0;
    if (fmt != 0x42475241u && !is10) return xfNo(-9);   // 'BGRA' or 'l10r'
    if (is10) OSAddAtomic64(1, &gCntIopL10r);
    const unsigned long long W = s->getWidth(), H = s->getHeight(), P = s->getBytesPerRow();
    if (!W || !H || W > 16384 || H > 16384 || P < 4 * W || (P & 63)) return xfNo(-10);
    IOMemoryDescriptor *md = s->getMemoryDescriptor();
    const unsigned long long bytes = H * P;
    if (!md || md->getLength() < bytes) return xfNo(-11);
    volatile xf_u8 *bar = (volatile xf_u8 *)gXeMmio->getVirtualAddress();
    xf_u32 pw = 0, ph = 0, ppitch = 0;
    const int p = xf_pipe_native(bar, &pw, &ph, &ppitch);
    if (p < 0) return xfNo(p);
    if (gXfExt.placed && p == gXfExtPipe) return xfNo(XF_NO_PIPE);
    if (gXf.boot && gXf.boot_stride) ppitch = (gXf.boot_stride & 0x7ffu) * 64u;
    if (pw >= 640u && ph >= 480u) {
        __atomic_store_n(&gXfPanelNativeW, pw, __ATOMIC_RELEASE);
        __atomic_store_n(&gXfPanelNativeH, ph, __ATOMIC_RELEASE);
    }
    const bool scaled = (W != pw || H != ph || P != ppitch);
    const bool hwScaleOk = scaled && gXeFlipScaler && (xf_pipe_find(bar, (xf_u32)W, (xf_u32)H, (xf_u32)P, 1) >= 0);
    if (scaled && !hwScaleOk) {
        if (!pipe || W < 640 || H < 480 || W > 7680 || H > 4320 || !pw || !ph || ppitch < 4u * pw || (ppitch & 63u))
            return xfNo(-10);
        nvSurfWaitReady(s->getSurfaceID());
        if (!nvAccelSurfCopyReady(s, head)) { OSAddAtomic64(1, &gCntXfKept); return true; }
        if (gXeFlipGpuScale) {
            IOSurface *comp = nvSurfCopyScaledCompanion(s->getSurfaceID());
            if (comp) {
                const unsigned long long cw = comp->getWidth(), ch = comp->getHeight(), cp = comp->getBytesPerRow();
                const unsigned cfmt = comp->getPixelFormat();
                IOMemoryDescriptor *cmd = comp->getMemoryDescriptor();
                const unsigned long long cbytes = (unsigned long long)ph * ppitch;
                if (cw == pw && ch == ph && cp == ppitch && cfmt == fmt && cmd && cmd->getLength() >= cbytes) {
                    if (gXeFlipGpuClflush) {
                        if (const void *ckva = pipe->iopMapSurface(comp->getSurfaceID(), cmd, cbytes))
                            nvXeIopClflushOpt(ckva, (size_t)cbytes);
                    }
                    IOLock *cl = xfLock();
                    if (cl) {
                        IOLockLock(cl);
                        gXf.bar = bar; gXf.pte = gXfPte; gXf.pipe = p;
                        const xf_u64 ckey = (xf_u64)(uintptr_t)cmd;
                        int ci = xf_lookup(&gXf, ckey);
                        bool okMap = (ci >= 0);
                        if (!okMap) {
                            const xf_u32 cpages = (xf_u32)((cbytes + 4095) >> 12);
                            if (cpages <= XF_SLOT_PAGES) {
                                ci = xf_pick(&gXf);
                                if (ci >= 0) {
                                    xfRelease(ci);
                                    if (cmd->prepare() == kIOReturnSuccess) {
                                        const uint64_t t0 = mach_absolute_time();
                                        bool whole = true;
                                        for (xf_u32 k = 0; k < cpages && whole; ) {
                                            IOByteCount len = 0;
                                            const addr64_t pa = cmd->getPhysicalSegment((IOByteCount)k << 12, &len, kIOMemoryMapperNone);
                                            if (!pa || (pa & 0xfff)) { whole = false; break; }
                                            xf_u32 run = (xf_u32)(len >> 12);
                                            if (!run) run = 1;
                                            if (k + run > cpages) run = cpages - k;
                                            for (xf_u32 seg = 0; seg < run; seg++) gXfPhys[k + seg] = pa + ((addr64_t)seg << 12);
                                            k += run;
                                        }
                                        const int mr = whole ? xf_map(&gXf, ci, ckey, gXfPhys, cpages) : -11;
                                        if (mr == XF_OK) {
                                            cmd->retain(); gXfMd[ci] = cmd;
                                            gXfGeo[ci][0] = pw; gXfGeo[ci][1] = ph; gXfGeo[ci][2] = ppitch;
                                            gXfIs10[ci] = is10;
                                            gXfMapUs = (int)nvXeUs(t0);
                                            OSAddAtomic64(1, &gCntXfMaps);
                                            okMap = true;
                                        } else {
                                            cmd->complete();
                                        }
                                    }
                                }
                            }
                        }
                        if (okMap) {
                            gXfIs10[ci] = is10;
                            gXfScaleUs = 0;
                            const uint64_t t1 = mach_absolute_time();
                            const bool canAsync = gXeFlipAsyncFlip && gXf.boot && gXf.front != gXf.boot &&
                                                  !gXf.scaler_on && gXf.cur_w == pw && gXf.cur_h == ph && gXf.cur_pitch == ppitch && gXf.cur_10bit == is10;
                            const int fr = canAsync ? xf_flip_async(&gXf, ci) : xf_flip_scaled(&gXf, ci, pw, ph, ppitch, is10);
                            gXfFlipUs = (int)nvXeUs(t1);
                            if (fr == XF_OK) { gXfFb = fb; gXfLastFlip = mach_absolute_time(); }
                            IOLockUnlock(cl);
                            ((OSObject *)comp)->release();
                            if (fr == XF_OK) {
                                OSAddAtomic64(1, &gCntXfFlips);
                                const SInt64 gn = OSAddAtomic64(1, &gCntXfGpuFlips);
                                if (gn < 3 || gn == 600) ALOG("xeflip: GPU-scaled frame #%lld %llux%llu -> %ux%u (slot %d, flip %d us)",
                                                              (long long)gn + 1, W, H, pw, ph, ci, gXfFlipUs);
                                xfArmIdle();
                                return true;
                            }
                            return xfNo(fr);
                        }
                        IOLockUnlock(cl);
                    }
                }
                ((OSObject *)comp)->release();
            }
        }
        IOLock *l = xfLock();
        if (!l) return xfNo(-8);
        IOLockLock(l);
        const unsigned int *src32 = (const unsigned int *)pipe->iopMapSurface(s->getSurfaceID(), md, bytes);
        if (!src32) { IOLockUnlock(l); return xfNo(-11); }
        if (gIopClflush) nvXeIopClflush(src32, (size_t)bytes);
        gXf.bar = bar; gXf.pte = gXfPte; gXf.pipe = p;
        if (!xfEnsureScaleBufs(pw, ph, ppitch)) { IOLockUnlock(l); return xfNo(-11); }
        const xf_u32 live = xf_rd(bar, XF_PLANE_SURFLIVE(p)) & ~0xfffu;
        const xf_u32 armed = xf_rd(bar, XF_PLANE_SURF(p)) & ~0xfffu;
        int idx = -1;
        for (int off = 1; off <= kXfScaleBufs; off++) {
            const int cand = (gXfScaleIdx + off) % kXfScaleBufs;
            const int cslot = xf_lookup(&gXf, 0x5CA1E000ULL + (xf_u64)cand);
            if (cslot < 0) { idx = cand; break; }
            const xf_u32 addr = xf_slot_addr(&gXf, cslot);
            if (addr != live && addr != armed) { idx = cand; break; }
        }
        if (idx < 0) idx = (gXfScaleIdx + 1) % kXfScaleBufs;
        IOMemoryDescriptor *bmd = gXfScaleBuf[idx];
        const xf_u64 key = 0x5CA1E000ULL + (xf_u64)idx;
        int i = xf_lookup(&gXf, key);
        if (i < 0) {
            const xf_u32 pages = (xf_u32)(((unsigned long long)ph * ppitch + 4095) >> 12);
            if (pages > XF_SLOT_PAGES) { IOLockUnlock(l); return xfNo(XF_TOO_BIG); }
            i = xf_pick(&gXf);
            if (i < 0) { IOLockUnlock(l); return xfNo(XF_NO_SLOT); }
            xfRelease(i);
            if (bmd->prepare() != kIOReturnSuccess) { IOLockUnlock(l); return xfNo(-11); }
            const uint64_t t0 = mach_absolute_time();
            bool whole = true;
            for (xf_u32 k = 0; k < pages && whole; k++) {
                IOByteCount len = 0;
                const addr64_t pa = bmd->getPhysicalSegment((IOByteCount)k << 12, &len, kIOMemoryMapperNone);
                if (!pa || (pa & 0xfff)) whole = false; else gXfPhys[k] = pa;
            }
            const int r = whole ? xf_map(&gXf, i, key, gXfPhys, pages) : -11;
            if (r != XF_OK) { bmd->complete(); IOLockUnlock(l); return xfNo(r); }
            bmd->retain(); gXfMd[i] = bmd;
            gXfGeo[i][0] = pw; gXfGeo[i][1] = ph; gXfGeo[i][2] = ppitch;
            gXfIs10[i] = is10;
            gXfMapUs = (int)nvXeUs(t0);
            OSAddAtomic64(1, &gCntXfMaps);
        } else {
            gXfIs10[i] = is10;
        }
        const uint64_t ts = mach_absolute_time();
        nvXeScaleDispatch(gXfScaleKva[idx], pw, ph, ppitch / 4u, src32, (unsigned)W, (unsigned)H, (unsigned)(P / 4u),
                          gXeFlipScaleFlush, gXeFlipThreads, is10 != 0, false);
        gXfScaleUs = (int)nvXeUs(ts);
        const uint64_t t1 = mach_absolute_time();
        const bool canAsync = gXeFlipAsyncFlip && gXf.boot && gXf.front != gXf.boot &&
                              !gXf.scaler_on && gXf.cur_w == pw && gXf.cur_h == ph && gXf.cur_pitch == ppitch && gXf.cur_10bit == is10;
        const int r = canAsync ? xf_flip_async(&gXf, i) : xf_flip_scaled(&gXf, i, pw, ph, ppitch, is10);
        gXfFlipUs = (int)nvXeUs(t1);
        if (r == XF_OK) { gXfScaleIdx = idx; gXfFb = fb; gXfLastFlip = mach_absolute_time(); }
        IOLockUnlock(l);
        if (r != XF_OK) return xfNo(r);
        const SInt64 n = OSAddAtomic64(1, &gCntXfFlips);
        if (n < 3 || n == 600) ALOG("xeflip: AA scaled frame #%lld %llux%llu -> %ux%u (slot %d, scale %d us, flip %d us)",
                                    (long long)n + 1, W, H, pw, ph, i, gXfScaleUs, gXfFlipUs);
        xfArmIdle();
        return true;
    }
    if (scaled && xf_pipe_find(bar, (xf_u32)W, (xf_u32)H, (xf_u32)P, 1) < 0) return xfNo(XF_NO_PIPE);
    // as the copy path: the composite must be finished, and its newest pixels in the surface's memory
    nvSurfWaitReady(s->getSurfaceID());
    if (!nvAccelSurfCopyReady(s, head)) { OSAddAtomic64(1, &gCntXfKept); return true; }
    IOLock *l = xfLock();
    if (!l) return xfNo(-8);
    IOLockLock(l);
    gXf.bar = bar; gXf.pte = gXfPte; gXf.pipe = p;
    const xf_u64 key = (xf_u64)(uintptr_t)md;
    int i = xf_lookup(&gXf, key);
    if (i < 0) {
        const xf_u32 pages = (xf_u32)((bytes + 4095) >> 12);
        if (pages > XF_SLOT_PAGES) { IOLockUnlock(l); return xfNo(XF_TOO_BIG); }
        i = xf_pick(&gXf);
        if (i < 0) { IOLockUnlock(l); return xfNo(XF_NO_SLOT); }
        xfRelease(i);
        if (md->prepare() != kIOReturnSuccess) { IOLockUnlock(l); return xfNo(-11); }
        const uint64_t t0 = mach_absolute_time();
        bool whole = true;
        for (xf_u32 k = 0; k < pages && whole; ) {
            IOByteCount len = 0;
            const addr64_t pa = md->getPhysicalSegment((IOByteCount)k << 12, &len, kIOMemoryMapperNone);
            if (!pa || (pa & 0xfff)) { whole = false; break; }
            xf_u32 run = (xf_u32)(len >> 12);
            if (!run) run = 1;
            if (k + run > pages) run = pages - k;
            for (xf_u32 seg = 0; seg < run; seg++) gXfPhys[k + seg] = pa + ((addr64_t)seg << 12);
            k += run;
        }
        const int r = whole ? xf_map(&gXf, i, key, gXfPhys, pages) : -11;
        if (r != XF_OK) { md->complete(); IOLockUnlock(l); return xfNo(r); }
        md->retain(); gXfMd[i] = md;
        gXfGeo[i][0] = W; gXfGeo[i][1] = H; gXfGeo[i][2] = P;
        gXfIs10[i] = is10;
        gXfMapUs = (int)nvXeUs(t0);
        const SInt64 nm = OSAddAtomic64(1, &gCntXfMaps);
        if (nm < 8) ALOG("xeflip: surface 0x%x %llux%llu pitch %llu -> slot %d at GGTT 0x%08x (%u pages, %d us)",
                         s->getSurfaceID(), W, H, P, i, xf_slot_addr(&gXf, i), pages, gXfMapUs);
    }
    const uint64_t t1 = mach_absolute_time();
    gXfIs10[i] = is10;
    const bool canAsync = gXeFlipAsyncFlip && gXf.boot && gXf.front != gXf.boot &&
                          gXf.cur_w == (xf_u32)W && gXf.cur_h == (xf_u32)H &&
                          gXf.cur_pitch == (xf_u32)P && gXf.scaler_on == (scaled ? 1 : 0) && gXf.cur_10bit == is10;
    const int r = canAsync ? xf_flip_async(&gXf, i) : xf_flip_scaled(&gXf, i, (xf_u32)W, (xf_u32)H, (xf_u32)P, is10);
    gXfFlipUs = (int)nvXeUs(t1);
    if (r == XF_OK) { gXfFb = fb; gXfLastFlip = mach_absolute_time(); }
    IOLockUnlock(l);
    if (r != XF_OK) return xfNo(r);
    const SInt64 n = OSAddAtomic64(1, &gCntXfFlips);
    if (n < 3 || n == 600) ALOG("xeflip: frame #%lld on the panel straight from surface 0x%x (slot %d, %d us to latch, boot 0x%08x)",
                                (long long)n + 1, s->getSurfaceID(), i, gXfFlipUs, gXf.boot);
    xfArmIdle();
    return true;
}
// after a copied frame (it went into the boot framebuffer): show the boot framebuffer again
static void nvXeFlipHome(unsigned head = 4)
{
    if (head == 1) {
        IOLock *el = gXfExtLock;
        if (!el) return;
        IOLockLock(el);
        if (gXfExt.bar && gXfExt.boot && gXfExt.front != gXfExt.boot && xf_home(&gXfExt))
            OSAddAtomic64(1, &gCntXfHomes);
        IOLockUnlock(el);
        return;
    }
    IOLock *l = gXfLock;
    if (!l) return;
    IOLockLock(l);
    if (gXf.bar && gXf.boot && gXf.front != gXf.boot && xf_home(&gXf)) OSAddAtomic64(1, &gCntXfHomes);
    IOLockUnlock(l);
}
// the accelerator stops: last frame into the boot framebuffer, boot framebuffer on the panel, surfaces let go
static void nvXeFlipAsyncWorkerMain(void *, wait_result_t)
{
    for (;;) {
        IOLockLock(gXfAsLock);
        while (!gXfAs.pending) {
            gXfAs.active = false;
            if (__atomic_load_n(&gXfAs.busy, __ATOMIC_RELAXED) || gXfAs.waitPipe) {
                NVDisplayPipe *sigPipe = gXfAs.waitPipe;
                gXfAs.waitPipe = nullptr;
                __atomic_store_n(&gXfAs.busy, 0, __ATOMIC_RELEASE);
                IOLockWakeup(gXfAsLock, (event_t)&gXfAs.busy, false);
                if (sigPipe) {
                    IOLockUnlock(gXfAsLock);
                    _ZN18IOAccelDisplayPipe26signalTransactionInterruptEPv(sigPipe, nullptr);
                    ((OSObject *)sigPipe)->release();
                    IOLockLock(gXfAsLock);
                    continue;
                }
            }
            IOLockWakeup(gXfAsLock, (event_t)&gXfAs.active, false);
            IOLockSleep(gXfAsLock, (event_t)&gXfAs.pending, THREAD_UNINT);
        }
        gXfAs.active = true;
        IOSurface *s = gXfAs.pending; gXfAs.pending = nullptr;
        NVAccel *a = gXfAs.a;
        IOService *fb = gXfAs.fb;
        unsigned head = gXfAs.head;
        NVDisplayPipe *pipe = gXfAs.pipe; gXfAs.pipe = nullptr;
        NVDisplayPipe *sigPipe = nullptr;
        if (gXeFlipPipeline && (__atomic_load_n(&gXfAs.busy, __ATOMIC_RELAXED) || gXfAs.waitPipe)) {
            sigPipe = gXfAs.waitPipe;
            gXfAs.waitPipe = nullptr;
            __atomic_store_n(&gXfAs.busy, 0, __ATOMIC_RELEASE);
            IOLockWakeup(gXfAsLock, (event_t)&gXfAs.busy, false);
        }
        IOLockUnlock(gXfAsLock);

        if (sigPipe) {
            _ZN18IOAccelDisplayPipe26signalTransactionInterruptEPv(sigPipe, nullptr);
            ((OSObject *)sigPipe)->release();
        }

        if (gXeFlip && s && a && fb && pipe) {
            if (nvXeFlipRunSync(a, fb, head, s, pipe))
                OSAddAtomic64(1, &gCntXfAsync);
        }
        if (s) ((OSObject *)s)->release();
        if (pipe) ((OSObject *)pipe)->release();

        IOLockLock(gXfAsLock);
        gXfAs.active = false;
        NVDisplayPipe *donePipe = nullptr;
        if (!gXfAs.pending) {
            donePipe = gXfAs.waitPipe;
            gXfAs.waitPipe = nullptr;
            __atomic_store_n(&gXfAs.busy, 0, __ATOMIC_RELEASE);
            IOLockWakeup(gXfAsLock, (event_t)&gXfAs.busy, false);
            IOLockWakeup(gXfAsLock, (event_t)&gXfAs.active, false);
        }
        IOLockUnlock(gXfAsLock);

        if (donePipe) {
            _ZN18IOAccelDisplayPipe26signalTransactionInterruptEPv(donePipe, nullptr);
            ((OSObject *)donePipe)->release();
        }
    }
}
static bool nvXeFlipAsyncEnsureWorker(void)
{
    if (__atomic_load_n(&gXfAs.started, __ATOMIC_ACQUIRE)) return true;
    static volatile SInt32 gXfAsInit = 0;
    if (!OSCompareAndSwap(0, 1, &gXfAsInit))
        return __atomic_load_n(&gXfAs.started, __ATOMIC_ACQUIRE);
    thread_t th = nullptr;
    if (kernel_thread_start(nvXeFlipAsyncWorkerMain, nullptr, &th) == KERN_SUCCESS && th) {
        thread_deallocate(th);
        __atomic_store_n(&gXfAs.started, true, __ATOMIC_RELEASE);
        return true;
    }
    OSCompareAndSwap(1, 0, &gXfAsInit);
    return false;
}
static int xfExtUsableCount(void)
{
    int ok = 0;
    if (gXfExt.placed) {
        for (int i = 0; i < XF_SLOTS; i++)
            if (gXfExt.base[i] && gXfExt.s[i].state != 2) ok++;
    }
    return ok;
}
static bool nvXeFlipExtRunSync(NVAccel *a, IOService *fb, IOSurface *s)
{
    if (!gXeFlip || __atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE) || !s || !a || !gXfExt.placed || xfExtUsableCount() < 2) return false;
    if (!gXeMmio && a->fPCI) gXeMmio = a->fPCI->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0, kIOMapInhibitCache);
    if (!gXeMmio || gXeMmio->getLength() < 0x1000000) return false;
    const unsigned fmt = s->getPixelFormat();
    const int is10 = (fmt == 0x6c313072u) ? 1 : 0;
    if (fmt != 0x42475241u && !is10) return false;
    const unsigned long long W = s->getWidth(), H = s->getHeight(), P = s->getBytesPerRow();
    if (!W || !H || P < 4 * W || (P & 63)) return false;
    IOMemoryDescriptor *md = s->getMemoryDescriptor();
    const unsigned long long bytes = H * P;
    if (!md || md->getLength() < bytes) return false;
    volatile xf_u8 *bar = (volatile xf_u8 *)gXeMmio->getVirtualAddress();
    int extPipe = gXfExtPipe;
    if (fb) {
        if (OSNumber *pn = OSDynamicCast(OSNumber, fb->getProperty("XeGfxExtPipe"))) {
            unsigned pv = pn->unsigned32BitValue();
            if (pv >= 1u && pv < 4u) { extPipe = (int)pv; gXfExtPipe = extPipe; }
        }
    }
    xf_u32 pw = 0, ph = 0, ppitch = 0;
    if (xf_pipe_for(bar, extPipe, &pw, &ph, &ppitch) < 0 || W != pw || H != ph) return false;
    nvSurfWaitReady(s->getSurfaceID());
    if (!nvAccelSurfCopyReady(s, 1)) return true;
    IOLock *el = xfExtLock();
    if (!el) return false;
    IOLockLock(el);
    const xf_u32 hwSurf = xf_rd(bar, XF_PLANE_SURF(extPipe)) & ~0xfffu;
    const xf_u32 hwLive = xf_rd(bar, XF_PLANE_SURFLIVE(extPipe)) & ~0xfffu;
    const bool pipeReset = (gXfExt.boot && hwSurf != gXfExt.front && hwLive == hwSurf && xf_slot_of(&gXfExt, hwLive) < 0);
    if (pipeReset || gXfExt.pipe != extPipe || (gXfExt.boot && (gXfExt.panel_w != pw || gXfExt.panel_h != ph))) {
        for (int j = 0; j < XF_SLOTS; j++) xfExtRelease(j);
        gXfExt.boot = 0; gXfExt.front = 0; gXfExt.wm_saved = 0; gXfExt.scaler_on = 0;
    }
    gXfExt.bar = bar; gXfExt.pte = gXfExtPte; gXfExt.pipe = extPipe;
    const xf_u64 key = (xf_u64)(uintptr_t)md;
    int i = xf_lookup(&gXfExt, key);
    if (i < 0) {
        const xf_u32 pages = (xf_u32)((bytes + 4095) >> 12);
        if (pages > XF_SLOT_PAGES) { IOLockUnlock(el); return false; }
        i = xf_pick(&gXfExt);
        if (i < 0) { IOLockUnlock(el); return false; }
        xfExtRelease(i);
        if (md->prepare() != kIOReturnSuccess) { IOLockUnlock(el); return false; }
        bool whole = true;
        for (xf_u32 k = 0; k < pages && whole; ) {
            IOByteCount len = 0;
            const addr64_t pa = md->getPhysicalSegment((IOByteCount)k << 12, &len, kIOMemoryMapperNone);
            if (!pa || (pa & 0xfff)) { whole = false; break; }
            xf_u32 run = (xf_u32)(len >> 12);
            if (!run) run = 1;
            if (k + run > pages) run = pages - k;
            for (xf_u32 seg = 0; seg < run; seg++) gXfExtPhys[k + seg] = pa + ((addr64_t)seg << 12);
            k += run;
        }
        const int mr = whole ? xf_map(&gXfExt, i, key, gXfExtPhys, pages) : -11;
        if (mr != XF_OK) { md->complete(); IOLockUnlock(el); return false; }
        md->retain(); gXfExtMd[i] = md;
        gXfExtGeo[i][0] = W; gXfExtGeo[i][1] = H; gXfExtGeo[i][2] = P;
        gXfExtIs10[i] = is10;
    }
    gXfExtIs10[i] = is10;
    const bool canAsync = gXeFlipAsyncFlip && gXfExt.boot && gXfExt.front != gXfExt.boot &&
                          gXfExt.cur_w == (xf_u32)W && gXfExt.cur_h == (xf_u32)H && gXfExt.cur_pitch == (xf_u32)P &&
                          gXfExt.cur_10bit == is10;
    const int r = canAsync ? xf_flip_async(&gXfExt, i) : xf_flip_scaled(&gXfExt, i, (xf_u32)W, (xf_u32)H, (xf_u32)P, is10);
    if (r == XF_OK) gXfExtFb = fb;
    IOLockUnlock(el);
    if (r == XF_OK) { OSAddAtomic64(1, &gCntXfExtFlips); return true; }
    return false;
}
static bool nvXeFlip(NVAccel *a, IOService *fb, unsigned head, IOSurface *s, NVDisplayPipe *pipe)
{
    if (__atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE)) return false;
    if (head == 1) return nvXeFlipExtRunSync(a, fb, s);
    if (head == 4 && __atomic_load_n(&gXeFlipPanelPark, __ATOMIC_ACQUIRE)) return false;
    if (!gXeFlip || !gXeFlipAsyncWorker || head != 4 || !s || !a || !fb || !pipe ||
        (s->getPixelFormat() != 0x42475241u && s->getPixelFormat() != 0x6c313072u) || !gXf.boot || gXf.front == gXf.boot)
        return nvXeFlipRunSync(a, fb, head, s, pipe);
    if (!gXfAsLock) {
        IOLock *l = IOLockAlloc();
        if (l && !OSCompareAndSwapPtr(nullptr, l, (void *volatile *)&gXfAsLock)) IOLockFree(l);
    }
    if (!gXfAsLock || !nvXeFlipAsyncEnsureWorker())
        return nvXeFlipRunSync(a, fb, head, s, pipe);

    ((OSObject *)s)->retain();
    ((OSObject *)pipe)->retain();
    IOLockLock(gXfAsLock);
    const bool inFlight = gXfAs.active || gXfAs.pending != nullptr;
    const bool needWait = (!gXeFlipPipeline || inFlight);
    IOSurface *oldS = gXfAs.pending;
    NVDisplayPipe *oldP = oldS ? gXfAs.pipe : nullptr;
    NVDisplayPipe *oldW = nullptr;
    gXfAs.a = a; gXfAs.fb = fb; gXfAs.head = head;
    gXfAs.pipe = pipe;
    gXfAs.pending = s;
    if (needWait) {
        oldW = gXfAs.waitPipe;
        ((OSObject *)pipe)->retain();
        gXfAs.waitPipe = pipe;
        gXfAs.busyPipe = pipe;
        __atomic_store_n(&gXfAs.busy, 1, __ATOMIC_RELEASE);
    }
    IOLockWakeup(gXfAsLock, (event_t)&gXfAs.pending, true);
    IOLockUnlock(gXfAsLock);

    if (oldS) { OSAddAtomic64(1, &gCntXfAsyncDrop); ((OSObject *)oldS)->release(); }
    if (oldP) ((OSObject *)oldP)->release();
    if (oldW) ((OSObject *)oldW)->release();
    return true;
}
static void nvXeFlipShutdown(bool permanent)
{
    if (permanent) {
        __atomic_store_n(&gXfShuttingDown, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&gXfRestoreOnWake, 0, __ATOMIC_RELEASE);
    }
    gXeFlip = 0;
    nvXeFlipAsyncDrain();
    nvSurfClearAllScaledCompanions();
    if (gXfIdleCall) thread_call_cancel(gXfIdleCall);
    if (gXfWakeCall) thread_call_cancel(gXfWakeCall);
    IOLock *l = gXfLock;
    if (l) {
        IOLockLock(l);
        if (xfHomeWithCopy(NVAccel::gAccel)) {
            for (int i = 0; i < XF_SLOTS; i++) xfRelease(i);
            xf_forget(&gXf);
            if (!permanent) {
                for (int i = 0; i < XF_SLOTS; i++) {
                    if (gXf.base[i]) { gXf.s[i].state = 0; gXf.s[i].pages = 0; }
                }
                gXf.boot = 0; gXf.front = 0; gXf.wm_saved = 0; gXf.scaler_on = 0;
            }
        }
        IOLockUnlock(l);
    }
    IOLock *el = gXfExtLock;
    if (el) {
        IOLockLock(el);
        if (gXfExt.bar && gXfExt.boot) (void)xf_home(&gXfExt);
        for (int i = 0; i < XF_SLOTS; i++) xfExtRelease(i);
        xf_forget(&gXfExt);
        if (!permanent) {
            for (int i = 0; i < XF_SLOTS; i++) {
                if (gXfExt.base[i]) { gXfExt.s[i].state = 0; gXfExt.s[i].pages = 0; }
            }
            gXfExt.boot = 0; gXfExt.front = 0; gXfExt.wm_saved = 0; gXfExt.scaler_on = 0;
        }
        IOLockUnlock(el);
    }
    OSIncrementAtomic(&gXfShutdownCount);
}
static void nvXeFlipPrepareSleep(void)
{
    const int was = gXeFlip ? 1 : 0;
    __atomic_store_n(&gXfRestoreOnWake, was, __ATOMIC_RELEASE);
    ALOG("xeflip: system will sleep -- disarming xeflip safely (restore=%d)", was);
    nvXeFlipShutdown(false);
}
static void nvXeFlipWakeWork(thread_call_param_t, thread_call_param_t)
{
    if (__atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE)) return;
    if (!__atomic_exchange_n(&gXfRestoreOnWake, 0, __ATOMIC_ACQ_REL)) return;
    nvXeFlipAsyncDrain();
    if (!xfHasUsableSlots()) xfPlaceNow();
    gXeFlip = 1;
    ALOG("xeflip: system wake -- re-armed xeflip (ggtt: %s)", gXfGgtt);
}
static void nvXeFlipScheduleWake(void)
{
    if (__atomic_load_n(&gXfShuttingDown, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&gXfRestoreOnWake, __ATOMIC_ACQUIRE))
        return;
    if (!gXfWakeCall) gXfWakeCall = thread_call_allocate(nvXeFlipWakeWork, nullptr);
    if (!gXfWakeCall) return;
    uint64_t dl = 0;
    clock_interval_to_deadline(1000, kMillisecondScale, &dl);
    thread_call_enter_delayed(gXfWakeCall, dl);
    ALOG("xeflip: system wake -- scheduled xeflip re-arm in 1000 ms");
}
#define XEFLIP_TRY(a, fb, head, s, pipe) nvXeFlip((a), (fb), (head), (s), (pipe))
// </xeflip>
