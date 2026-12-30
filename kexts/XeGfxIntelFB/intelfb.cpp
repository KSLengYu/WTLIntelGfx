// XeGfxIntelFramebuffer: Apple's IONDRVFramebuffer under a class name with "Intel" in it. CoreDisplay picks the GPU
// vendor from the IOFramebuffer class name, and IONDRVFramebuffer reads as no vendor, which turns IOPresentment off
// for WindowServer (I-108). Lives in the AuxKC because IONDRVSupport is in the system collection.
// <wtl> fork: nvgfx | author: watchthelight </wtl>
#include <IOKit/ndrvsupport/IONDRVFramebuffer.h>
#include <IOKit/ndrvsupport/IOMacOSVideo.h>
#include <IOKit/graphics/IODisplay.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <string.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <mach/mach_time.h>
#include <kern/thread_call.h>
#include <kern/clock.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/RootDomain.h>

#define XIFBLOG(fmt, ...) IOLog("XeGfxIntelFB: " fmt "\n", ##__VA_ARGS__)

// Boot guard as in NMIntelFB: each start counts in NVRAM, 120 s of uptime after start clears it, and two counted starts
// in a row make probe decline so IONDRVFramebuffer drives the panel again. Boot-arg -xeintelfboff declines always.
#define XIFB_GUARD_VAR "xeintelfb-starts"
// About This Mac shows "model" followed by the VRAM size; name the chip generation and graphics architecture
static const char *xifbModelName(uint16_t dev)
{
    switch (dev) {
    case 0x7d67: case 0x7d41: return "Intel Arrow Lake Xe-LPG";
    case 0x7d51: case 0x7dd1: return "Intel Arrow Lake Xe-LPG+";
    case 0x7d40: case 0x7d45: case 0x7d55: case 0x7dd5: return "Intel Meteor Lake Xe-LPG";
    default: return "Intel Xe Graphics";
    }
}
static unsigned xifbGuardStarts(IORegistryEntry *o)
{
    OSObject *v = o->copyProperty(XIFB_GUARD_VAR); OSData *d = OSDynamicCast(OSData, v);
    unsigned n = (d && d->getLength() >= 1) ? *(const unsigned char *)d->getBytesNoCopy() : 0;
    if (v) v->release();
    return n;
}
static bool xifbGuardTripped()
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return false;
    bool t = xifbGuardStarts(o) >= 2; o->release(); return t;
}
static void xifbGuardCount()
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return;
    unsigned char n = (unsigned char)(xifbGuardStarts(o) + 1);
    if (OSData *d = OSData::withBytes(&n, 1)) { if (o->setProperty(XIFB_GUARD_VAR, d)) XIFBLOG("boot guard: start %u without WindowServer so far (off after 2)", n); d->release(); }
    o->release();
}
static void xifbGuardClear()
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return;
    // removeProperty did not reach NVRAM (N-283); a zero count does, the same way the count itself is written
    // every start arms its own clear: a once-per-boot clear left a second start of the same boot counted (I-141)
    unsigned char z = 0;
    if (OSData *d = OSData::withBytes(&z, 1)) { if (o->setProperty(XIFB_GUARD_VAR, d)) XIFBLOG("boot guard cleared: still up 120 s after start"); d->release(); }
    o->release();
}

// kmutil places a kext in a kernel collection only with a _kmod_info symbol (Xcode generates it; this build does not)
#include <mach/kmod.h>
extern "C" kern_return_t _start(kmod_info_t *ki, void *d); extern "C" kern_return_t _stop(kmod_info_t *ki, void *d);
extern "C" { KMOD_EXPLICIT_DECL(org.watchthelight.XeGfxIntelFB, "0.10.25", _start, _stop) }
extern "C" kern_return_t _start(kmod_info_t *ki, void *d) { return KERN_SUCCESS; }
extern "C" kern_return_t _stop(kmod_info_t *ki, void *d)  { return KERN_SUCCESS; }


// The panel's EDID over the eDP AUX channel (AUX A, display version 14 layout), which the firmware left powered for
// its own modeset. Without it macOS sees "Unknown Display" and none of the panel's overrides (name, HiDPI sizes) apply.
#define XIFB_AUX_CTL  0x64010
#define XIFB_AUX_DATA 0x64014
static volatile uint32_t *gRegs;
static uint32_t xr(uint32_t o) { return gRegs[o / 4]; }
static void xw(uint32_t o, uint32_t v) { gRegs[o / 4] = v; }
static int xifbAux(const uint8_t *tx, int ntx, uint8_t *rx, int nrx)
{
    for (int i = 0; i < 100 && (xr(XIFB_AUX_CTL) & (1u << 31)); i++) IODelay(100);
    if (xr(XIFB_AUX_CTL) & (1u << 31)) return -1;
    for (int i = 0; i < ntx; i += 4) {
        uint32_t v = 0;
        for (int j = 0; j < 4 && i + j < ntx; j++) v |= (uint32_t)tx[i + j] << (24 - 8 * j);
        xw(XIFB_AUX_DATA + i, v);
    }
    // send busy, done, irq, timeout/receive error clears, max timeout, size, sync pulses 18 and 32, power request kept
    uint32_t ctl = (1u << 31) | (1u << 30) | (1u << 29) | (1u << 28) | (3u << 26) | (1u << 25) | ((uint32_t)ntx << 20) |
                   ((18u - 1) << 5) | (32u - 1) | (1u << 19);
    xw(XIFB_AUX_CTL, ctl);
    uint32_t st = 0;
    for (int i = 0; i < 200; i++) { st = xr(XIFB_AUX_CTL); if (!(st & (1u << 31))) break; IODelay(50); }
    xw(XIFB_AUX_CTL, st | (1u << 30) | (1u << 28) | (1u << 25));
    if ((st & (1u << 31)) || (st & ((1u << 28) | (1u << 25)))) return -1;
    int n = (st >> 20) & 0x1f; if (n > nrx) n = nrx;
    for (int i = 0; i < n; i++) rx[i] = (uint8_t)(xr(XIFB_AUX_DATA + (i & ~3)) >> (24 - 8 * (i & 3)));
    return n;
}
// one I2C-over-AUX transfer to the EDID address 0x50, retried while the sink defers
static int xifbI2c(uint8_t req, const uint8_t *data, int nd, uint8_t *rx, int nrx)
{
    uint8_t tx[20] = { (uint8_t)(req << 4), 0, 0x50, (uint8_t)(nd ? nd - 1 : (nrx > 1 ? nrx - 2 : 0)) };
    int ntx = (nd || nrx > 1) ? 4 : 3;
    for (int i = 0; i < nd; i++) tx[ntx++] = data[i];
    for (int t = 0; t < 7; t++) {
        int n = xifbAux(tx, ntx, rx, nrx);
        if (n >= 1 && !(rx[0] & 0xf0)) return n;
        IODelay(500);
    }
    return -1;
}
static bool xifbReadEdid(uint8_t *edid, int *len)
{
    uint8_t off = 0, rx[17];
    if (xifbI2c(0x4, &off, 1, rx, 1) < 1) return false;    // write, middle of transaction: offset 0
    int want = 128;
    for (int pos = 0; pos < want; pos += 16) {
        if (xifbI2c(0x5, nullptr, 0, rx, 17) != 17) return false;
        bcopy(rx + 1, edid + pos, 16);
        if (pos == 112) want = edid[126] ? 256 : 128;       // base block plus at most one extension (no segment pointer)
    }
    xifbI2c(0x1, nullptr, 0, rx, 1);                        // stop
    static const uint8_t hdr[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
    if (memcmp(edid, hdr, 8)) return false;
    for (int b = 0; b < want; b += 128) { uint8_t c = 0; for (int i = 0; i < 128; i++) c += edid[b + i]; if (c) return false; }
    *len = want;
    return true;
}
// pipe A's frame counter over about half a second: the refresh rate the firmware's mode runs at, in 16.16
static uint32_t xifbMeasureHz()
{
    const uint32_t fc = 0x70040;
    uint32_t a = xr(fc), b = a;
    for (int i = 0; i < 100 && (b = xr(fc)) == a; i++) IODelay(500);
    if (b == a) return 0;
    uint64_t t0 = mach_absolute_time(); IOSleep(500);
    uint32_t c = xr(fc); for (int i = 0; i < 100 && xr(fc) == c; i++) IODelay(100);
    uint64_t t1 = mach_absolute_time(), ns; absolutetime_to_nanoseconds(t1 - t0, &ns);
    uint32_t frames = xr(fc) - b;
    return ns ? (uint32_t)(((uint64_t)frames << 16) * 1000000000ull / ns) : 0;
}
// the EDID detailed timing nearest the measured rate, so the reported refresh is the panel's exact one
// <bootvram> The panel's preferred mode (the first detailed timing of the EDID) in XeGfxAGDC's NVRMTiming layout: tag,
// pixel clock in Hz, h visible/sync start/sync end/total, v the same, refresh in mHz, h and v sync polarity. Without it
// AGDC answers CoreDisplay's link query (0x921) with upstream's 2560x1600 165 Hz panel. ThinkBook: 3072x1920 60.000 Hz.
#define XIFB_TIMING_TAG 0x4b350001u
static bool xifbEdidTiming(const uint8_t *e, int len, uint32_t t[13])
{
    if (len < 128) return false;
    const uint8_t *d = e + 54;
    uint32_t clk = (d[0] | d[1] << 8) * 10000u; if (!clk) return false;
    uint32_t ha = d[2] | (d[4] & 0xf0) << 4, hb = d[3] | (d[4] & 0x0f) << 8, va = d[5] | (d[7] & 0xf0) << 4, vb = d[6] | (d[7] & 0x0f) << 8;
    uint32_t hso = d[8] | (d[11] & 0xc0) << 2, hsw = d[9] | (d[11] & 0x30) << 4;
    uint32_t vso = (d[10] >> 4) | (d[11] & 0x0c) << 2, vsw = (d[10] & 15) | (d[11] & 3) << 4;
    if (!ha || !va || !hb || !vb || !hsw || !vsw) return false;
    uint64_t tot = (uint64_t)(ha + hb) * (va + vb);
    t[0] = XIFB_TIMING_TAG; t[1] = clk;
    t[2] = ha; t[3] = ha + hso; t[4] = ha + hso + hsw; t[5] = ha + hb;
    t[6] = va; t[7] = va + vso; t[8] = va + vso + vsw; t[9] = va + vb;
    t[10] = (uint32_t)((uint64_t)clk * 1000 / tot); t[11] = (d[17] >> 1) & 1; t[12] = (d[17] >> 2) & 1;
    return true;
}
static uint32_t xifbSnapHz(const uint8_t *e, int len, uint32_t meas)
{
    uint32_t best = meas, bd = ~0u;
    auto dtd = [&](const uint8_t *d) {
        uint32_t clk = (d[0] | d[1] << 8) * 10000u; if (!clk) return;
        uint32_t ht = d[2] | (d[4] & 0xf0) << 4, hb = d[3] | (d[4] & 0x0f) << 8;
        uint32_t vt = d[5] | (d[7] & 0xf0) << 4, vb = d[6] | (d[7] & 0x0f) << 8;
        uint64_t tot = (uint64_t)(ht + hb) * (vt + vb); if (!tot) return;
        uint32_t hz = (uint32_t)(((uint64_t)clk << 16) / tot), d0 = hz > meas ? hz - meas : meas - hz;
        if (d0 < bd) { bd = d0; best = hz; }
    };
    for (int i = 0; i < 4; i++) dtd(e + 54 + 18 * i);
    if (len >= 256 && e[128] == 0x02) for (int o = e[130]; o >= 4 && o + 18 <= 127; o += 18) dtd(e + 128 + o);
    return (meas && bd > meas / 50) ? meas : best;    // more than 2 % off: keep the measurement
}

// <bootvram> The GOP framebuffer on the ThinkBook lies in stolen memory (phys 0x7a800000), outside both GFX0 BARs, so
// IONDRVFramebuffer on GFX0 finds no VRAM and never comes online: WindowServer's "Creating FB 1 of 1" for the Intel GPU
// fails ("Failed to open connection to framebuffer") and it falls back to UEFIGraphicsFB's .Display_boot, which has no
// GPU above it, so IOPresentment stays off (2026-11-02 21:54). The console range as GFX0 device memory lets the boot
// NDRV find it there. Appended last, so every BAR keeps its index. Boot-arg -xeintelfbnovram skips it.
// true when GFX0 holds the console range afterwards
static bool xifbAddConsoleRange(IOService *pci)
{
    int off = 0;
    if (PE_parse_boot_argn("-xeintelfbnovram", &off, sizeof off)) { XIFBLOG("boot vram: off by boot-arg"); return false; }
    PE_Video v; bzero(&v, sizeof v);
    if (IOService::getPlatform()->getConsoleInfo(&v) != kIOReturnSuccess || !v.v_baseAddr || !v.v_rowBytes || !v.v_height) {
        XIFBLOG("boot vram: no console info"); return false;
    }
    uint64_t base = v.v_baseAddr, len = v.v_length ? v.v_length : (uint64_t)v.v_rowBytes * v.v_height;
    OSArray *mem = pci->getDeviceMemory(); unsigned n = mem ? mem->getCount() : 0;
    for (unsigned i = 0; i < n; i++) {
        IOMemoryDescriptor *m = OSDynamicCast(IOMemoryDescriptor, mem->getObject(i)); if (!m) continue;
        uint64_t a = m->getPhysicalAddress();
        if (base >= a && base + len <= a + m->getLength()) { XIFBLOG("boot vram: console %#llx already in device memory %u", base, i); return true; }
    }
    IODeviceMemory *c = IODeviceMemory::withRange((IOPhysicalAddress)base, (IOPhysicalLength)len); if (!c) return false;
    OSArray *nm = mem ? OSArray::withArray(mem, n + 1) : OSArray::withCapacity(1);
    bool added = nm && nm->setObject(c);
    if (added) {
        pci->setDeviceMemory(nm);
        XIFBLOG("boot vram: console %lux%lu rowbytes %lu at phys %#llx (%llu B) added as device memory %u", v.v_width,
                v.v_height, v.v_rowBytes, base, len, n);
    }
    OSSafeReleaseNULL(nm); c->release();
    return added;
}


// Hardware cursor on pipe A's cursor plane. Without one IOFramebuffer draws a software cursor, every move damages a
// rect around it, and WindowServer recomposites blurred window backdrops there (the I-119 square).
// The GOP maps a GGTT block for its framebuffer (0xff000000 on the Legion, 0xff600000 on another laptop's firmware, so
// the address is read from PLANE_SURF, not assumed). Our 64 pages at XIFB_CUR_GGTT lie in i915's reserved top of GGTT, so
// pointing them at our own pages leaves everything else alone as long as the GOP block ends below them (curSetup checks).
#define XIFB_CUR_DIM       256u
#define XIFB_CUR_SRC_DIM   512u
#define XIFB_CUR_GGTT      0xfffa0000u
#define XIFB_CUR_GGTT_ALT  0xfef80000u   // second 256 KiB slot above GUC_GGTT_TOP (0xfee00000) for VBlank ping-pong
#define XIFB_CUR_GGTT_ALT2 0xfef40000u   // third 256 KiB slot so rapid shake-to-magnify never overwrites scanning-out slot
#define XIFB_GSM           0x800000u     // GGTT PTEs in BAR0
#define XIFB_CUR_CTL       0x70080
#define XIFB_CUR_BASE      0x70084
#define XIFB_CUR_POS       0x70088
#define XIFB_CUR_SURFLIVE  0x700ac
#define XIFB_CUR_WM0   0x70140
#define XIFB_CUR_SAGV  0x70158
#define XIFB_CUR_BUF   0x7017c
#define XIFB_P1_BUF    0x7027c
#define XIFB_P1_SURF   0x7019c
// PLANE_CTL_1_A, PLANE_STRIDE_1_A and PLANE_SIZE_1_A (i915 intel_display_regs.h; same offsets as REG_PLANE_*_1A in
// shim/include/xg_fbreloc.h). Used only to find where the firmware framebuffer ends.
#define XIFB_P1_CTL    0x70180
#define XIFB_P1_STRIDE 0x70188
#define XIFB_P1_SIZE   0x70190

// <backlight> Native brightness (2026-11-17). The firmware leaves the eDP backlight on the south display PWM, controller 0
// (BXT_BLC_PWM_CTL 0xc8250 enabled, FREQ 0xc8254, DUTY 0xc8258; Broxton layout on display version 14), and nothing in
// macOS drove it: the panel was an AppleDisplay with no brightness. IOGraphics needs three things for the built-in panel
// and its slider: a service named "backlight" before the first framebuffer opens (SSDT-PNLF, _CID "backlight"); the
// framebuffer reporting a built-in TFT panel (kConnectionFlags + getAppleSense, so AppleBacklightDisplay matches); and an
// IODisplayParameterHandler under that backlight service, which IODisplay adds and which owns "brightness". Here the
// framebuffer publishes its register window and XeGfxBacklight (below, on PNLF's APP0002) writes DUTY. Brightness
// 0-1024 maps to 1-100% of the PWM period, so the panel never goes black. Boot-arg -xeintelfbnobl turns all of it off.
#define XIFB_BL_CTL  0xc8250
#define XIFB_BL_FREQ 0xc8254
#define XIFB_BL_DUTY 0xc8258
#define XIFB_BL_MAX  1024
#define XIFB_BL_LMAX 65536   // the linear keys' range, as on Intel MacBooks
static volatile uint32_t *gBlRegs;   // set by the framebuffer once its BAR 0 is mapped
static bool xifbBlOff() { int off = 0; return PE_parse_boot_argn("-xeintelfbnobl", &off, sizeof off); }
static uint32_t xifbBlFreq()         // the PWM period, 0 when the controller is off or not reachable
{
    if (!gBlRegs || !(gBlRegs[XIFB_BL_CTL / 4] & 0x80000000u)) return 0;
    return gBlRegs[XIFB_BL_FREQ / 4];
}
// <auxbl> lab 0.10.3: OLED panels (Zenbook UX3405MA, Samsung ATNA40CU06) have no PWM backlight: the firmware leaves the
// PWM controller off and the panel's TCON takes its brightness in nits over DP AUX (Intel's HDR backlight interface,
// DPCD 0x340-0x357; Linux: intel_dp_aux_backlight.c). This is a minimal native-AUX transfer on AUX channel A (eDP) after
// Linux's intel_dp_aux_xfer(): polled, no interrupt, every wait bounded. Used only when the PWM is off.
#define XIFB_AUX_CTL  0x64010
#define XIFB_AUX_DATA 0x64014
static IOLock *gAuxLock;
static uint32_t gAuxStatus;          // CTL after the last transfer, for the log
static int gAuxMode = -1;            // -1 not probed, 0 none, 1 Intel nits interface
static int gAuxNitsMax = 500, gAuxNitsMin = 4, gAuxNits = -1;
static int gAuxLevel = -1;       // the last level set through xifbBlSetRaw (0..XIFB_BL_MAX)
static int xifbAuxXfer(const uint8_t *tx, int txn, uint8_t *rx, int rxmax)   // reply bytes, or < 0
{
    volatile uint32_t *r = gBlRegs;
    if (!r || txn < 1 || txn > 20) return -1;
    uint32_t st = r[XIFB_AUX_CTL / 4];
    if (!(st & (1u << 18))) {        // MTL: AUX power request/status
        r[XIFB_AUX_CTL / 4] = (st & ~0x80000000u) | (1u << 19);
        for (int i = 0; i < 40 && !(r[XIFB_AUX_CTL / 4] & (1u << 18)); i++) IOSleep(1);
        if (!(r[XIFB_AUX_CTL / 4] & (1u << 18))) { gAuxStatus = r[XIFB_AUX_CTL / 4]; return -2; }
    }
    int t;
    for (t = 0; t < 5 && (r[XIFB_AUX_CTL / 4] & 0x80000000u); t++) IOSleep(1);
    if (t == 5) { gAuxStatus = r[XIFB_AUX_CTL / 4]; return -3; }
    // busy | done | timeout error | timeout max | receive error | size | power request | fast-wake sync 18 | sync 32
    const uint32_t send = 0x80000000u | 0x40000000u | 0x10000000u | (3u << 26) | 0x02000000u | ((uint32_t)txn << 20) |
                          (1u << 19) | ((18u - 1) << 5) | (32u - 1);
    for (int tries = 0; tries < 5; tries++) {
        for (int i = 0; i < txn; i += 4) {
            uint32_t v = 0;
            for (int j = 0; j < 4 && i + j < txn; j++) v |= (uint32_t)tx[i + j] << (24 - 8 * j);
            r[(XIFB_AUX_DATA + i) / 4] = v;
        }
        r[XIFB_AUX_CTL / 4] = send;
        for (int i = 0; i < 400 && ((st = r[XIFB_AUX_CTL / 4]) & 0x80000000u); i++) IODelay(50);   // 20 ms at most
        r[XIFB_AUX_CTL / 4] = st | 0x40000000u | 0x10000000u | 0x02000000u;                       // clear done and errors
        gAuxStatus = st;
        if (st & 0x80000000u) return -4;
        if (st & 0x10000000u) continue;                        // timeout: the hardware already waited
        if (st & 0x02000000u) { IODelay(500); continue; }      // receive error
        if (!(st & 0x40000000u)) continue;
        int n = (int)((st >> 20) & 0x1f);
        if (n == 0 || n > 20) return -5;
        if (n > rxmax) n = rxmax;
        for (int i = 0; i < n; i += 4) {
            const uint32_t v = r[(XIFB_AUX_DATA + i) / 4];
            for (int j = 0; j < 4 && i + j < n; j++) rx[i + j] = (uint8_t)(v >> (24 - 8 * j));
        }
        return n;
    }
    return -6;
}
// DPCD native read (wr = false) or write of 1..16 bytes; returns the byte count, or < 0. Deferred replies are retried.
static int xifbDpcd(bool wr, uint32_t addr, uint8_t *buf, int n)
{
    if (!gAuxLock || n < 1 || n > 16) return -1;
    uint8_t tx[20], rx[20]; int ret = -7;
    tx[0] = (uint8_t)((wr ? 0x80 : 0x90) | ((addr >> 16) & 0xf)); tx[1] = (uint8_t)(addr >> 8); tx[2] = (uint8_t)addr; tx[3] = (uint8_t)(n - 1);
    if (wr) for (int i = 0; i < n; i++) tx[4 + i] = buf[i];
    IOLockLock(gAuxLock);
    for (int k = 0; k < 8; k++) {
        const int got = xifbAuxXfer(tx, wr ? 4 + n : 4, rx, sizeof rx);
        if (got < 0) { ret = got; break; }
        const int reply = rx[0] >> 4;
        if (reply == 2) { IOSleep(1); ret = -8; continue; }    // defer
        if (reply != 0) { ret = -9; break; }                   // nack
        if (wr) { ret = n; break; }
        if (got - 1 < n) { ret = -10; break; }
        for (int i = 0; i < n; i++) buf[i] = rx[1 + i];
        ret = n; break;
    }
    IOLockUnlock(gAuxLock);
    return ret;
}
static void xifbAuxDump(const char *what, uint32_t addr, int n)
{
    uint8_t b[16] = {0}; const int r = xifbDpcd(false, addr, b, n);
    if (r < 0) XIFBLOG("aux backlight: %s: DPCD %03x read failed (%d, AUX status %08x)", what, addr, r, gAuxStatus);
    else XIFBLOG("aux backlight: %s: DPCD %03x = %02x %02x %02x %02x %02x %02x %02x %02x", what, addr, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
}
static void xifbAuxProbe()           // once, from start(), when the PWM is off
{
    if (gAuxMode >= 0) return;
    gAuxMode = 0;
    int off = 0; if (PE_parse_boot_argn("-xeintelfbnoaux", &off, sizeof off)) { XIFBLOG("aux backlight: off by boot-arg"); return; }
    if (!gAuxLock) gAuxLock = IOLockAlloc();
    if (!gAuxLock || !gBlRegs) return;
    uint32_t v = 0;
    if (PE_parse_boot_argn("xeintelfbnits", &v, sizeof v) && v >= 50 && v <= 2000) gAuxNitsMax = (int)v;
    XIFBLOG("aux backlight: AUX A control %08x before the first transfer", gBlRegs[XIFB_AUX_CTL / 4]);
    uint8_t oui[3] = { 0x00, 0xaa, 0x01 };                     // the TCON answers its Intel registers only to an Intel source OUI
    const int w = xifbDpcd(true, 0x300, oui, 3);
    if (w < 0) { XIFBLOG("aux backlight: source OUI write failed (%d, AUX status %08x): no AUX brightness", w, gAuxStatus); return; }
    IOSleep(30);
    uint8_t cap[4] = {0}, ctl = 0, nits[2] = {0};
    const int c = xifbDpcd(false, 0x340, cap, 4);
    xifbAuxDump("Intel TCON caps", 0x340, 8); xifbAuxDump("Intel brightness", 0x350, 8);
    xifbAuxDump("eDP caps", 0x700, 8); xifbAuxDump("eDP backlight", 0x720, 8); xifbAuxDump("eDP luminance", 0x730, 8);
    if (c != 4 || cap[0] < 1 || !(cap[1] & 0x10)) { XIFBLOG("aux backlight: no Intel nits interface (read %d, caps %02x %02x %02x %02x)", c, cap[0], cap[1], cap[2], cap[3]); return; }
    gAuxMode = 1;
    if (xifbDpcd(false, 0x344, &ctl, 1) == 1 && (ctl & 0x10) && xifbDpcd(false, 0x354, nits, 2) == 2) gAuxNits = nits[0] | (nits[1] << 8);
    XIFBLOG("aux backlight: Intel nits interface v%u, SDR over %s, control %02x, now %d nits, range %d..%d",
            cap[0], (cap[2] & 1) ? "AUX" : "PWM (AUX forced here)", ctl, gAuxNits, gAuxNitsMin, gAuxNitsMax);
}
static bool xifbAuxSetNits(int n)
{
    if (gAuxMode != 1) return false;
    if (n < gAuxNitsMin) n = gAuxNitsMin;
    if (n > gAuxNitsMax) n = gAuxNitsMax;
    uint8_t b[4] = { (uint8_t)n, (uint8_t)(n >> 8), 0, 0 }, ctl = 0;
    if (xifbDpcd(true, 0x354, b, 4) != 4) { static unsigned l; if (l++ < 8) XIFBLOG("aux backlight: nits write failed (AUX status %08x)", gAuxStatus); return false; }
    if (xifbDpcd(false, 0x344, &ctl, 1) == 1 && !(ctl & 0x10)) { ctl |= 0x10; xifbDpcd(true, 0x344, &ctl, 1); }
    gAuxNits = n;
    return true;
}
static bool xifbAuxSetZero()
{
    if (gAuxMode != 1) return false;
    uint8_t b[4] = { 0, 0, 0, 0 };
    return xifbDpcd(true, 0x354, b, 4) == 4;
}
// </auxbl>
static int xifbBlGet()
{
    const uint32_t f = xifbBlFreq();
    if (!f) {
        if (gAuxMode != 1) return -1;
        if (gAuxLevel >= 0) return gAuxLevel;
        const int n = gAuxNits < 0 ? gAuxNitsMax : gAuxNits;   // not under AUX control yet: the panel is at its maximum
        return n <= gAuxNitsMin ? 0 : n >= gAuxNitsMax ? XIFB_BL_MAX : (n - gAuxNitsMin) * XIFB_BL_MAX / (gAuxNitsMax - gAuxNitsMin);
    }
    const uint64_t pm = (uint64_t)gBlRegs[XIFB_BL_DUTY / 4] * 1000 / f;   // per mille
    return pm <= 10 ? 0 : pm >= 1000 ? XIFB_BL_MAX : (int)((pm - 10) * XIFB_BL_MAX / 990);
}
// <auxbl> 0.10.7: the level survives a restart. It is kept in NVRAM (2 bytes, written 3 s after the last change so a
// slider drag is one write) and put back in start(), before the display asks what the level is.
#define XIFB_BL_VAR "xeintelfb-brightness"
// <lab> 0.10.9: upstream PR #25 review, point 1: "force curArm() to fail for a whole boot and check that the cursor
// still draws and moves". `sudo nvram xeintelfb-curtest=1` arms this for ONE boot: start() reads it and removes it.
#define XIFB_CURTEST_VAR "xeintelfb-curtest"
static bool gCurTest;
static void xifbCurTestClearFn(thread_call_param_t, thread_call_param_t)
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return;
    o->removeProperty(XIFB_CURTEST_VAR); o->release();
    XIFBLOG("hw cursor test: %s removed from NVRAM (next boot is normal)", XIFB_CURTEST_VAR);
}
static bool xifbCurTestLoad()
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return false;
    OSObject *v = o->copyProperty(XIFB_CURTEST_VAR); const bool on = v != nullptr; if (v) v->release(); o->release();
    if (on) if (thread_call_t tc = thread_call_allocate(xifbCurTestClearFn, nullptr)) {
        uint64_t dl; clock_interval_to_deadline(5, kSecondScale, &dl); thread_call_enter_delayed(tc, dl); }
    return on;
}
static thread_call_t gBlSaveCall; static volatile int gBlSaveV = -1; static int gBlRestored;
static int xifbBlLoad()
{
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return -1;
    OSObject *v = o->copyProperty(XIFB_BL_VAR); OSData *d = OSDynamicCast(OSData, v); int r = -1;
    if (d && d->getLength() == 2) { const unsigned char *b = (const unsigned char *)d->getBytesNoCopy(); r = b[0] | (b[1] << 8); if (r > XIFB_BL_MAX) r = -1; }
    if (v) v->release();
    o->release(); return r;
}
static void xifbBlSaveFn(thread_call_param_t, thread_call_param_t)
{
    const int v = gBlSaveV; if (v < 0) return;
    IORegistryEntry *o = IORegistryEntry::fromPath("/options", gIODTPlane); if (!o) return;
    const unsigned char b[2] = { (unsigned char)v, (unsigned char)(v >> 8) };
    if (OSData *d = OSData::withBytes(b, 2)) { const bool ok = o->setProperty(XIFB_BL_VAR, d); d->release(); static unsigned l; if (l++ < 20) XIFBLOG("backlight: level %d %s in NVRAM", v, ok ? "saved" : "NOT saved"); }
    o->release();
}
static void xifbBlNote(int v)
{
    gBlSaveV = v;
    if (!gBlSaveCall) gBlSaveCall = thread_call_allocate(xifbBlSaveFn, nullptr);
    if (!gBlSaveCall) return;
    uint64_t dl; clock_interval_to_deadline(3, kSecondScale, &dl);
    thread_call_enter_delayed(gBlSaveCall, dl);
}
static bool xifbBlSetRaw(uint32_t v)
{
    const uint32_t f = xifbBlFreq();
    if (v > XIFB_BL_MAX) v = XIFB_BL_MAX;
    if (!f) { gAuxLevel = (int)v; }   // 0.10.8: the level as asked, so nits rounding cannot creep (307 -> 305 -> 302 over three boots)
    if (!f) return xifbAuxSetNits(gAuxNitsMin + (int)v * (gAuxNitsMax - gAuxNitsMin) / XIFB_BL_MAX);
    gBlRegs[XIFB_BL_DUTY / 4] = (uint32_t)((uint64_t)f * (10 + (uint64_t)v * 990 / XIFB_BL_MAX) / 1000);
    return true;
}
static void xifbBlPublish(uint32_t v);   // the display's own record of the level (below, with the handler)
static void xifbUnblankIfNeeded(const char *why, uint32_t v);
static bool xifbBlSet(uint32_t v)
{
    if (v > XIFB_BL_MAX) v = XIFB_BL_MAX;
    if (!xifbBlSetRaw(v)) return false;
    xifbBlNote((int)v); xifbBlPublish(v);
    return true;
}
// <auxbl> debug.xeintelfb_brightness: 0-1000 per mille, works without the system slider. debug.xeintelfb_dpcd: write
// "r ADDR N" or "w ADDR B0 B1 ..." (hex), read the answer back.
static int xifb_brightness_sysctl SYSCTL_HANDLER_ARGS
{
    const int cur = xifbBlGet(); int v = cur < 0 ? -1 : cur * 1000 / XIFB_BL_MAX;
    const int e = sysctl_handle_int(oidp, &v, 0, req);
    if (e || !req->newptr) return e;
    if (v < 0 || v > 1000) return EINVAL;
    if (v > 0) xifbUnblankIfNeeded("sysctl brightness", (uint32_t)v);
    return xifbBlSet((uint32_t)v * XIFB_BL_MAX / 1000) ? 0 : ENXIO;
}
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_brightness, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, xifb_brightness_sysctl, "I",
            "built-in panel brightness, per mille (PWM or DP AUX)");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_brightness_restored, CTLFLAG_RD | CTLFLAG_LOCKED, &gBlRestored, 0, "1 = this boot started from the level saved in NVRAM");
static char gDpcdStr[160] = "idle";
static int xifb_dpcd_sysctl SYSCTL_HANDLER_ARGS
{
    char in[160]; strlcpy(in, gDpcdStr, sizeof in);
    const int e = sysctl_handle_string(oidp, in, sizeof in, req);
    if (e || !req->newptr) return e;
    if (!gAuxLock || !gBlRegs) { strlcpy(gDpcdStr, "no AUX", sizeof gDpcdStr); return 0; }
    char *q = in; const bool wr = *q == 'w'; if (*q != 'r' && *q != 'w') return EINVAL;
    q++; const uint32_t addr = (uint32_t)strtoul(q, &q, 16); uint8_t b[16] = {0}; int n = 0;
    if (addr > 0xfffff) return EINVAL;
    if (wr) { while (n < 16) { char *z = q; const unsigned long x = strtoul(q, &z, 16); if (z == q) break; b[n++] = (uint8_t)x; q = z; } }
    else n = (int)strtoul(q, &q, 16);
    if (n < 1 || n > 16) return EINVAL;
    const int r = xifbDpcd(wr, addr, b, n);
    int w = snprintf(gDpcdStr, sizeof gDpcdStr, "%s %03x %d (status %08x):", wr ? "w" : "r", addr, r, gAuxStatus);
    for (int i = 0; i < n && w > 0 && (size_t)w < sizeof gDpcdStr - 4; i++) w += snprintf(gDpcdStr + w, sizeof gDpcdStr - (size_t)w, " %02x", b[i]);
    return 0;
}
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_dpcd, CTLTYPE_STRING | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0, xifb_dpcd_sysctl, "A",
            "DPCD over AUX A: write 'r ADDR N' or 'w ADDR B0 ..' (hex), then read the result");
// </auxbl>
// </backlight>

static void xifbBlAttachHandler(IOService *fb);   // <auxbl> 0.10.4
class XeGfxIntelFramebuffer;
static XeGfxIntelFramebuffer *gXifbMain = nullptr;
static int gCurScale = 1;
static int gPanelBlank = 0;
static uint64_t gBlReconfigAt = 0;
static int g10Bit = 1;
static int gProMotion = 1;
static int gProMotionIdleMs = 2500;
static int gRrHw = 1;
static int gVrrModes = 1;
static int gCurSync = 2;
static int xifb_cursor_scale_sysctl SYSCTL_HANDLER_ARGS;
static int xifb_blank_sysctl SYSCTL_HANDLER_ARGS;
static int xifb_hw_hz_sysctl SYSCTL_HANDLER_ARGS;
static int xifb_cur_info_sysctl SYSCTL_HANDLER_ARGS;
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_cursor_scale, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
            0, 0, xifb_cursor_scale_sysctl, "I", "1 = scale hardware cursor image to HiDPI ratio; 0 = raw 1:1");
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_blank, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
            0, 0, xifb_blank_sysctl, "I", "1 = blank OLED panel (plane off + 0 nits, eDP link kept); 0 = active");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_10bit, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &g10Bit, 0,
           "1 = expose 30-bit (10 bpc) display pixel format; 0 = 24-bit only");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_promotion, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &gProMotion, 0,
           "1 = adaptive 60-165 Hz ProMotion when a 165 Hz/ProMotion mode is active; 0 = locked max Hz");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_idle_ms, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &gProMotionIdleMs, 0,
           "ProMotion idle hold before 60 Hz drop (ms, default 2500)");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_rr_hw, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &gRrHw, 0,
           "1 = hardware Pipe A LRR timing switch (TRANS_VTOTAL_A); 0 = software VBL period fallback");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_vrr_modes, CTLFLAG_RD | CTLFLAG_LOCKED, &gVrrModes, 0,
           "1 = ProMotion verticalBlankingExtension exposed on 165 Hz modes");
SYSCTL_INT(_debug, OID_AUTO, xeintelfb_cur_sync, CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, &gCurSync, 0,
           "cursor MMIO sync: 0=immediate+evade, 1=1x/frame pre-VBL coalesced (default), 2=1x/frame post-VBL");
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_hw_hz, CTLTYPE_INT | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
            0, 0, xifb_hw_hz_sysctl, "I", "live measured Pipe A frame counter rate * 100 (e.g. 16500 = 165.00 Hz)");
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_cur_info, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_ANYBODY | CTLFLAG_LOCKED,
            0, 0, xifb_cur_info_sysctl, "A", "hardware cursor diagnostics (slots, ok, declined, max size)");
static int xifb_mux_park_sysctl SYSCTL_HANDLER_ARGS;
static int gMuxParked = 0;
static bool xifbMuxArmed(void) {
    static int armed = -1;
    if (armed < 0) {
        char v[16] = {};
        armed = (PE_parse_boot_argn("xegfxmux", v, sizeof(v)) && strcmp(v, "arm") == 0) ? 1 : 0;
    }
    return armed == 1;
}
SYSCTL_PROC(_debug, OID_AUTO, xeintelfb_mux_park, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED, 0, 0,
            xifb_mux_park_sysctl, "I", "0=online, 1=park+offline(fireConnect), 2=park-only fallback (requires xegfxmux=arm)");

class XeGfxIntelFramebuffer : public IONDRVFramebuffer {
    OSDeclareDefaultStructors(XeGfxIntelFramebuffer)
    uint8_t fEdid[256]; int fEdidLen = 0; uint32_t fHz16 = 0;
    struct XifbMode { IODisplayModeID id; uint32_t w, h, hz16; uint16_t vtot, vblankExt; };
    bool fHiDpiOn = false, fHasEdidT = false;
    bool fAllowSleep = false;
    IONotifier *fPmNote = nullptr;
    thread_call_t fWakeCall = nullptr;
    volatile bool fInSystemSleep = false;
    volatile bool fMuxParked = false;
    volatile bool fMuxOffline = false;
    int fMuxSavedBl = -1;
    int fWakeBlLevel = -1;
    IODisplayModeID fBootMode = 0, fCurMode = 0;
    IOIndex fBootDepth = 0, fCurDepth = 0;
    uint32_t fNativeW = 0, fNativeH = 0, fCurW = 0, fCurH = 0, fCurHz16 = 0;
    uint32_t fBootVTotalReg = 0, fBootVBlankReg = 0, fBootVSyncReg = 0;
    uint32_t fBootVrrCtl = 0, fBootVrrMax = 0, fBootVrrMin = 0, fBootVrrFlip = 0;
    uint16_t fBootVtot = 0, fCurVtot = 0, fCurVblankExt = 0, fHwVtot = 0;
    bool fMsaaIgnoreReady = false;
    IOLock *fRrLock = nullptr;
    uint32_t fLastSurf = 0; volatile uint64_t fLastActivityAbs = 0;
    uint64_t fIdleThreshAbs = 0, fHwSwitchAtSyn = 0;
    uint64_t fHzWinAbs = 0; uint32_t fHzWinCnt = 0; volatile int fLiveHz100 = 0;
    uint32_t fEdidT[13] = {};
    XifbMode fExtraModes[32] = {}; uint32_t fExtraCount = 0;
    IODetailedTimingInformationV2 fDT[24] = {}; uint32_t fDTCount = 0;
    bool xifbLookupMode(IODisplayModeID mode, uint32_t *w, uint32_t *h, uint32_t *hz16 = nullptr,
                        uint16_t *vtot = nullptr, uint16_t *vblankExt = nullptr) const {
        if (!fHiDpiOn) return false;
        const uint16_t bv = fBootVtot ? fBootVtot : 1632u;
        const uint16_t bext = (gVrrModes && fNativeW == 2560 && fNativeH == 1600 && (fHz16 >> 16) >= 160) ? 2856u : 0u;
        if (mode == fBootMode) {
            *w = fNativeW; *h = fNativeH;
            if (hz16) *hz16 = fHz16 ? fHz16 : (60u << 16);
            if (vtot) *vtot = bv;
            if (vblankExt) *vblankExt = bext;
            return true;
        }
        for (uint32_t i = 0; i < fExtraCount; i++) {
            if (fExtraModes[i].id == mode) {
                *w = fExtraModes[i].w; *h = fExtraModes[i].h;
                if (hz16) *hz16 = fExtraModes[i].hz16;
                if (vtot) *vtot = fExtraModes[i].vtot;
                if (vblankExt) *vblankExt = fExtraModes[i].vblankExt;
                return true;
            }
        }
        if (mode >= fBootMode + 100 && mode < fBootMode + 100 + (IODisplayModeID)fDTCount) {
            const IODetailedTimingInformationV2 &d = fDT[mode - (fBootMode + 100)];
            *w = d.horizontalScaled ? d.horizontalScaled : d.horizontalActive;
            *h = d.verticalScaled ? d.verticalScaled : d.verticalActive;
            if (hz16) *hz16 = fHz16 ? fHz16 : (60u << 16);
            if (vtot) *vtot = bv;
            if (vblankExt) *vblankExt = 0;
            return true;
        }
        return false;
    }
    void xifbPublishScalerProps() {
        IODisplayScalerInformation si; bzero(&si, sizeof(si));
        si.scalerFeatures = kIOScaleCanUpSamplePixels | kIOScaleCanDownSamplePixels;
        si.maxHorizontalPixels = 3840;
        si.maxVerticalPixels = 2400;
        if (OSData *d = OSData::withBytes(&si, sizeof(si))) { setProperty(kIOFBScalerInfoKey, d); d->release(); }

        IODisplayTimingRangeV1 tr; bzero(&tr, sizeof(tr));
        tr.version = kIOTimingRangeV1;
        tr.minPixelClock = 25000000ULL; tr.maxPixelClock = 1200000000ULL; tr.maxPixelError = 1000000;
        tr.supportedSyncFlags = 0xffffffffu; tr.supportedSignalLevels = 0xffffffffu; tr.supportedSignalConfigs = 0xffffffffu;
        tr.minFrameRate = 49; tr.maxFrameRate = 240; tr.minLineRate = 15000; tr.maxLineRate = 400000;
        tr.maxHorizontalTotal = 8192; tr.maxVerticalTotal = 4608;
        tr.charSizeHorizontalActive = tr.charSizeHorizontalBlanking = tr.charSizeHorizontalSyncOffset = tr.charSizeHorizontalSyncPulse = 1;
        tr.charSizeVerticalActive = tr.charSizeVerticalBlanking = tr.charSizeVerticalSyncOffset = tr.charSizeVerticalSyncPulse = 1;
        tr.charSizeHorizontalBorderLeft = tr.charSizeHorizontalBorderRight = tr.charSizeVerticalBorderTop = tr.charSizeVerticalBorderBottom = 1;
        tr.charSizeHorizontalTotal = tr.charSizeVerticalTotal = 1;
        tr.minHorizontalActiveClocks = 640; tr.maxHorizontalActiveClocks = 3840;
        tr.minHorizontalBlankingClocks = 16; tr.maxHorizontalBlankingClocks = 2048;
        tr.minHorizontalSyncOffsetClocks = 1; tr.maxHorizontalSyncOffsetClocks = 1024;
        tr.minHorizontalPulseWidthClocks = 1; tr.maxHorizontalPulseWidthClocks = 1024;
        tr.minVerticalActiveClocks = 480; tr.maxVerticalActiveClocks = 2400;
        tr.minVerticalBlankingClocks = 1; tr.maxVerticalBlankingClocks = 4096;
        tr.minVerticalSyncOffsetClocks = 1; tr.maxVerticalSyncOffsetClocks = 4096;
        tr.minVerticalPulseWidthClocks = 1; tr.maxVerticalPulseWidthClocks = 512;
        tr.maxNumLinks = 1;
        if (OSData *d = OSData::withBytes(&tr, sizeof(tr))) { setProperty(kIOFBTimingRangeKey, d); d->release(); }
    }
    void xifbPopulateExtraModes() {
        fExtraCount = 0;
        if (fNativeW == 2560 && fNativeH == 1600) {
            const bool multiRr = (fHz16 >> 16) >= 160;
            const uint16_t bv = fBootVtot ? fBootVtot : 1632u;
            const uint32_t hiHz = fHz16 ? fHz16 : (165u << 16);
            const uint16_t pmExt = (multiRr && gVrrModes) ? (uint16_t)(4488u - bv) : 0u;
            static const uint32_t kSizes[][2] = {
                {2880, 1800}, {3200, 2000}, {3360, 2100}, {3840, 2400}, {2304, 1440}, {2048, 1280}
            };
            IODisplayModeID nextId = fBootMode + 1;
            if (multiRr) {
                fExtraModes[fExtraCount++] = { nextId++, 2560, 1600, 120u << 16, 2244u, 0u };
                fExtraModes[fExtraCount++] = { nextId++, 2560, 1600,  60u << 16, 4488u, 0u };
            }
            for (unsigned i = 0; i < 6 && fExtraCount + 3 <= 32; i++) {
                fExtraModes[fExtraCount++] = { nextId++, kSizes[i][0], kSizes[i][1], hiHz, bv, pmExt };
                if (multiRr) {
                    fExtraModes[fExtraCount++] = { nextId++, kSizes[i][0], kSizes[i][1], 120u << 16, 2244u, 0u };
                    fExtraModes[fExtraCount++] = { nextId++, kSizes[i][0], kSizes[i][1],  60u << 16, 4488u, 0u };
                }
            }
        }
    }
    void xifbFillTimingForVtot(IODetailedTimingInformationV2 *d, uint32_t vtot, uint16_t vblankExt) const {
        bzero(d, sizeof(*d));
        if (fHasEdidT) {
            d->pixelClock = (UInt64)fEdidT[1];
            d->horizontalActive = fEdidT[2];
            d->horizontalBlanking = fEdidT[5] - fEdidT[2];
            d->horizontalSyncOffset = fEdidT[3] - fEdidT[2];
            d->horizontalSyncPulseWidth = fEdidT[4] - fEdidT[3];
            d->verticalActive = fEdidT[6];
            d->verticalSyncPulseWidth = fEdidT[8] - fEdidT[7];
        } else {
            d->pixelClock = 743210000ULL;
            d->horizontalActive = fNativeW ? fNativeW : 2560;
            d->horizontalBlanking = 200;
            d->horizontalSyncOffset = 8;
            d->horizontalSyncPulseWidth = 32;
            d->verticalActive = fNativeH ? fNativeH : 1600;
            d->verticalSyncPulseWidth = 8;
        }
        const uint32_t vsw = d->verticalSyncPulseWidth ? d->verticalSyncPulseWidth : 8u;
        const uint32_t vbp = (fHasEdidT && fEdidT[9] > fEdidT[8]) ? (fEdidT[9] - fEdidT[8]) : 16u;
        if (vtot <= d->verticalActive + vsw + vbp) vtot = fBootVtot ? fBootVtot : (d->verticalActive + 32u);
        d->verticalBlanking = vtot - d->verticalActive;
        d->verticalSyncOffset = vtot - d->verticalActive - vsw - vbp;
        d->verticalSyncPulseWidth = vsw;
        d->verticalBlankingExtension = vblankExt;
        d->minPixelClock = d->pixelClock;
        d->maxPixelClock = d->pixelClock;
        d->numLinks = 1;
    }
    void xifbFillNativeTiming(IODetailedTimingInformationV2 *d) const {
        xifbFillTimingForVtot(d, fBootVtot ? fBootVtot : 1632u, 0u);
    }
    IOMemoryMap *fMmio = nullptr; volatile uint32_t *fR = nullptr;
    static constexpr unsigned kCurPages = XIFB_CUR_DIM * XIFB_CUR_DIM * 4 / 4096;
    IOBufferMemoryDescriptor *fCurMem[3] = {}; IOMemoryMap *fCurMap[3] = {}; uint32_t *fCurKva[3] = {};
    uint32_t *fCurSrc = nullptr, *fCurStage = nullptr, *fCurDecode = nullptr;
    uint32_t fCurSrcW = 0, fCurSrcH = 0; IOLock *fCurImgLock = nullptr;
    uint32_t fCurSlotRows[3] = { XIFB_CUR_DIM, XIFB_CUR_DIM, XIFB_CUR_DIM };
    uint32_t fCurOkCnt = 0, fCurDecCnt = 0, fCurLastW = 0, fCurLastH = 0, fCurMaxW = 0, fCurMaxH = 0;
    bool fPanelBlank = false; uint32_t fSavedPlaneCtl = 0; int fSavedBlLevel = -1; IOLock *fBlankLock = nullptr;
    uint64_t fCurPte[3][kCurPages] = {};
    uint32_t fCurActiveSlot = 0, fCurScanSlot = 0, fCurArmedFrame = 0;
    uint8_t fCurSlotCount = 1;
    bool fCurDirty = false;
    uint32_t fCurCommitFrame = 0, fCurCommitCnt = 0, fCurStateCnt = 0, fVblDsl = 0;
    IOSimpleLock *fCurLock = nullptr; bool fCurReady = false, fCurDdb = false, fCurOn = false;
    bool fCurWanted = false, fCurOffSaid = false; uint64_t fCurOffAt = 0; uint32_t fCurWhy = 1;   // <lab> memori kursor siap; PLANE_SURF terakhir yang dicatat saat menunggu
    uint32_t rd(uint32_t o) { return fR[o / 4]; }
    void wr(uint32_t o, uint32_t v) { fR[o / 4] = v; }
    static uint32_t curGgttFor(uint32_t slot) { return slot == 2 ? XIFB_CUR_GGTT_ALT2 : (slot == 1 ? XIFB_CUR_GGTT_ALT : XIFB_CUR_GGTT); }
    uint32_t curBase() const { return curGgttFor(fCurActiveSlot); }
    static inline void curFlushRange(const volatile void *p, size_t n) {
        for (uintptr_t a = (uintptr_t)p & ~63ull, e = (uintptr_t)p + n; a < e; a += 64)
            __asm__ __volatile__("clflushopt (%0)" :: "r"(a) : "memory");
        __asm__ __volatile__("mfence" ::: "memory");
    }
    void waitFrame() { uint32_t a = rd(0x70040); for (int i = 0; i < 50 && rd(0x70040) == a; i++) IODelay(500); }
    // our PTEs, rewritten when anything else changed them; PAT index 2 (uncached) like i915 gives scanout on MTL
    void curPtes(uint32_t slot, bool force = false) {
        const uint32_t ggtt = curGgttFor(slot);
        volatile uint64_t *g = (volatile uint64_t *)((volatile uint8_t *)fR + XIFB_GSM) + (ggtt >> 12);
        bool chg = force;
        for (unsigned i = 0; i < kCurPages; i++) if (force || g[i] != fCurPte[slot][i]) { g[i] = fCurPte[slot][i]; chg = true; }
        if (chg) { wr(0x101008, 1); (void)rd(0x101008); wr(0xcee8, 1); }
    }
    bool allocCurSlot(unsigned slot, size_t bytes) {
        fCurMem[slot] = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, kIODirectionInOut, bytes, 0x7ffffff000ull);
        if (!fCurMem[slot] || fCurMem[slot]->prepare() != kIOReturnSuccess) return false;
        fCurMap[slot] = fCurMem[slot]->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapWriteCombineCache);
        if (!fCurMap[slot]) return false;
        fCurKva[slot] = (uint32_t *)fCurMap[slot]->getVirtualAddress();
        for (unsigned i = 0; i < kCurPages; i++) {
            IOByteCount len = 0; addr64_t pa = fCurMem[slot]->getPhysicalSegment((IOByteCount)i * 4096, &len, kIOMemoryMapperNone);
            if (!pa || (pa & 0xfff)) { fCurKva[slot] = nullptr; return false; }
            fCurPte[slot][i] = pa | 1 | (1ull << 53);
        }
        bzero(fCurKva[slot], bytes); curFlushRange(fCurKva[slot], bytes);
        return true;
    }
    // <lab> Dipecah dua. curAlloc(): memori dan PTE kursor, sekali di start(). curArm(): hanya membaca register, boleh
    // diulang kapan saja. Zenbook UX3405MA: framebuffer GOP (0xfec00000 + 20,7 MB = 0xfffc7000) menimpa 64 halaman
    // kursor di 0xfffa0000, jadi curArm() baru lolos setelah XgFbMove memindahkan permukaan. IOFramebuffer menentukan
    // haveHWCursor SEKALI di open() (getAttribute) dan format kursor sekali di postOpen() (setCursorImage uji), jadi
    // driver harus mengaku mampu sejak boot (fCurWanted) dan menolak tiap gambar sampai curArm() lolos; gambar yang
    // ditolak digambar IOFramebuffer sebagai kursor software, seperti kursor yang terlalu besar.
    bool curAlloc() {
        int off = 0;
        if (PE_parse_boot_argn("-xeintelfbnohwc", &off, sizeof off) || !fR) return false;
        const size_t bytes = XIFB_CUR_DIM * XIFB_CUR_DIM * 4;
        const size_t srcBytes = XIFB_CUR_SRC_DIM * XIFB_CUR_SRC_DIM * 4;
        if (!allocCurSlot(0, bytes)) { XIFBLOG("hw cursor off: no slot 0 memory/mapping"); return false; }
        if (!allocCurSlot(1, bytes)) { XIFBLOG("hw cursor: alt slot 1 unavailable"); }
        if (!allocCurSlot(2, bytes)) { XIFBLOG("hw cursor: alt slot 2 unavailable"); }
        fCurSrc = (uint32_t *)IOMalloc(srcBytes);
        fCurStage = (uint32_t *)IOMalloc(bytes);
        fCurDecode = (uint32_t *)IOMalloc(srcBytes);
        if (!fCurSrc || !fCurStage || !fCurDecode) { XIFBLOG("hw cursor off: no source/staging buffer"); return false; }
        bzero(fCurSrc, srcBytes);
        bzero(fCurStage, bytes);
        bzero(fCurDecode, srcBytes);
        fCurImgLock = IOLockAlloc();
        fCurLock = IOSimpleLockAlloc();
        return fCurImgLock != nullptr && fCurLock != nullptr;
    }
    // Same checks as upstream 0.10's curSetup(): the firmware framebuffer (PLANE_SURF for PLANE_STRIDE x height) must end at
    // or below our 64 pages, linear, cursor plane idle, plane 1 holding all 2048 DBUF blocks.
    bool curArm(bool offLine = false) {
        if (fCurReady) return true;
        if (!fCurWanted) return false;
        const uint32_t surf = rd(XIFB_P1_SURF), pctl = rd(XIFB_P1_CTL);
        const uint64_t fbBytes = ((uint64_t)(rd(XIFB_P1_STRIDE) & 0x7ffu) * 64u) * (((rd(XIFB_P1_SIZE) >> 16) & 0xffffu) + 1u);
        const uint64_t fbEnd = (uint64_t)surf + ((fbBytes + 0xfffu) & ~0xfffull);
        const bool tiled = (pctl & (7u << 10)) != 0;
        const bool overlap = !fbBytes || fbEnd > XIFB_CUR_GGTT;
        if (gCurTest || rd(XIFB_CUR_CTL) || !surf || (surf & 0xfffu) || tiled || overlap || rd(XIFB_P1_BUF) != 0x07ff0000u) {
            // the old text, for the case where it stays off (upstream's changelog quotes it): once, 60 s after start()
            if (offLine) XIFBLOG("hw cursor off: display not as the GOP left it (cur %08x surf %08x end %llx buf %08x ctl %08x)%s",
                                 rd(XIFB_CUR_CTL), surf, (unsigned long long)fbEnd, rd(XIFB_P1_BUF), pctl, gCurTest ? " [curtest]" : "");
            else if (surf != fCurWhy) { fCurWhy = surf;   // satu baris per nilai PLANE_SURF
                XIFBLOG("hw cursor waiting: display not as needed (cur %08x surf %08x end %llx buf %08x ctl %08x)", rd(XIFB_CUR_CTL),
                        surf, (unsigned long long)fbEnd, rd(XIFB_P1_BUF), pctl); }
            return false;
        }
        const uint64_t altStart = XIFB_CUR_GGTT_ALT, altEnd = altStart + (uint64_t)XIFB_CUR_DIM * XIFB_CUR_DIM * 4ull;
        const uint64_t alt2Start = XIFB_CUR_GGTT_ALT2, alt2End = alt2Start + (uint64_t)XIFB_CUR_DIM * XIFB_CUR_DIM * 4ull;
        const bool ok1 = (fCurKva[1] != nullptr) && ((uint64_t)surf >= altEnd || fbEnd <= altStart);
        const bool ok2 = ok1 && (fCurKva[2] != nullptr) && ((uint64_t)surf >= alt2End || fbEnd <= alt2Start);
        fCurSlotCount = ok2 ? 3 : (ok1 ? 2 : 1);
        fCurReady = true;
        XIFBLOG("hw cursor ready: %ux%u ARGB at GGTT %08x (%u slots), firmware framebuffer %08x-%llx", XIFB_CUR_DIM, XIFB_CUR_DIM,
                XIFB_CUR_GGTT, (unsigned)fCurSlotCount, surf, (unsigned long long)fbEnd);
        return true;
    }
    // the GOP gave plane 1 all 2048 DBUF blocks; the cursor takes the last 32 (i915's single-pipe cursor share)
    void curDdb() {
        if (fCurDdb) return;
        wr(XIFB_P1_BUF, 0x07df0000u); wr(XIFB_P1_SURF, rd(XIFB_P1_SURF)); waitFrame(); waitFrame();
        wr(XIFB_CUR_BUF, 0x07ff07e0u);
        wr(XIFB_CUR_WM0, (1u << 31) | (3u << 14) | 8u);
        wr(XIFB_CUR_SAGV, (1u << 31) | (6u << 14) | 16u);
        fCurDdb = true;
    }
    void curRegs(SInt32 x, SInt32 y, bool on) {
        if (fPanelBlank || fInSystemSleep || fMuxParked) on = false;
        if (fHiDpiOn && fCurW && fCurH && (fCurW != fNativeW || fCurH != fNativeH)) {
            const int64_t xn = (int64_t)x * (int64_t)fNativeW;
            const int64_t yn = (int64_t)y * (int64_t)fNativeH;
            x = (SInt32)(xn >= 0 ? (xn + (int64_t)fCurW / 2) / (int64_t)fCurW : -((-xn + (int64_t)fCurW / 2) / (int64_t)fCurW));
            y = (SInt32)(yn >= 0 ? (yn + (int64_t)fCurH / 2) / (int64_t)fCurH : -((-yn + (int64_t)fCurH / 2) / (int64_t)fCurH));
        }
        uint32_t pos = (x < 0 ? (1u << 15) | (uint32_t)(-x & 0xfff) : (uint32_t)(x & 0xfff)) |
                       (y < 0 ? (1u << 31) | ((uint32_t)(-y & 0xfff) << 16) : ((uint32_t)(y & 0xfff) << 16));
        wr(XIFB_CUR_CTL, on ? 0x23u : 0);
        wr(XIFB_CUR_POS, pos);
        wr(XIFB_CUR_BASE, curBase());
    }
    void curEvadeUnsafeScanline() {
        const uint32_t va = fNativeH ? fNativeH : 1600u;
        const uint32_t vtot = fHwVtot ? fHwVtot : (fBootVtot ? fBootVtot : 1632u);
        for (int i = 0; i < 60; i++) {
            const uint32_t dsl = rd(0x70000) & 0x1fffu;
            const bool nearVblank = (dsl + 40u >= va && dsl <= va + 8u);
            const bool nearVmax = (vtot > 64u && dsl + 64u >= vtot);
            if (!nearVblank && !nearVmax) break;
            IODelay(10);
        }
    }
    void curCommitLocked() {
        if (!fCurDdb || !fCurReady) return;
        curPtes(fCurActiveSlot);
        curEvadeUnsafeScanline();
        curRegs(fCurX, fCurY, fCurVis && fCurImg);
        fCurDirty = false;
        fCurCommitFrame = rd(0x70040);
        fCurCommitCnt++;
    }
    uint32_t curPickNextSlot() {
        const uint32_t liveBase = fR ? (rd(XIFB_CUR_SURFLIVE) & ~0xfffu) : 0u;
        if (fCurSlotCount >= 3) {
            for (uint32_t s = 0; s < 3; s++) {
                if (s != fCurActiveSlot && curGgttFor(s) != liveBase) return s;
            }
        }
        return (fCurSlotCount >= 2 && fCurKva[1]) ? (fCurActiveSlot ^ 1u) : 0u;
    }
    uint32_t curUploadLocked(uint32_t *outW = nullptr, uint32_t *outH = nullptr) {
        const uint32_t nextSlot = curPickNextSlot();
        uint32_t *kva = fCurKva[nextSlot];
        if (!kva || !fCurSrc || !fCurSrcW || !fCurSrcH) return fCurActiveSlot;
        const size_t bytes = XIFB_CUR_DIM * XIFB_CUR_DIM * 4;
        uint32_t *dst = fCurStage ? fCurStage : kva;
        const uint32_t sw = fCurSrcW, sh = fCurSrcH;
        const uint32_t cw = fCurW, ch = fCurH, nw = fNativeW, nh = fNativeH;
        const bool hiScale = (gCurScale != 0) && fHiDpiOn && cw && ch && nw && nh && (cw != nw || ch != nh);
        uint32_t dstW = hiScale ? (uint32_t)(((uint64_t)sw * nw + (cw / 2)) / cw) : sw;
        uint32_t dstH = hiScale ? (uint32_t)(((uint64_t)sh * nh + (ch / 2)) / ch) : sh;
        if (dstW < 1) dstW = 1;
        if (dstH < 1) dstH = 1;
        if (dstW > XIFB_CUR_DIM || dstH > XIFB_CUR_DIM) {
            if (dstW >= dstH) {
                dstH = (uint32_t)(((uint64_t)dstH * XIFB_CUR_DIM + dstW / 2u) / dstW);
                dstW = XIFB_CUR_DIM;
            } else {
                dstW = (uint32_t)(((uint64_t)dstW * XIFB_CUR_DIM + dstH / 2u) / dstH);
                dstH = XIFB_CUR_DIM;
            }
            if (dstW < 1) dstW = 1;
            if (dstH < 1) dstH = 1;
        }
        const uint32_t dirtyRows = dstH > fCurSlotRows[nextSlot] ? dstH : fCurSlotRows[nextSlot];
        const size_t copyBytes = (size_t)(dirtyRows <= XIFB_CUR_DIM ? dirtyRows : XIFB_CUR_DIM) * XIFB_CUR_DIM * 4u;
        bzero(dst, copyBytes);
        if (dstW == sw && dstH == sh) {
            for (unsigned y = 0; y < sh; y++)
                bcopy(&fCurSrc[y * XIFB_CUR_SRC_DIM], &dst[y * XIFB_CUR_DIM], sw * sizeof(uint32_t));
            if (dst != kva) bcopy(dst, kva, copyBytes);
            fCurSlotRows[nextSlot] = dstH;
            curFlushRange(kva, copyBytes);
            if (outW) *outW = sw;
            if (outH) *outH = sh;
            return nextSlot;
        }
        const bool downscale = (sw >= dstW || sh >= dstH);
        const uint64_t maxSx = (uint64_t)sw * 256u, maxSy = (uint64_t)sh * 256u;
        for (uint32_t dy = 0; dy < dstH; dy++) {
            for (uint32_t dx = 0; dx < dstW; dx++) {
                uint32_t a = 0, r = 0, g = 0, b = 0;
                if (downscale) {
                    uint64_t sx0 = ((uint64_t)dx * sw * 256u) / dstW;
                    uint64_t sx1 = ((uint64_t)(dx + 1u) * sw * 256u) / dstW;
                    uint64_t sy0 = ((uint64_t)dy * sh * 256u) / dstH;
                    uint64_t sy1 = ((uint64_t)(dy + 1u) * sh * 256u) / dstH;
                    if (sx0 >= maxSx) sx0 = maxSx - 1u;
                    if (sx1 > maxSx) sx1 = maxSx;
                    if (sx1 <= sx0) sx1 = sx0 + 1u;
                    if (sy0 >= maxSy) sy0 = maxSy - 1u;
                    if (sy1 > maxSy) sy1 = maxSy;
                    if (sy1 <= sy0) sy1 = sy0 + 1u;
                    uint32_t ix0 = (uint32_t)(sx0 >> 8), ix1 = (uint32_t)((sx1 - 1u) >> 8);
                    uint32_t iy0 = (uint32_t)(sy0 >> 8), iy1 = (uint32_t)((sy1 - 1u) >> 8);
                    if (ix1 >= sw) ix1 = sw - 1u;
                    if (iy1 >= sh) iy1 = sh - 1u;
                    uint64_t sumA = 0, sumR = 0, sumG = 0, sumB = 0, sumW = 0;
                    for (uint32_t iy = iy0; iy <= iy1; iy++) {
                        uint64_t yTop = (uint64_t)iy * 256u, yBot = yTop + 256u;
                        uint64_t wy = (yBot < sy1 ? yBot : sy1) - (yTop > sy0 ? yTop : sy0);
                        for (uint32_t ix = ix0; ix <= ix1; ix++) {
                            uint64_t xL = (uint64_t)ix * 256u, xR = xL + 256u;
                            uint64_t wx = (xR < sx1 ? xR : sx1) - (xL > sx0 ? xL : sx0);
                            uint64_t w = wx * wy;
                            uint32_t p = fCurSrc[iy * XIFB_CUR_SRC_DIM + ix];
                            sumA += ((p >> 24) & 0xffu) * w;
                            sumR += ((p >> 16) & 0xffu) * w;
                            sumG += ((p >> 8) & 0xffu) * w;
                            sumB += (p & 0xffu) * w;
                            sumW += w;
                        }
                    }
                    if (sumW) {
                        a = (uint32_t)((sumA + sumW / 2u) / sumW);
                        r = (uint32_t)((sumR + sumW / 2u) / sumW);
                        g = (uint32_t)((sumG + sumW / 2u) / sumW);
                        b = (uint32_t)((sumB + sumW / 2u) / sumW);
                    }
                } else {
                    uint64_t fx = dstW > 1u ? ((uint64_t)dx * (sw - 1u) * 256u) / (dstW - 1u) : 0;
                    uint64_t fy = dstH > 1u ? ((uint64_t)dy * (sh - 1u) * 256u) / (dstH - 1u) : 0;
                    uint32_t ix0 = (uint32_t)(fx >> 8), iy0 = (uint32_t)(fy >> 8);
                    uint32_t ix1 = (ix0 + 1u < sw) ? ix0 + 1u : ix0;
                    uint32_t iy1 = (iy0 + 1u < sh) ? iy0 + 1u : iy0;
                    uint32_t wx1 = (uint32_t)(fx & 0xffu), wx0 = 256u - wx1;
                    uint32_t wy1 = (uint32_t)(fy & 0xffu), wy0 = 256u - wy1;
                    uint32_t p00 = fCurSrc[iy0 * XIFB_CUR_SRC_DIM + ix0], p10 = fCurSrc[iy0 * XIFB_CUR_SRC_DIM + ix1];
                    uint32_t p01 = fCurSrc[iy1 * XIFB_CUR_SRC_DIM + ix0], p11 = fCurSrc[iy1 * XIFB_CUR_SRC_DIM + ix1];
                    uint32_t w00 = wx0 * wy0, w10 = wx1 * wy0, w01 = wx0 * wy1, w11 = wx1 * wy1;
                    a = (((p00 >> 24) & 0xffu) * w00 + ((p10 >> 24) & 0xffu) * w10 + ((p01 >> 24) & 0xffu) * w01 + ((p11 >> 24) & 0xffu) * w11 + 32768u) >> 16;
                    r = (((p00 >> 16) & 0xffu) * w00 + ((p10 >> 16) & 0xffu) * w10 + ((p01 >> 16) & 0xffu) * w01 + ((p11 >> 16) & 0xffu) * w11 + 32768u) >> 16;
                    g = (((p00 >> 8)  & 0xffu) * w00 + ((p10 >> 8)  & 0xffu) * w10 + ((p01 >> 8)  & 0xffu) * w01 + ((p11 >> 8)  & 0xffu) * w11 + 32768u) >> 16;
                    b = ((p00 & 0xffu) * w00 + (p10 & 0xffu) * w10 + (p01 & 0xffu) * w01 + (p11 & 0xffu) * w11 + 32768u) >> 16;
                }
                if (a > 255u) a = 255u;
                if (r > a) r = a;
                if (g > a) g = a;
                if (b > a) b = a;
                dst[dy * XIFB_CUR_DIM + dx] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        if (dst != kva) bcopy(dst, kva, copyBytes <= bytes ? copyBytes : bytes);
        fCurSlotRows[nextSlot] = dstH;
        curFlushRange(kva, copyBytes <= bytes ? copyBytes : bytes);
        if (outW) *outW = dstW;
        if (outH) *outH = dstH;
        return nextSlot;
    }
    SInt32 fCurX = 0, fCurY = 0; bool fCurVis = false, fCurImg = false;
public:
    void curInfoInto(char *buf, size_t cap) {
        const uint32_t live = fR ? (rd(XIFB_CUR_SURFLIVE) & ~0xfffu) : 0u;
        const uint32_t base = fR ? (rd(XIFB_CUR_BASE) & ~0xfffu) : 0u;
        const uint32_t dsl = fR ? (rd(0x70000) & 0x1fffu) : 0u;
        snprintf(buf, cap, "slots=%u ok=%u dec=%u last=%ux%u max=%ux%u live=%08x base=%08x sync=%d dsl=%u vbl_dsl=%u commits=%u states=%u",
                 (unsigned)fCurSlotCount, fCurOkCnt, fCurDecCnt, fCurLastW, fCurLastH, fCurMaxW, fCurMaxH,
                 live, base, gCurSync, dsl, fVblDsl, fCurCommitCnt, fCurStateCnt);
    }
    void curReupload() {
        if (!fCurReady || !fCurImg || !fCurImgLock) return;
        IOLockLock(fCurImgLock);
        uint32_t dw = 0, dh = 0;
        const uint32_t nextSlot = curUploadLocked(&dw, &dh);
        const uint32_t sw = fCurSrcW, sh = fCurSrcH;
        IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
        fCurActiveSlot = nextSlot;
        fCurDirty = true;
        if (fCurDdb && (gCurSync == 0 || !fVblEnabled)) curCommitLocked();
        fCurArmedFrame = rd(0x70040);
        IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
        IOLockUnlock(fCurImgLock);
        static unsigned nr;
        if (++nr <= 16) XIFBLOG("hw cursor rescaled: %ux%u -> %ux%u (mode %ux%u, scale=%d, slot=%u)", sw, sh, dw, dh, fCurW, fCurH, gCurScale, nextSlot);
    }
    bool pciMmioAccessible(uint16_t *outVid = nullptr, uint16_t *outCmd = nullptr) {
        IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, getProvider());
        uint16_t vid = pci ? pci->configRead16(kIOPCIConfigVendorID) : 0;
        uint16_t cmd = pci ? pci->configRead16(kIOPCIConfigCommand) : 0;
        if (outVid) *outVid = vid;
        if (outCmd) *outCmd = cmd;
        return fR && vid != 0u && vid != 0xffffu && (cmd & kIOPCICommandMemorySpace);
    }
    void logDisplayRegs(const char *tag) {
        uint16_t vid = 0, cmd = 0;
        if (!pciMmioAccessible(&vid, &cmd)) {
            XIFBLOG("s3-diag[%s]: vid=0x%04x cmd=0x%04x (MMIO unavailable)", tag, vid, cmd);
            return;
        }
        XIFBLOG("s3-diag[%s]: vid=0x%04x cmd=0x%04x cdclk=%08x pwc=%08x tconf=%08x vtot=%08x pctl=%08x psurf=%08x dsl=%08x ppst=%08x",
                tag, vid, cmd, rd(0x46000), rd(0x45404), rd(0x70008), rd(0x6000c),
                rd(XIFB_P1_CTL), rd(XIFB_P1_SURF), rd(0x70000), rd(0xc7200));
    }
    void setMuxParkMode(int mode) {
        const bool wantParked = (mode != 0);
        const bool wantOffline = (mode == 1);
        const bool offlineChanged = (wantOffline != fMuxOffline);
        if (wantParked && !fMuxParked) {
            const int curBl = xifbBlGet();
            if (curBl > 0) fMuxSavedBl = curBl;
            fMuxParked = true;
            if (fCurLock && fR) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                wr(XIFB_CUR_CTL, 0);
                wr(XIFB_CUR_BASE, curBase());
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
        } else if (!wantParked && fMuxParked) {
            if (fR && pciMmioAccessible()) {
                fVblCount = rd(0x70040);
                fVblLastAbs = mach_absolute_time();
                fLastSurf = rd(XIFB_P1_SURF);
                fLastActivityAbs = fVblLastAbs;
                fHwVtot = fBootVtot;
                fMsaaIgnoreReady = false;
                if (fCurReady && fCurDdb &&
                    (rd(XIFB_CUR_BUF) != 0x07ff07e0u || !(rd(XIFB_CUR_WM0) & 0x80000000u))) {
                    fCurDdb = false;
                    curDdb();
                }
            }
            fMuxParked = false;
            if (fCurReady && fCurDdb && fCurLock && !fPanelBlank && fR && pciMmioAccessible()) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                curCommitLocked();
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
            if (gAuxMode == 1 && fR && pciMmioAccessible()) {
                uint8_t oui[9] = { 0x00, 0xaa, 0x01, 0, 0, 0, 0, 0, 0 };
                (void)xifbDpcd(true, 0x300, oui, 9);
                IOSleep(10);
                xifbEnableMsaaIgnoreOnce();
            }
            const int sv = (fMuxSavedBl > 0) ? fMuxSavedBl : xifbBlGet();
            if (sv > 0 && !fPanelBlank) (void)xifbBlSetRaw((uint32_t)sv);
        }
        fMuxOffline = wantOffline;
        gMuxParked = mode;
        if (offlineChanged) scheduleConnectInterrupt();
        XIFBLOG("mux-park: mode=%d (parked=%d offline=%d fireConnect=%d)",
                mode, fMuxParked ? 1 : 0, fMuxOffline ? 1 : 0, offlineChanged ? 1 : 0);
    }
    void setPanelBlank(bool blank) {
        if (!fR || fMuxParked) return;
        if (fAllowSleep && !pciMmioAccessible()) {
            XIFBLOG("setPanelBlank(%d) skipped: PCI MMIO unavailable", (int)blank);
            fPanelBlank = blank; gPanelBlank = blank ? 1 : 0;
            return;
        }
        if (fBlankLock) IOLockLock(fBlankLock);
        if (blank == fPanelBlank) { if (fBlankLock) IOLockUnlock(fBlankLock); return; }
        if (blank) {
            uint32_t ctl = rd(XIFB_P1_CTL);
            if (ctl & 0x80000000u) fSavedPlaneCtl = ctl;
            fSavedBlLevel = xifbBlGet();
            fPanelBlank = true; gPanelBlank = 1;
            if (fCurLock) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                wr(XIFB_CUR_CTL, 0); wr(XIFB_CUR_BASE, curBase());
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
            if (fSavedPlaneCtl & 0x80000000u) {
                wr(XIFB_P1_CTL, fSavedPlaneCtl & ~0x80000000u);
                wr(XIFB_P1_SURF, rd(XIFB_P1_SURF));
            }
            if (gAuxMode == 1) xifbAuxSetZero();
            else if (xifbBlFreq() && gBlRegs) gBlRegs[XIFB_BL_DUTY / 4] = 0;
            XIFBLOG("display sleep: OLED blanked (saved ctl %08x, bl %d)", fSavedPlaneCtl, fSavedBlLevel);
        } else {
            fPanelBlank = false; gPanelBlank = 0;
            if (fSavedPlaneCtl & 0x80000000u) {
                wr(XIFB_P1_CTL, fSavedPlaneCtl);
                wr(XIFB_P1_SURF, rd(XIFB_P1_SURF));
            }
            if (fCurReady && fCurDdb && fCurLock) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                curPtes(fCurActiveSlot); curRegs(fCurX, fCurY, fCurVis && fCurImg);
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
            if (fSavedBlLevel >= 0) { xifbBlSetRaw((uint32_t)fSavedBlLevel); fSavedBlLevel = -1; }
            XIFBLOG("display wake: OLED restored (ctl %08x)", fSavedPlaneCtl);
        }
        if (fBlankLock) IOLockUnlock(fBlankLock);
    }
    IOReturn getAttribute(IOSelect attr, uintptr_t *value) override {
        if (attr == kIOHardwareCursorAttribute) { if (value) *value = fCurWanted; return kIOReturnSuccess; }   // <lab> mampu sejak boot
        return IONDRVFramebuffer::getAttribute(attr, value);
    }
    IOReturn setCursorImage(void *img) override {
        if (!fCurWanted || !fCurDecode || !fCurImgLock) return IONDRVFramebuffer::setCursorImage(img);
        IOLockLock(fCurImgLock);
        uint32_t *st = fCurDecode;
        const size_t srcBytes = XIFB_CUR_SRC_DIM * XIFB_CUR_SRC_DIM * 4;
        bzero(st, srcBytes);
        IOHardwareCursorDescriptor d; bzero(&d, sizeof d);
        d.majorVersion = kHardwareCursorDescriptorMajorVersion; d.minorVersion = kHardwareCursorDescriptorMinorVersion;
        d.width = XIFB_CUR_SRC_DIM; d.height = XIFB_CUR_SRC_DIM; d.bitDepth = 32; d.supportedSpecialEncodings = kTransparentEncodedPixel;
        IOHardwareCursorInfo ci; bzero(&ci, sizeof ci);
        ci.majorVersion = kHardwareCursorInfoMajorVersion; ci.minorVersion = kHardwareCursorInfoMinorVersion;
        ci.hardwareCursorData = (UInt8 *)st;
        bool ok = convertCursorImage(img, &d, &ci) && ci.cursorWidth && ci.cursorHeight &&
                  ci.cursorWidth <= XIFB_CUR_SRC_DIM && ci.cursorHeight <= XIFB_CUR_SRC_DIM;
        if (ok && !curArm()) {
            if (!fCurOffSaid && fCurOffAt && mach_absolute_time() > fCurOffAt) { fCurOffSaid = true; curArm(true); }
            IOLockUnlock(fCurImgLock); return kIOReturnUnsupported;
        }
        if (!ok) {
            fCurDecCnt++;
            IOLockUnlock(fCurImgLock);
            static unsigned nd; if (++nd <= 8) XIFBLOG("hw cursor image %u: declined %ux%u", nd, (unsigned)ci.cursorWidth, (unsigned)ci.cursorHeight);
            return kIOReturnUnsupported;
        }
        if (!fCurDdb) {
            IOLockUnlock(fCurImgLock);
            curDdb();   // once: waits two frames, so here (thread context) and before taking locks
            IOLockLock(fCurImgLock);
        }
        // Re-convert only if another thread did not overwrite st? Safe since WindowServer serializes setCursorImage
        fCurOkCnt++;
        fCurLastW = (uint32_t)ci.cursorWidth; fCurLastH = (uint32_t)ci.cursorHeight;
        if (fCurLastW > fCurMaxW) fCurMaxW = fCurLastW;
        if (fCurLastH > fCurMaxH) fCurMaxH = fCurLastH;
        for (unsigned y = 0; y < ci.cursorHeight; y++)
            for (unsigned x = 0; x < ci.cursorWidth; x++) {
                uint32_t p = st[y * ci.cursorWidth + x], a = p >> 24;
                uint32_t r = (((p >> 16) & 255) * a + 127) / 255, g = (((p >> 8) & 255) * a + 127) / 255, b = ((p & 255) * a + 127) / 255;
                fCurSrc[y * XIFB_CUR_SRC_DIM + x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        fCurSrcW = (uint32_t)ci.cursorWidth; fCurSrcH = (uint32_t)ci.cursorHeight;
        uint32_t dw = 0, dh = 0;
        const uint32_t nextSlot = curUploadLocked(&dw, &dh);
        IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
        fCurActiveSlot = nextSlot;
        fCurImg = true;
        fCurDirty = true;
        if (fCurDdb && (gCurSync == 0 || !fVblEnabled)) curCommitLocked();
        fCurArmedFrame = rd(0x70040);
        IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
        IOLockUnlock(fCurImgLock);
        static unsigned n; if (++n <= 8) XIFBLOG("hw cursor image %u: ok %ux%u -> %ux%u (slot %u)", n, (unsigned)ci.cursorWidth, (unsigned)ci.cursorHeight, dw, dh, nextSlot);
        return kIOReturnSuccess;
    }
    IOReturn setCursorState(SInt32 x, SInt32 y, bool visible) override {
        if (!fCurReady) return IONDRVFramebuffer::setCursorState(x, y, visible);
        uint32_t hwVtot = fHwVtot ? fHwVtot : fBootVtot;
        bool wakeProMotion = (fCurVblankExt != 0 && hwVtot != fBootVtot && !fPanelBlank);
        fLastActivityAbs = mach_absolute_time();
        IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
        fCurX = x; fCurY = y; fCurVis = visible; fCurDirty = true; fCurStateCnt++;
        if (fCurDdb && (gCurSync == 0 || !fVblEnabled)) curCommitLocked();
        IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
        if (wakeProMotion && fVblCall) thread_call_enter(fVblCall);
        static unsigned n; if (++n <= 3) XIFBLOG("hw cursor state %u: %d,%d %s", n, (int)x, (int)y, visible ? "shown" : "hidden");
        return kIOReturnSuccess;
    }
    IOService *probe(IOService *provider, SInt32 *score) override {
        int off = 0;
        if (PE_parse_boot_argn("-xeintelfboff", &off, sizeof off)) { XIFBLOG("off by boot-arg"); return nullptr; }
        if (xifbGuardTripped()) { XIFBLOG("boot guard tripped (two starts without WindowServer): declining"); return nullptr; }
        return IONDRVFramebuffer::probe(provider, score);
    }
    bool start(IOService *provider) override {
        xifbGuardCount();
        // System Profiler names the GPU from the PCI device's "model"; without it About This Mac shows a bare "Display"
        if (!provider->getProperty("model")) {
            IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
            const char *model = xifbModelName(pci ? pci->configRead16(kIOPCIConfigDeviceID) : 0);
            if (OSData *m = OSData::withBytes(model, (unsigned)strlen(model) + 1)) { provider->setProperty("model", m); m->release(); }
        }
        // System Profiler shows VRAM,totalMB of an Intel PCI device as "VRAM (Dynamic, Max)", else the 15 MB GOP
        // framebuffer. Same size ANV gives its heap: 3/4 of RAM above 4 GB, half below. xeintelfbvram=<MB> overrides.
        if (!provider->getProperty("VRAM,totalMB")) {
            uint32_t mb = 0;
            if (!PE_parse_boot_argn("xeintelfbvram", &mb, sizeof mb)) {
                uint64_t ram = 0; size_t len = sizeof ram;
                if (!sysctlbyname("hw.memsize", &ram, &len, nullptr, 0) && ram)
                    mb = (uint32_t)((ram <= (4ull << 30) ? ram / 2 : ram / 4 * 3) >> 20);
            }
            if (mb) { provider->setProperty("VRAM,totalMB", (unsigned long long)mb, 32); XIFBLOG("VRAM,totalMB %u", mb); }
        }
        // the guard is for boots that hang: still running 120 s after start clears it. IOGraphics keeps the
        // WindowServer-active attribute and WindowServer's connection skips newUserClient here (N-282 to N-284)
        static thread_call_t tc;
        if (!tc) tc = thread_call_allocate([](thread_call_param_t, thread_call_param_t) { xifbGuardClear(); }, nullptr);
        if (tc) { uint64_t dl; clock_interval_to_deadline(120, kSecondScale, &dl); thread_call_enter_delayed(tc, dl); }
        if (IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider)) {
            int off = 0;
            if (!PE_parse_boot_argn("-xeintelfbnoedid", &off, sizeof off))
                if (IOMemoryMap *m = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0)) {
                    gRegs = (volatile uint32_t *)m->getVirtualAddress();
                    if (xifbReadEdid(fEdid, &fEdidLen))
                        XIFBLOG("EDID %d B, maker %02x%02x product %02x%02x, %ux%u mm", fEdidLen, fEdid[8], fEdid[9], fEdid[11],
                                fEdid[10], fEdid[21] * 10, fEdid[22] * 10);
                    else { fEdidLen = 0; XIFBLOG("EDID: AUX A read failed, the display stays unnamed"); }
                    uint32_t meas = xifbMeasureHz();
                    fHz16 = fEdidLen ? xifbSnapHz(fEdid, fEdidLen, meas) : meas;
                    XIFBLOG("refresh measured %u.%02u Hz, reported %u.%02u Hz", meas >> 16, ((meas & 0xffff) * 100) >> 16,
                            fHz16 >> 16, ((fHz16 & 0xffff) * 100) >> 16);
                    gRegs = nullptr; fMmio = m; fR = (volatile uint32_t *)m->getVirtualAddress();
                }
        }
        gCurTest = xifbCurTestLoad();
        if (gCurTest) XIFBLOG("hw cursor test: %s set, curArm() fails for this whole boot", XIFB_CURTEST_VAR);
        fCurWanted = curAlloc(); fCurReady = false; clock_interval_to_deadline(60, kSecondScale, &fCurOffAt);
        fBlankLock = IOLockAlloc();
        fRrLock = IOLockAlloc();
        if (!gAuxLock) gAuxLock = IOLockAlloc();
        if (fR && !gBlRegs) gBlRegs = fR;
        gXifbMain = this;
        {
            int no10 = 0, val10 = 1, novrr = 0;
            if (PE_parse_boot_argn("-xeintelfbno10bit", &no10, sizeof no10)) g10Bit = 0;
            else if (PE_parse_boot_argn("xeintelfb10bit", &val10, sizeof val10)) g10Bit = val10 ? 1 : 0;
            if (PE_parse_boot_argn("-xeintelfbnovrr", &novrr, sizeof novrr)) { gVrrModes = 0; gProMotion = 0; }
        }
        { static bool curReg; if (!curReg) { curReg = true; sysctl_register_oid(&sysctl__debug_xeintelfb_cursor_scale); sysctl_register_oid(&sysctl__debug_xeintelfb_blank); sysctl_register_oid(&sysctl__debug_xeintelfb_mux_park); sysctl_register_oid(&sysctl__debug_xeintelfb_10bit); sysctl_register_oid(&sysctl__debug_xeintelfb_promotion); sysctl_register_oid(&sysctl__debug_xeintelfb_idle_ms); sysctl_register_oid(&sysctl__debug_xeintelfb_rr_hw); sysctl_register_oid(&sysctl__debug_xeintelfb_vrr_modes); sysctl_register_oid(&sysctl__debug_xeintelfb_hw_hz); sysctl_register_oid(&sysctl__debug_xeintelfb_cur_info); sysctl_register_oid(&sysctl__debug_xeintelfb_cur_sync); } }
        if (fCurWanted) curArm();   // <lab> Legion: langsung siap; Zenbook: menunggu framebuffer dipindah
        if (fR && !xifbBlOff()) {   // <backlight>
            gBlRegs = fR;
            if (!xifbBlFreq()) xifbAuxProbe();   // <auxbl> OLED: brightness over DP AUX
            static bool reg; if (!reg) { reg = true; sysctl_register_oid(&sysctl__debug_xeintelfb_brightness); sysctl_register_oid(&sysctl__debug_xeintelfb_dpcd); sysctl_register_oid(&sysctl__debug_xeintelfb_brightness_restored); }
            { const int sv = xifbBlLoad(); if (sv >= 0 && xifbBlGet() >= 0 && xifbBlSetRaw((uint32_t)sv)) { gBlRestored = 1; XIFBLOG("backlight: level %d of %d restored from NVRAM", sv, XIFB_BL_MAX); } else XIFBLOG("backlight: no saved level (%d)", sv); }
            XIFBLOG("backlight: PWM %s, period %u, AUX mode %d, brightness %d of %d", xifbBlFreq() ? "on" : "OFF", xifbBlFreq(), gAuxMode, xifbBlGet(), XIFB_BL_MAX);
        }
        if (xifbBlGet() >= 0) xifbBlAttachHandler(this);   // <auxbl> before the display starts and searches under its framebuffer
        bool vram = OSDynamicCast(IOPCIDevice, provider) && xifbAddConsoleRange(provider);
        if (vram) {
            provider->setProperty("xegfx-intelfb-vram-ready", kOSBooleanTrue);
            int xe = 0, xeOff = 0, safe = 0, extOff = 0;
            char extMode[16] = {};
            if (PE_parse_boot_argn("xegfx", &xe, sizeof xe) && xe == 1 &&
                !PE_parse_boot_argn("-xegfxoff", &xeOff, sizeof xeOff) &&
                !PE_parse_boot_argn("-x", &safe, sizeof safe) &&
                !PE_parse_boot_argn("-xegfxextfboff", &extOff, sizeof extOff) &&
                PE_parse_boot_argn("xegfxextdp", extMode, sizeof extMode) &&
                strcmp(extMode, "desktop") == 0) {
                uint32_t waitedMs = 0;
                bool extStarted = false, extDone = false;
                for (uint32_t i = 0; i < 160; i++) {
                    extStarted = (provider->getProperty("xegfx-extfb-started") == kOSBooleanTrue);
                    extDone = (provider->getProperty("xegfx-extdp-done") == kOSBooleanTrue);
                    if (extStarted || extDone) break;
                    IOSleep(25);
                    waitedMs += 25;
                }
                XIFBLOG("extfb handoff: waited %u ms (started=%d done=%d)", waitedMs, extStarted ? 1 : 0, extDone ? 1 : 0);
            }
        }
        bool ok = IONDRVFramebuffer::start(provider);
        // the name is still the class name here; it becomes ".Display_boot" when the boot NDRV opens it
        XIFBLOG("IONDRVFramebuffer start %s, name %s", ok ? "ok" : "FAILED", getName());
        // a GPU's own framebuffer driver names its GPU and its slot; IONDRVFramebuffer does not, and XeGfxAGDC left
        // GFX0's framebuffer out without it (23:02 "has no IOFBDependentIndex number"). Only with the console here:
        // a framebuffer without it never comes online and must not be reported.
        if (ok && vram && !getProperty("IOFBDependentIndex")) {
            setProperty("IOFBDependentID", provider->getRegistryEntryID(), 64);
            setProperty("IOFBDependentIndex", 0ULL, 32);
            XIFBLOG("IOFBDependentID %#llx, IOFBDependentIndex 0", provider->getRegistryEntryID());
        }
        uint32_t t[13];
        if (ok && vram && fEdidLen && xifbEdidTiming(fEdid, fEdidLen, t)) {
            bcopy(t, fEdidT, sizeof(t)); fHasEdidT = true;
            if (!getProperty("NVRMTiming")) {
                if (OSData *d = OSData::withBytes(t, sizeof t)) {
                    setProperty("NVRMTiming", d); d->release();
                    XIFBLOG("NVRMTiming %ux%u, pixel clock %u Hz, totals %ux%u, %u.%03u Hz", t[2], t[6], t[1], t[5], t[9], t[10] / 1000, t[10] % 1000);
                }
            }
        }
        if (ok && vram) {
            PE_Video cv; bzero(&cv, sizeof(cv));
            if (IOService::getPlatform()->getConsoleInfo(&cv) == kIOReturnSuccess && cv.v_width && cv.v_height) {
                fNativeW = (uint32_t)cv.v_width;
                fNativeH = (uint32_t)cv.v_height;
            }
            if ((!fNativeW || !fNativeH) && fR) {
                uint32_t sz = rd(XIFB_P1_SIZE);
                uint32_t pw = (sz & 0xffffu) + 1u, ph = ((sz >> 16) & 0xffffu) + 1u;
                if (pw >= 640 && ph >= 480) { fNativeW = pw; fNativeH = ph; }
            }
            fBootMode = 100; fBootDepth = 0;
            IOPixelInformation bootPi; bzero(&bootPi, sizeof(bootPi));
            if (IONDRVFramebuffer::getCurrentDisplayMode(&fBootMode, &fBootDepth) == kIOReturnSuccess &&
                IONDRVFramebuffer::getPixelInformation(fBootMode, fBootDepth, kIOFBSystemAperture, &bootPi) == kIOReturnSuccess &&
                bootPi.activeWidth && bootPi.activeHeight) {
                fNativeW = bootPi.activeWidth; fNativeH = bootPi.activeHeight;
            }
            fCurMode = fBootMode; fCurDepth = fBootDepth; fCurW = fNativeW; fCurH = fNativeH;
            fCurHz16 = fHz16 ? fHz16 : (60u << 16);
            if (fR) {
                fBootVTotalReg = rd(0x6000c); fBootVBlankReg = rd(0x60010); fBootVSyncReg = rd(0x60014);
                fBootVrrCtl = rd(0x60420); fBootVrrMax = rd(0x60424); fBootVrrMin = rd(0x60428); fBootVrrFlip = rd(0x60438);
                fBootVtot = fBootVTotalReg ? (uint16_t)(((fBootVTotalReg >> 16) & 0x1fffu) + 1u) : 1632u;
                fLastSurf = rd(XIFB_P1_SURF);
                XIFBLOG("LRR boot: VTot=%u VRR_CTL=%08x VMAX=%08x VMIN=%08x FLIP=%08x",
                        fBootVtot, fBootVrrCtl, fBootVrrMax, fBootVrrMin, fBootVrrFlip);
            } else {
                fBootVtot = 1632u;
            }
            fCurVtot = fBootVtot; fHwVtot = fBootVtot;
            fCurVblankExt = (gVrrModes && fNativeW == 2560 && fNativeH == 1600 && (fHz16 >> 16) >= 160) ? (uint16_t)(4488u - fBootVtot) : 0u;
            nanoseconds_to_absolutetime(500000000ull, &fIdleThreshAbs);
            fLastActivityAbs = mach_absolute_time();
            int nohidpi = 0;
            if (!PE_parse_boot_argn("-xeintelfbnohidpi", &nohidpi, sizeof nohidpi) && fNativeW && fNativeH) {
                fHiDpiOn = true;
                xifbPopulateExtraModes();
                xifbPublishScalerProps();
                setProperty("XeGfxHiDPI", "start");
                XIFBLOG("HiDPI scaler ready: native %ux%u (boot mode %d), %u extra modes", fNativeW, fNativeH, (int)fBootMode, fExtraCount);
            }
        }
        {
            int sleepArg = 0;
            if (ok && vram && !fPmNote &&
                PE_parse_boot_argn("xeintelfbsleep", &sleepArg, sizeof sleepArg) && sleepArg == 1) {
                fAllowSleep = true;
                fWakeCall = thread_call_allocate(wakeRestoreThunk, this);
                fPmNote = registerPrioritySleepWakeInterest(&XeGfxIntelFramebuffer::pmSleepWakeHandler, this, nullptr);
                XIFBLOG("s3-wake: sleep/wake notifier %p", fPmNote);
            }
        }
        return ok;
    }
    void stop(IOService *provider) override {
        if (fPmNote) { fPmNote->remove(); fPmNote = nullptr; }
        if (fWakeCall) {
            thread_call_cancel(fWakeCall);
            thread_call_free(fWakeCall);
            fWakeCall = nullptr;
        }
        if (fConnectCall) {
            thread_call_cancel(fConnectCall);
            thread_call_free(fConnectCall);
            fConnectCall = nullptr;
        }
        IONDRVFramebuffer::stop(provider);
    }
    static void wakeRestoreThunk(thread_call_param_t me, thread_call_param_t) {
        ((XeGfxIntelFramebuffer *)me)->wakeRestoreWork();
    }
    void wakeRestoreWork() {
        if (fMuxParked) {
            fInSystemSleep = false;
            XIFBLOG("s3-wake: skipped (mux parked)");
            return;
        }
        int lvl = -1;
        if (pciMmioAccessible() && (rd(0x70008) & 0x80000000u)) {
            if (fCurReady && fCurDdb &&
                (rd(XIFB_CUR_BUF) != 0x07ff07e0u || !(rd(XIFB_CUR_WM0) & 0x80000000u))) {
                fCurDdb = false;
                curDdb();
            }
            if (fCurReady && fCurDdb && fCurLock) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                const uint32_t sc = fCurSlotCount <= 3u ? fCurSlotCount : 3u;
                for (uint32_t s = 0; s < sc; s++) curPtes(s, true);
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
            if (gAuxMode == 1) {
                uint8_t oui[9] = { 0x00, 0xaa, 0x01, 0, 0, 0, 0, 0, 0 };
                (void)xifbDpcd(true, 0x300, oui, 9);
                IOSleep(30);
                fMsaaIgnoreReady = false;
                xifbEnableMsaaIgnoreOnce();
                lvl = fWakeBlLevel >= 0 ? fWakeBlLevel : (gAuxLevel >= 0 ? gAuxLevel : 512);
                (void)xifbBlSetRaw((uint32_t)lvl);
            }
            fVblCount = rd(0x70040);
            fVblLastAbs = mach_absolute_time();
            fHwSwitchAtSyn = fVblSynthetic;
            fLastSurf = rd(XIFB_P1_SURF);
            fLastActivityAbs = mach_absolute_time();
            fHwVtot = fBootVtot;
            fPanelBlank = false; gPanelBlank = 0;
            fInSystemSleep = false;
            if (fCurReady && fCurDdb && fCurLock) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                curCommitLocked();
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
            XIFBLOG("s3-wake: restored cursor DDB/PTEs + AUX backlight level=%d (cbuf=%08x cwm0=%08x pbuf=%08x tconf=%08x frm=%u surf=%08x)",
                    lvl, rd(XIFB_CUR_BUF), rd(XIFB_CUR_WM0), rd(XIFB_P1_BUF), rd(0x70008), rd(0x70040), rd(XIFB_P1_SURF));
        } else {
            XIFBLOG("s3-wake: Pipe A still off (tconf=%08x)", pciMmioAccessible() ? rd(0x70008) : 0u);
            fInSystemSleep = false;
        }
    }
    static IOReturn pmSleepWakeHandler(void *target, void *, UInt32 messageType, IOService *, void *, vm_size_t) {
        XeGfxIntelFramebuffer *me = (XeGfxIntelFramebuffer *)target;
        if (!me) return kIOReturnSuccess;
        if (messageType == kIOMessageSystemWillSleep) {
            me->fInSystemSleep = true;
            const int bl = xifbBlGet();
            if (bl >= 0) me->fWakeBlLevel = bl;
        } else if (messageType == kIOMessageSystemHasPoweredOn) {
            if (me->fWakeCall) {
                uint64_t dl = 0;
                clock_interval_to_deadline(250, kMillisecondScale, &dl);
                thread_call_enter_delayed(me->fWakeCall, dl);
            } else {
                me->fInSystemSleep = false;
            }
        }
        return kIOReturnSuccess;
    }
    IODeviceMemory *findVRAM() override {
        IODeviceMemory *m = IONDRVFramebuffer::findVRAM();
        static unsigned n; if (++n <= 2) XIFBLOG("findVRAM %u: %s", n, m ? "found" : "none");
        return m;
    }
    // <vbl> The panel's refresh as IOFramebuffer's VBL interrupt. The boot NDRV has none, so IOFramebuffer ran its 30 Hz
    // stand-in (IOFBWaitCursorPeriod 33333333) and WindowServer composited on that beat: 2026-11-03 16:3x, fps-gaps while a
    // window was dragged: 324 of 398 frame gaps 30-34 ms, 7 at 15-19 ms -- the desktop capped at 30 frames/s with the GPU,
    // the present path and WindowServer's waits all ruled out. Here a thread call follows pipe A's frame
    // counter (0x70040, the one xifbMeasureHz reads) and calls IOFramebuffer's handler when it advances; a counter that
    // stops (pipe off) is replaced by the measured period, so a registered handler is never left without a beat.
    // Boot-arg -xeintelfbnovbl keeps the boot NDRV's answer (no VBL).
    IOFBInterruptProc fVblProc = nullptr; OSObject *fVblTarget = nullptr; void *fVblRef = nullptr;
    volatile bool fVblEnabled = false, fVblStop = false; thread_call_t fVblCall = nullptr;
    uint32_t fVblCount = 0; uint64_t fVblLastAbs = 0, fVblPeriodAbs = 0, fVblPollAbs = 0, fVblEarlyAbs = 0;
    uint64_t fVblFired = 0, fVblSynthetic = 0; int fVblToken = 0;
    IOFBInterruptProc fConnectProc = nullptr;
    OSObject *fConnectTarget = nullptr;
    void *fConnectRef = nullptr;
    volatile bool fConnectEnabled = false;
    thread_call_t fConnectCall = nullptr;
    int fConnectToken = 0;
    static void connectThunk(thread_call_param_t me, thread_call_param_t) {
        ((XeGfxIntelFramebuffer *)me)->fireConnectWork();
    }
    void fireConnectWork() {
        IOFBInterruptProc p = fConnectProc;
        OSObject *t = fConnectTarget;
        void *r = fConnectRef;
        const bool en = fConnectEnabled;
        if (p && en) {
            XIFBLOG("mux-connect: firing kIOFBConnectInterruptType (offline=%d)", fMuxOffline ? 1 : 0);
            p(t, r);
        } else {
            XIFBLOG("mux-connect: skipped (proc=%d enabled=%d offline=%d)", p ? 1 : 0, en ? 1 : 0, fMuxOffline ? 1 : 0);
        }
    }
    void scheduleConnectInterrupt() {
        if (!fConnectCall) fConnectCall = thread_call_allocate(connectThunk, this);
        if (fConnectCall) {
            uint64_t dl = 0;
            clock_interval_to_deadline(10, kMillisecondScale, &dl);
            thread_call_enter_delayed(fConnectCall, dl);
        }
    }
    static void vblThunk(thread_call_param_t me, thread_call_param_t) { ((XeGfxIntelFramebuffer *)me)->vblTick(); }
    void xifbSetVblPeriod(uint32_t hz16) {
        if (!hz16) return;
        const uint64_t periodNs = (65536ull * 1000000000ull) / hz16;
        nanoseconds_to_absolutetime(periodNs, &fVblPeriodAbs);
    }
    void xifbEnableMsaaIgnoreOnce() {
        if (fMsaaIgnoreReady) return;
        fMsaaIgnoreReady = true;
        uint8_t dp07 = 0, dp107 = 0;
        if (xifbDpcd(false, 0x007, &dp07, 1) == 1 && (dp07 & 0x40u)) {
            if (xifbDpcd(false, 0x107, &dp107, 1) == 1 && !(dp107 & 0x80u)) {
                dp107 |= 0x80u;
                const int wr = xifbDpcd(true, 0x107, &dp107, 1);
                XIFBLOG("LRR: DPCD 0x107 MSA_TIMING_PAR_IGNORE_EN write -> %02x (rc=%d)", dp107, wr);
            }
        }
    }
    void xifbRevertBootTimings(const char *why) {
        if (!fR || !fBootVTotalReg) return;
        wr(0x60014, fBootVSyncReg); wr(0x60010, fBootVBlankReg); wr(0x6000c, fBootVTotalReg);
        if (fBootVrrCtl & 0x80000000u) {
            if (fBootVrrMax > ((rd(0x60424)) & 0xffffu)) wr(0x60424, fBootVrrMax);
            wr(0x60428, fBootVrrMin);
            wr(0x60438, fBootVrrFlip);
            wr(0x60424, fBootVrrMax);
            if (rd(0x60a70) & 0x80000000u) wr(0x60a70, 0xc0000000u);
        }
        (void)rd(0x6000c);
        fHwVtot = fBootVtot;
        XIFBLOG("LRR: reverted Pipe A timings to boot GOP VTot=%u (%s)", fBootVtot, why);
    }
    bool xifbApplyHardwareVTotal(uint16_t vtot, bool allowSpin = true) {
        if (!gRrHw || !fR || !fBootVtot || fPanelBlank || !vtot) return false;
        if (fRrLock) IOLockLock(fRrLock);
        if (!gRrHw || fPanelBlank) { if (fRrLock) IOLockUnlock(fRrLock); return false; }
        if (vtot == fHwVtot) { if (fRrLock) IOLockUnlock(fRrLock); return true; }
        xifbEnableMsaaIgnoreOnce();
        const uint32_t va = fNativeH ? fNativeH : 1600u;
        if (!allowSpin) {
            const uint32_t dsl = rd(0x70000) & 0x1fffu;
            if (dsl < 32u || dsl + 80u >= va) { if (fRrLock) IOLockUnlock(fRrLock); return false; }
        } else {
            for (int i = 0; i < 600; i++) {
                const uint32_t dsl = rd(0x70000) & 0x1fffu;
                if (dsl >= 32u && dsl + 80u < va) break;
                IODelay(10);
            }
        }
        const uint32_t vsw = (fHasEdidT && fEdidT[8] > fEdidT[7]) ? (fEdidT[8] - fEdidT[7]) : 8u;
        const uint32_t vbp = (fHasEdidT && fEdidT[9] > fEdidT[8]) ? (fEdidT[9] - fEdidT[8]) : 16u;
        const uint32_t rVtot = (vtot == fBootVtot && fBootVTotalReg) ? fBootVTotalReg : (((uint32_t)(vtot - 1u) << 16) | (va - 1u));
        const uint32_t rVblk = (vtot == fBootVtot && fBootVBlankReg) ? fBootVBlankReg : rVtot;
        const uint32_t rVsyn = (vtot == fBootVtot && fBootVSyncReg)  ? fBootVSyncReg  : (((uint32_t)(vtot - 1u - vbp) << 16) | (uint32_t)(vtot - 1u - vbp - vsw));
        const uint32_t vrrVal = (uint32_t)(vtot - 1u);
        const uint32_t curVmax = rd(0x60424) & 0xffffu;
        wr(0x60014, rVsyn); wr(0x60010, rVblk); wr(0x6000c, rVtot);
        if (rd(0x60420) & 0x80000000u) {
            if (vrrVal >= curVmax) {
                wr(0x60424, vrrVal); wr(0x60438, vrrVal); wr(0x60428, vrrVal);
            } else {
                wr(0x60428, vrrVal); wr(0x60438, vrrVal); wr(0x60424, vrrVal);
            }
            if (rd(0x60a70) & 0x80000000u) wr(0x60a70, 0xc0000000u);
        }
        (void)rd(0x6000c);
        fHwVtot = vtot;
        fHwSwitchAtSyn = fVblSynthetic;
        if (fRrLock) IOLockUnlock(fRrLock);
        return true;
    }
    int fastHwHz100() {
        if (fMuxParked || fInSystemSleep || fPanelBlank || !fR) return 0;
        const int live = fLiveHz100;
        if (live > 0 && fVblPeriodAbs > 0 && (mach_absolute_time() - fVblLastAbs) < 4 * fVblPeriodAbs)
            return live;
        if (fHwVtot && fBootVtot && fHz16)
            return (int)(((uint64_t)((fHz16 * 100ull) >> 16) * fBootVtot) / fHwVtot);
        return 0;
    }
    int measureHwHz100() {
        if (!fR) return 0;
        const uint32_t fc = 0x70040;
        uint32_t a = rd(fc), b = a;
        for (int i = 0; i < 100 && (b = rd(fc)) == a; i++) IODelay(500);
        if (b == a) return 0;
        uint64_t t0 = mach_absolute_time(); IOSleep(150);
        uint32_t c = rd(fc); for (int i = 0; i < 250 && rd(fc) == c; i++) IODelay(100);
        uint64_t t1 = mach_absolute_time(), ns = 0; absolutetime_to_nanoseconds(t1 - t0, &ns);
        uint32_t frames = rd(fc) - b;
        return ns ? (int)((uint64_t)frames * 100000000000ull / ns) : 0;
    }
    void vblTick() {
        if (fVblStop) return;
        if (fInSystemSleep || fMuxParked) {
            uint64_t dl = 0;
            clock_interval_to_deadline(50, kMillisecondScale, &dl);
            thread_call_enter_delayed(fVblCall, dl);
            return;
        }
        const uint64_t now = mach_absolute_time();
        const uint32_t c = rd(0x70040);
        const uint32_t prevVbl = fVblCount;
        bool fire = false;
        if (c != fVblCount) {
            const uint32_t dsl = rd(0x70000) & 0x1fffu;
            const uint32_t va = fNativeH ? fNativeH : 1600u;
            const uint32_t vt = fHwVtot ? fHwVtot : (fBootVtot ? fBootVtot : 1632u);
            const uint32_t vblLines = (vt > va) ? (vt - va) : 32u;
            const uint32_t linesPast = (dsl >= va) ? (dsl - va) : (vblLines + dsl);
            uint64_t offAbs = (vt > 0 && fVblPeriodAbs > 0) ? ((uint64_t)linesPast * fVblPeriodAbs) / vt : 0ull;
            if (offAbs > (fVblPeriodAbs >> 1)) offAbs = 0ull;
            uint64_t trueVblAbs = (now > offAbs) ? (now - offAbs) : now;
            if (trueVblAbs < fVblLastAbs) trueVblAbs = now;
            if (!fHzWinAbs) { fHzWinAbs = trueVblAbs; fHzWinCnt = c; }
            else {
                const uint32_t df = (uint32_t)(c - fHzWinCnt);
                if (df >= 16u && trueVblAbs > fHzWinAbs) {
                    uint64_t ns = 0; absolutetime_to_nanoseconds(trueVblAbs - fHzWinAbs, &ns);
                    if (ns > 0) fLiveHz100 = (int)((uint64_t)df * 100000000000ull / ns);
                    fHzWinAbs = trueVblAbs; fHzWinCnt = c;
                }
            }
            fVblCount = c; fVblLastAbs = trueVblAbs; fVblDsl = dsl; fire = true;
        }
        else if (now - fVblLastAbs > 2 * fVblPeriodAbs) { fVblLastAbs = now; fire = true; fVblSynthetic++; }
        if (gRrHw && fHwVtot != fBootVtot && fVblSynthetic >= fHwSwitchAtSyn + 3) {
            if (fRrLock) IOLockLock(fRrLock);
            xifbRevertBootTimings("frame counter stalled, falling back to software VBL");
            gRrHw = 0;
            if (fRrLock) IOLockUnlock(fRrLock);
        }
        if (!fPanelBlank && fR) {
            const uint32_t surf = rd(XIFB_P1_SURF);
            if (surf != fLastSurf) { fLastSurf = surf; fLastActivityAbs = now; }
            if (gRrHw && fCurVblankExt != 0 && fBootVtot) {
                const int idleMs = gProMotionIdleMs < 200 ? 200 : (gProMotionIdleMs > 30000 ? 30000 : gProMotionIdleMs);
                nanoseconds_to_absolutetime((uint64_t)idleMs * 1000000ull, &fIdleThreshAbs);
                const bool wantIdle = gProMotion && (now > fLastActivityAbs) && ((now - fLastActivityAbs) >= fIdleThreshAbs);
                const uint16_t wantVtot = wantIdle ? 4488u : fBootVtot;
                if (wantVtot != fHwVtot && xifbApplyHardwareVTotal(wantVtot, false)) {
                    xifbSetVblPeriod(wantVtot == fBootVtot ? fCurHz16 : (60u << 16));
                }
            } else if (gRrHw && fCurVtot && fCurVtot != fHwVtot) {
                (void)xifbApplyHardwareVTotal(fCurVtot, false);
            }
        }
        if (fCurReady && fCurDdb && fCurLock && !fPanelBlank && gCurSync != 0) {
            bool doCommit = false;
            if (gCurSync == 1) {
                const bool preVbl = !fire && (now + fVblEarlyAbs >= fVblLastAbs + fVblPeriodAbs) && (fCurCommitFrame != fVblCount);
                const bool missedPre = fire && (fCurCommitFrame != prevVbl);
                doCommit = preVbl || missedPre;
            } else {
                doCommit = fire;
            }
            if (doCommit) {
                IOInterruptState is = IOSimpleLockLockDisableInterrupt(fCurLock);
                if (fCurDirty) curCommitLocked();
                IOSimpleLockUnlockEnableInterrupt(fCurLock, is);
            }
        }
        if (fire && fVblEnabled && fVblProc) {
            fVblProc(fVblTarget, fVblRef);
            if (++fVblFired == 600) XIFBLOG("VBL: 600 refreshes delivered (%llu from the period, the frame counter stopped)", fVblSynthetic);
        }
        // shortly before the next refresh, then every 250 us until the counter moves
        const uint64_t next = fVblLastAbs + fVblPeriodAbs - fVblEarlyAbs;
        thread_call_enter_delayed(fVblCall, next > now + fVblPollAbs ? next : now + fVblPollAbs);
    }
public:
    IOReturn registerForInterruptType(IOSelect type, IOFBInterruptProc proc, OSObject *target, void *ref, void **iref) override {
        if (type == kIOFBConnectInterruptType && xifbMuxArmed()) {
            fConnectProc = proc;
            fConnectTarget = target;
            fConnectRef = ref;
            fConnectEnabled = true;
            if (iref) *iref = &fConnectToken;
            XIFBLOG("mux-connect: registered kIOFBConnectInterruptType handler");
            return kIOReturnSuccess;
        }
        int off = 0;
        if (type != kIOFBVBLInterruptType || !fR || !fHz16 || PE_parse_boot_argn("-xeintelfbnovbl", &off, sizeof off))
            return IONDRVFramebuffer::registerForInterruptType(type, proc, target, ref, iref);
        if (fVblProc) return kIOReturnBusy;
        // thread_call_allocate_with_priority and thread_call_cancel_wait are com.apple.kpi.private: a third-party kext
        // does not link against them (2026-11-03 16:41, kmutil "could not find a kext which exports this symbol")
        if (!fVblCall) fVblCall = thread_call_allocate(vblThunk, this);
        if (!fVblCall) return IONDRVFramebuffer::registerForInterruptType(type, proc, target, ref, iref);
        const uint32_t initHz = fCurHz16 ? fCurHz16 : fHz16;
        const uint64_t periodNs = (65536ull * 1000000000ull) / initHz;
        nanoseconds_to_absolutetime(periodNs, &fVblPeriodAbs);
        nanoseconds_to_absolutetime(100000, &fVblPollAbs);
        nanoseconds_to_absolutetime(350000, &fVblEarlyAbs);
        fVblProc = proc; fVblTarget = target; fVblRef = ref; fVblEnabled = true; fVblStop = false;
        fVblCount = rd(0x70040); fVblLastAbs = mach_absolute_time();
        thread_call_enter_delayed(fVblCall, fVblLastAbs + fVblPollAbs);
        if (iref) *iref = &fVblToken;
        XIFBLOG("VBL: from pipe A's frame counter, %u.%02u Hz (period %llu us)", fHz16 >> 16, ((fHz16 & 0xffff) * 100) >> 16, periodNs / 1000);
        return kIOReturnSuccess;
    }
    IOReturn unregisterInterrupt(void *iref) override {
        if (iref == &fConnectToken) {
            fConnectEnabled = false;
            fConnectProc = nullptr;
            fConnectTarget = nullptr;
            fConnectRef = nullptr;
            return kIOReturnSuccess;
        }
        if (iref != &fVblToken) return IONDRVFramebuffer::unregisterInterrupt(iref);
        fVblStop = true; fVblEnabled = false;   // a tick already running sees fVblStop first and does not re-arm
        if (fVblCall) thread_call_cancel(fVblCall);
        fVblProc = nullptr; fVblTarget = nullptr; fVblRef = nullptr;
        XIFBLOG("VBL: handler removed after %llu refreshes", fVblFired);
        return kIOReturnSuccess;
    }
    IOReturn setInterruptState(void *iref, UInt32 state) override {
        if (iref == &fConnectToken) {
            fConnectEnabled = (state != kDisabledInterruptState);
            return kIOReturnSuccess;
        }
        if (iref != &fVblToken) return IONDRVFramebuffer::setInterruptState(iref, state);
        fVblEnabled = state != kDisabledInterruptState;
        return kIOReturnSuccess;
    }
    bool hasDDCConnect(IOIndex ci) override {
        if (fMuxOffline) return false;
        return fEdidLen ? true : IONDRVFramebuffer::hasDDCConnect(ci);
    }
    IOReturn getDDCBlock(IOIndex ci, UInt32 block, IOSelect type, IOOptionBits opt, UInt8 *data, IOByteCount *len) override {
        if (fMuxOffline) return kIOReturnUnsupported;
        if (!fEdidLen) return IONDRVFramebuffer::getDDCBlock(ci, block, type, opt, data, len);
        if (!data || !len || block < 1 || (int)(block * 128) > fEdidLen) return kIOReturnUnsupported;
        IOByteCount n = *len < 128 ? *len : 128; bcopy(fEdid + (block - 1) * 128, data, n); *len = n;
        return kIOReturnSuccess;
    }
    IOReturn getAttributeForConnection(IOIndex ci, IOSelect attr, uintptr_t *value) override {
        if (fMuxOffline) {
            if (attr == kConnectionSupportsHLDDCSense) return kIOReturnSuccess;
            if (attr == kConnectionSupportsAppleSense || attr == kConnectionSupportsLLDDCSense) return kIOReturnUnsupported;
            if ((attr == kConnectionEnable || attr == kConnectionCheckEnable) && value) {
                *value = 0;
                return kIOReturnSuccess;
            }
        }
        if (fEdidLen && attr == kConnectionSupportsHLDDCSense) return kIOReturnSuccess;
        if (fHiDpiOn && value) {
            if (attr == kConnectionColorModesSupported || attr == kConnectionColorMode) {
                *value = 0x00000001u;
                return kIOReturnSuccess;
            }
            if (attr == kConnectionColorDepthsSupported || attr == kConnectionControllerDepthsSupported) {
                *value = g10Bit ? 0x00000006u : 0x00000002u;
                return kIOReturnSuccess;
            }
            if (attr == kConnectionControllerColorDepth) {
                *value = g10Bit ? 0x00000004u : 0x00000002u;
                return kIOReturnSuccess;
            }
            if (attr == kConnectionControllerDitherControl) {
                *value = g10Bit ? 0x00000001u : 0x00000000u;
                return kIOReturnSuccess;
            }
        }
        IOReturn r = IONDRVFramebuffer::getAttributeForConnection(ci, attr, value);
        // <backlight> the panel is the built-in display (AppleBacklightDisplay looks for this flag)
        if (attr == kConnectionFlags && value && xifbBlGet() >= 0) {
            if (r != kIOReturnSuccess) { *value = 0; r = kIOReturnSuccess; }
            *value |= kIOConnectionBuiltIn;
        }
        return r;
    }
    IOReturn registerPowerDriver(IOService *controllingDriver, IOPMPowerState *powerStates, unsigned long numberOfStates) override {
        int allowSleep = 0;
        if (PE_parse_boot_argn("xeintelfbsleep", &allowSleep, sizeof allowSleep) && allowSleep == 1 &&
            powerStates && numberOfStates > 0) {
            for (unsigned long i = 0; i < numberOfStates; i++) {
                powerStates[i].capabilityFlags &= ~(IOPMPowerFlags)kIOPMPreventSystemSleep;
            }
            fAllowSleep = true;
            XIFBLOG("xeintelfbsleep=1: cleared kIOPMPreventSystemSleep across %lu power states", numberOfStates);
        }
        return IONDRVFramebuffer::registerPowerDriver(controllingDriver, powerStates, numberOfStates);
    }
    IOReturn setAttributeForConnection(IOIndex ci, IOSelect attr, uintptr_t value) override {
        if (attr == kConnectionPower) {
            if (fAllowSleep) logDisplayRegs(value == 0 ? "power-off-pre" : "power-on-pre");
            setPanelBlank(value == 0);
            if (fAllowSleep) logDisplayRegs(value == 0 ? "power-off-post" : "power-on-post");
            return kIOReturnSuccess;
        }
        return IONDRVFramebuffer::setAttributeForConnection(ci, attr, value);
    }
    // <backlight> and a TFT panel, the other half of AppleBacklightDisplay's probe
    IOReturn getAppleSense(IOIndex ci, UInt32 *senseType, UInt32 *primary, UInt32 *extended, UInt32 *displayType) override {
        if (fMuxOffline) return kIOReturnNotAttached;
        if (xifbBlGet() < 0) return IONDRVFramebuffer::getAppleSense(ci, senseType, primary, extended, displayType);
        if (senseType) *senseType = 0;
        if (primary) *primary = 0;
        if (extended) *extended = 0;
        if (displayType) *displayType = kPanelTFTConnect;
        return kIOReturnSuccess;
    }
    IOReturn enableController() override {
        IOReturn r = IONDRVFramebuffer::enableController();
        if (r == kIOReturnSuccess && fHiDpiOn) {
            IODisplayModeID bm = fBootMode; IOIndex bd = fBootDepth;
            IOPixelInformation bootPi; bzero(&bootPi, sizeof(bootPi));
            if (IONDRVFramebuffer::getCurrentDisplayMode(&bm, &bd) == kIOReturnSuccess) {
                fBootMode = bm; fBootDepth = bd;
                if (IONDRVFramebuffer::getPixelInformation(bm, bd, kIOFBSystemAperture, &bootPi) == kIOReturnSuccess &&
                    bootPi.activeWidth && bootPi.activeHeight) {
                    fNativeW = bootPi.activeWidth; fNativeH = bootPi.activeHeight;
                }
            }
            fCurMode = fBootMode; fCurDepth = fBootDepth; fCurW = fNativeW; fCurH = fNativeH;
            xifbPopulateExtraModes();
            xifbPublishScalerProps();
            char msg[64];
            snprintf(msg, sizeof(msg), "%ux%u boot=%d extra=%u dt=%u", fNativeW, fNativeH, (int)fBootMode, fExtraCount, fDTCount);
            setProperty("XeGfxHiDPI", msg);
            XIFBLOG("HiDPI enableController: %s", msg);
        }
        return r;
    }
    IOItemCount getDisplayModeCount() override {
        if (!fHiDpiOn) return IONDRVFramebuffer::getDisplayModeCount();
        return 1u + fExtraCount + fDTCount;
    }
    IOReturn getDisplayModes(IODisplayModeID *all) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::getDisplayModes(all);
        if (!all) return kIOReturnBadArgument;
        IOItemCount k = 0;
        all[k++] = fBootMode;
        for (uint32_t i = 0; i < fExtraCount; i++) all[k++] = fExtraModes[i].id;
        for (uint32_t i = 0; i < fDTCount; i++) all[k++] = fBootMode + 100 + (IODisplayModeID)i;
        return kIOReturnSuccess;
    }
    IOReturn getStartupDisplayMode(IODisplayModeID *mode, IOIndex *depth) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::getStartupDisplayMode(mode, depth);
        if (mode) *mode = fBootMode;
        if (depth) *depth = fBootDepth;
        return kIOReturnSuccess;
    }
    IOReturn getCurrentDisplayMode(IODisplayModeID *mode, IOIndex *depth) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::getCurrentDisplayMode(mode, depth);
        if (mode) *mode = fCurMode;
        if (depth) *depth = fCurDepth;
        return kIOReturnSuccess;
    }
    bool xifbIopArmed() {
        IOService *p = getProvider();
        if (!p) return false;
        return p->getProperty("xegfx-iop-live") == kOSBooleanTrue ||
               p->getProperty("xegfx-iop-armed") == kOSBooleanTrue;
    }
    IOReturn setDisplayMode(IODisplayModeID mode, IOIndex depth) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::setDisplayMode(mode, depth);
        uint32_t w = 0, h = 0, hz16 = 0; uint16_t vtot = 0, vblankExt = 0;
        if (!xifbLookupMode(mode, &w, &h, &hz16, &vtot, &vblankExt)) return kIOReturnBadArgument;
        const IOIndex maxD = g10Bit ? 1 : 0;
        if (depth < 0 || depth > maxD) return kIOReturnUnsupportedMode;
        if (depth == 1 && !xifbIopArmed()) {
            XIFBLOG("setDisplayMode %d depth 1 deferred until xegfx-iop-armed", (int)mode);
            return kIOReturnUnsupportedMode;
        }
        if (mode != fBootMode && (uint64_t)w * (uint64_t)h > (uint64_t)fNativeW * (uint64_t)fNativeH && !xifbIopArmed()) {
            XIFBLOG("setDisplayMode %d (%ux%u) deferred until xegfx-iop-armed (staying on %ux%u)", (int)mode, w, h, fCurW, fCurH);
            return kIOReturnUnsupportedMode;
        }
        fCurMode = mode; fCurDepth = depth; fCurW = w; fCurH = h;
        fCurHz16 = hz16; fCurVtot = vtot; fCurVblankExt = vblankExt;
        fLastActivityAbs = mach_absolute_time();
        clock_get_uptime(&gBlReconfigAt);
        xifbSetVblPeriod(hz16);
        if (fPanelBlank) setPanelBlank(false);
        xifbApplyHardwareVTotal(vtot);
        if (fCurReady && fCurImg) curReupload();
        XIFBLOG("setDisplayMode %d depth %d -> %ux%u @ %u.%02u Hz (vtot=%u vext=%u)", (int)mode, (int)depth, w, h,
                hz16 >> 16, ((hz16 & 0xffff) * 100) >> 16, vtot, vblankExt);
        return kIOReturnSuccess;
    }
    const char *getPixelFormats() override {
        if (fHiDpiOn && g10Bit) {
            static const char kFmts10[] = IO32BitDirectPixels "\0" kIO30BitDirectPixels "\0";
            return kFmts10;
        }
        return IONDRVFramebuffer::getPixelFormats();
    }
    UInt64 getPixelFormatsForDisplayMode(IODisplayModeID mode, IOIndex depth) override {
        if (fHiDpiOn) {
            uint32_t w = 0, h = 0;
            if (xifbLookupMode(mode, &w, &h)) mode = fBootMode;
            if (g10Bit && depth == 1) depth = 0;
        }
        return IONDRVFramebuffer::getPixelFormatsForDisplayMode(mode, depth);
    }
    // the panel's size and refresh, and ValidForHiRes so the 2x sizes reach Displays settings (I-059 on NVRMFB)
    IOReturn getInformationForDisplayMode(IODisplayModeID mode, IODisplayModeInformation *info) override {
        if (!info) return kIOReturnBadArgument;
        if (!fHiDpiOn || mode == fBootMode) {
            IOReturn r = IONDRVFramebuffer::getInformationForDisplayMode(mode, info);
            if (r != kIOReturnSuccess) return r;
            if (fHz16) info->refreshRate = fHz16;
            if (fEdidLen && fEdid[21] && fEdid[22]) { info->imageWidth = fEdid[21] * 10; info->imageHeight = fEdid[22] * 10; }
            info->flags |= kDisplayModeValidForHiResFlag;
            if (fHiDpiOn) {
                info->flags |= kDisplayModeNativeFlag | kDisplayModeDefaultFlag;
                info->maxDepthIndex = g10Bit ? 1 : 0;
            }
            return r;
        }
        uint32_t w = 0, h = 0, hz16 = 0; uint16_t vtot = 0, vblankExt = 0;
        if (!xifbLookupMode(mode, &w, &h, &hz16, &vtot, &vblankExt)) return kIOReturnBadArgument;
        bzero(info, sizeof(*info));
        info->nominalWidth = w;
        info->nominalHeight = h;
        info->refreshRate = hz16 ? hz16 : (fHz16 ? fHz16 : (60u << 16));
        info->maxDepthIndex = g10Bit ? 1 : 0;
        if (fEdidLen && fEdid[21] && fEdid[22]) { info->imageWidth = fEdid[21] * 10; info->imageHeight = fEdid[22] * 10; }
        info->flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeValidForHiResFlag | kDisplayModeNotPresetFlag;
        return kIOReturnSuccess;
    }
    IOReturn getTimingInfoForDisplayMode(IODisplayModeID mode, IOTimingInformation *info) override {
        if (!info) return kIOReturnBadArgument;
        const uint16_t bv = fBootVtot ? fBootVtot : 1632u;
        const uint16_t bext = (gVrrModes && fNativeW == 2560 && fNativeH == 1600 && (fHz16 >> 16) >= 160) ? (uint16_t)(4488u - bv) : 0u;
        if (!fHiDpiOn || mode == fBootMode) {
            IOReturn r = IONDRVFramebuffer::getTimingInfoForDisplayMode(mode, info);
            if (fHiDpiOn && (r != kIOReturnSuccess || bext)) {
                bzero(info, sizeof(*info));
                info->appleTimingID = kIOTimingIDInvalid;
                info->flags = kIODetailedTimingValid;
                xifbFillTimingForVtot(&info->detailedInfo.v2, bv, bext);
                return kIOReturnSuccess;
            }
            return r;
        }
        uint32_t w = 0, h = 0, hz16 = 0; uint16_t vtot = 0, vblankExt = 0;
        if (!xifbLookupMode(mode, &w, &h, &hz16, &vtot, &vblankExt)) return kIOReturnBadArgument;
        bzero(info, sizeof(*info));
        info->appleTimingID = kIOTimingIDInvalid;
        info->flags = kIODetailedTimingValid;
        xifbFillTimingForVtot(&info->detailedInfo.v2, vtot, vblankExt);
        info->detailedInfo.v2.horizontalScaled = w;
        info->detailedInfo.v2.verticalScaled = h;
        info->detailedInfo.v2.scalerFlags = (w != fNativeW || h != fNativeH) ? kIOScaleStretchToFit : 0;
        return kIOReturnSuccess;
    }
    IOReturn connectFlags(IOIndex connectIndex, IODisplayModeID displayMode, IOOptionBits *flags) override {
        if (fMuxOffline) {
            if (flags) *flags = 0;
            return kIOReturnSuccess;
        }
        if (!fHiDpiOn || displayMode == fBootMode) {
            IOReturn r = IONDRVFramebuffer::connectFlags(connectIndex, displayMode, flags);
            if (r == kIOReturnSuccess && flags && fHiDpiOn)
                *flags |= kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeDefaultFlag | kDisplayModeValidForHiResFlag | kDisplayModeNativeFlag;
            return r;
        }
        uint32_t w = 0, h = 0;
        if (!xifbLookupMode(displayMode, &w, &h)) return kIOReturnUnsupportedMode;
        if (flags) *flags = kDisplayModeValidFlag | kDisplayModeSafeFlag | kDisplayModeValidForHiResFlag;
        return kIOReturnSuccess;
    }
    IOReturn getPixelInformation(IODisplayModeID mode, IOIndex depth, IOPixelAperture aperture, IOPixelInformation *info) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::getPixelInformation(mode, depth, aperture, info);
        if (depth < 0 || depth > (g10Bit ? 1 : 0)) return kIOReturnUnsupportedMode;
        if (mode == fBootMode && depth == 0) return IONDRVFramebuffer::getPixelInformation(mode, depth, aperture, info);
        uint32_t w = 0, h = 0;
        if (mode == fBootMode) { w = fNativeW; h = fNativeH; }
        else if (!xifbLookupMode(mode, &w, &h)) return kIOReturnBadArgument;
        if (!info || aperture != kIOFBSystemAperture) return kIOReturnUnsupportedMode;
        if (depth == 1) {
            bzero(info, sizeof(*info));
            info->activeWidth = w;
            info->activeHeight = h;
            info->bytesPerRow = ((w * 4u) + 255u) & ~255u;
            info->bytesPerPlane = 0;
            info->bitsPerPixel = 32;
            info->pixelType = kIORGBDirectPixels;
            info->componentCount = 3;
            info->bitsPerComponent = 10;
            info->componentMasks[0] = 0x3FF00000u;
            info->componentMasks[1] = 0x000FFC00u;
            info->componentMasks[2] = 0x000003FFu;
            strlcpy(info->pixelFormat, kIO30BitDirectPixels, sizeof(info->pixelFormat));
            return kIOReturnSuccess;
        }
        IOReturn r = IONDRVFramebuffer::getPixelInformation(fBootMode, 0, aperture, info);
        if (r == kIOReturnSuccess) {
            info->activeWidth = w;
            info->activeHeight = h;
            info->bytesPerRow = ((w * 4u) + 255u) & ~255u;
        }
        return r;
    }
    IOReturn validateDetailedTiming(void *desc, IOByteCount descripSize) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::validateDetailedTiming(desc, descripSize);
        if (!desc || descripSize < sizeof(IODetailedTimingInformationV2)) return kIOReturnBadArgument;
        IODetailedTimingInformationV2 *d = (IODetailedTimingInformationV2 *)desc;
        uint32_t sw = d->horizontalScaled ? d->horizontalScaled : d->horizontalActive;
        uint32_t sh = d->verticalScaled ? d->verticalScaled : d->verticalActive;
        if (sw < 640 || sh < 480 || sw > 3840 || sh > 2400) return kIOReturnUnsupported;
        uint64_t lhs = (uint64_t)sw * (uint64_t)fNativeH;
        uint64_t rhs = (uint64_t)sh * (uint64_t)fNativeW;
        uint64_t diff = lhs > rhs ? lhs - rhs : rhs - lhs;
        if (diff * 100ULL > rhs * 3ULL) return kIOReturnUnsupported;
        xifbFillNativeTiming(d);
        d->horizontalScaled = sw;
        d->verticalScaled = sh;
        d->scalerFlags = (sw != fNativeW || sh != fNativeH) ? kIOScaleStretchToFit : 0;
        return kIOReturnSuccess;
    }
    IOReturn setDetailedTimings(OSArray *array) override {
        if (!fHiDpiOn) return IONDRVFramebuffer::setDetailedTimings(array);
        fDTCount = 0;
        if (array) {
            unsigned n = array->getCount();
            for (unsigned i = 0; i < n && fDTCount < 24; i++) {
                OSData *data = OSDynamicCast(OSData, array->getObject(i));
                if (!data || data->getLength() < sizeof(IODetailedTimingInformationV2)) continue;
                IODetailedTimingInformationV2 d;
                bcopy(data->getBytesNoCopy(), &d, sizeof(d));
                if (validateDetailedTiming(&d, sizeof(d)) != kIOReturnSuccess) continue;
                uint32_t sw = d.horizontalScaled ? d.horizontalScaled : d.horizontalActive;
                uint32_t sh = d.verticalScaled ? d.verticalScaled : d.verticalActive;
                if (sw == fNativeW && sh == fNativeH) continue;
                bool dup = false;
                for (uint32_t j = 0; j < fExtraCount; j++) if (fExtraModes[j].w == sw && fExtraModes[j].h == sh) { dup = true; break; }
                for (uint32_t j = 0; !dup && j < fDTCount; j++) {
                    uint32_t dw = fDT[j].horizontalScaled ? fDT[j].horizontalScaled : fDT[j].horizontalActive;
                    uint32_t dh = fDT[j].verticalScaled ? fDT[j].verticalScaled : fDT[j].verticalActive;
                    if (dw == sw && dh == sh) dup = true;
                }
                if (!dup) fDT[fDTCount++] = d;
            }
        }
        char msg[64];
        snprintf(msg, sizeof(msg), "%ux%u boot=%d extra=%u dt=%u", fNativeW, fNativeH, (int)fBootMode, fExtraCount, fDTCount);
        setProperty("XeGfxHiDPI", msg);
        XIFBLOG("setDetailedTimings: accepted %u modes (total %u)", fDTCount, 1u + fExtraCount + fDTCount);
        return kIOReturnSuccess;
    }
};

OSDefineMetaClassAndStructors(XeGfxIntelFramebuffer, IONDRVFramebuffer)

static int xifb_cursor_scale_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gCurScale;
    const int e = sysctl_handle_int(oidp, &v, 0, req);
    if (e || !req->newptr) return e;
    gCurScale = v ? 1 : 0;
    if (gXifbMain) gXifbMain->curReupload();
    return 0;
}
static int xifb_blank_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gPanelBlank;
    const int e = sysctl_handle_int(oidp, &v, 0, req);
    if (e || !req->newptr) return e;
    if (gXifbMain) gXifbMain->setPanelBlank(v != 0);
    return 0;
}
static void xifbUnblankIfNeeded(const char *why, uint32_t v)
{
    if (v > 0 && gPanelBlank && gXifbMain) {
        gXifbMain->setPanelBlank(false);
        XIFBLOG("backlight: %s = %u -> panel woken", why, (unsigned)v);
    }
}
static int xifb_mux_park_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gMuxParked;
    const int e = sysctl_handle_int(oidp, &v, 0, req);
    if (e || !req->newptr) return e;
    if (!xifbMuxArmed()) {
        XIFBLOG("mux-park=%d refused (boot with xegfxmux=arm)", v);
        return EPERM;
    }
    if (v < 0 || v > 2) return EINVAL;
    if (gXifbMain) gXifbMain->setMuxParkMode(v);
    return 0;
}
static int xifb_hw_hz_sysctl SYSCTL_HANDLER_ARGS
{
    int v = gXifbMain ? gXifbMain->fastHwHz100() : 0;
    return sysctl_handle_int(oidp, &v, 0, req);
}
static int xifb_cur_info_sysctl SYSCTL_HANDLER_ARGS
{
    char buf[192] = "uninitialized";
    if (gXifbMain) gXifbMain->curInfoInto(buf, sizeof(buf));
    return sysctl_handle_string(oidp, buf, sizeof(buf), req);
}

// <backlight> The brightness parameter of the built-in panel's IODisplay. Matches the PNLF device (APP0002), so IODisplay
// finds it under the "backlight" service; it serves only displays on XeGfxIntelFramebuffer.
static IODisplay *gBlHandlerDisplay;   // <auxbl> 0.10.7
static uint32_t xifbParamMax(OSDictionary *params, const OSSymbol *name, uint32_t fallback)
{
    if (!params || !name) return fallback;
    OSDictionary *pd = OSDynamicCast(OSDictionary, params->getObject(name));
    if (!pd) return fallback;
    OSNumber *mn = OSDynamicCast(OSNumber, pd->getObject("max"));
    const uint32_t mv = mn ? mn->unsigned32BitValue() : 0;
    return mv ? mv : fallback;
}
static uint32_t xifbDisplayParamMax(IODisplay *dsp, const OSSymbol *name, uint32_t fallback)
{
    if (!dsp || !name) return fallback;
    OSObject *o = dsp->copyProperty(gIODisplayParametersKey);
    uint32_t res = fallback;
    if (OSDictionary *all = OSDynamicCast(OSDictionary, o))
        res = xifbParamMax(all, name, fallback);
    OSSafeReleaseNULL(o);
    return res;
}
static void xifbBlPublish(uint32_t v)
{
    IODisplay *dsp = gBlHandlerDisplay; if (!dsp) return;
    OSObject *o = dsp->copyProperty(gIODisplayParametersKey);
    if (OSDictionary *d = OSDynamicCast(OSDictionary, o)) {
        const uint32_t bmax = xifbParamMax(d, gIODisplayBrightnessKey, XIFB_BL_MAX);
        const uint32_t pmax = xifbParamMax(d, gIODisplayBrightnessProbeKey, bmax);
        const SInt32 bv = (SInt32)((uint64_t)v * bmax / XIFB_BL_MAX);
        const SInt32 pv = (SInt32)((uint64_t)v * pmax / XIFB_BL_MAX);
        IODisplay::setParameter(d, gIODisplayBrightnessKey, bv);
        IODisplay::setParameter(d, gIODisplayBrightnessProbeKey, pv);
        const OSSymbol *linKeys[] = {
            gIODisplayLinearBrightnessKey,
            gIODisplayUsableLinearBrightnessKey,
            gIODisplayLinearBrightnessProbeKey,
        };
        for (const OSSymbol *lk : linKeys) {
            if (lk && d->getObject(lk)) {
                const uint32_t lmax = xifbParamMax(d, lk, XIFB_BL_LMAX);
                const SInt32 lv = (SInt32)((uint64_t)v * lmax / XIFB_BL_MAX);
                IODisplay::setParameter(d, lk, lv);
            }
        }
    }
    OSSafeReleaseNULL(o);
}
class XeGfxBacklight : public IODisplayParameterHandler {
    OSDeclareDefaultStructors(XeGfxBacklight)
    IODisplay *fDisplay = nullptr;
    bool fIsBacklightDisplay = false;
    uint64_t fZeroAt = 0;
public:
    IOService *probe(IOService *provider, SInt32 *score) override {
        return xifbBlOff() ? nullptr : IODisplayParameterHandler::probe(provider, score);
    }
    bool start(IOService *provider) override {
        if (!IODisplayParameterHandler::start(provider)) return false;
        registerService();
        XIFBLOG("backlight: handler on %s", provider->getName());
        return true;
    }
    bool setDisplay(IODisplay *display) override {
        IODisplayConnect *c = display ? display->getConnection() : nullptr;
        // <auxbl> 0.10.4: 0.10.3 on the Zenbook never logged a display here and the slider stayed disabled, with nothing
        // to tell why. Say what was offered; with AUX brightness (one panel, lab VM) take the display whatever framebuffer
        // class it hangs on. One handler per display: the PNLF instance and the one under the framebuffer both get asked.
        IOFramebuffer *dfb = c ? c->getFramebuffer() : nullptr;
        static unsigned seen; if (seen++ < 8) XIFBLOG("backlight: offered display %s (%s) on framebuffer %s (%s), handler under %s",
            display ? display->getName() : "?", display ? display->getMetaClass()->getClassName() : "?", dfb ? dfb->getName() : "?",
            dfb ? dfb->getMetaClass()->getClassName() : "?", getProvider() ? getProvider()->getName() : "?");
        if (!c) return false;
        if (dfb && strcmp(dfb->getMetaClass()->getClassName(), "NVRMNVDAFramebuffer") == 0) return false;
        if (!OSDynamicCast(XeGfxIntelFramebuffer, dfb) && (gMuxParked != 0 || gAuxMode != 1)) return false;
        static IODisplay *taken; if (taken == display) return false;
        taken = display;
        const int cur = xifbBlGet();
        if (cur < 0) { XIFBLOG("backlight: neither PWM nor AUX reachable, no brightness for %s", display->getName()); return false; }
        OSObject *old = display->copyProperty(gIODisplayParametersKey);
        OSDictionary *params = OSDynamicCast(OSDictionary, old) ? OSDictionary::withDictionary((OSDictionary *)old)
                                                                : OSDictionary::withCapacity(2);
        OSSafeReleaseNULL(old);
        if (!params) return false;
        IODisplay::addParameter(params, gIODisplayBrightnessKey, 0, XIFB_BL_MAX);
        IODisplay::setParameter(params, gIODisplayBrightnessKey, cur);
        // CoreBrightness drives the built-in panel through the linear keys, not "brightness" (2026-11-17: the slider moved,
        // "brightness" stayed 1024 and nothing reached doIntegerSet). Same PWM behind all of them.
        const SInt32 lin = (SInt32)((int64_t)cur * XIFB_BL_LMAX / XIFB_BL_MAX);
        IODisplay::addParameter(params, gIODisplayLinearBrightnessKey, 0, XIFB_BL_LMAX);
        IODisplay::setParameter(params, gIODisplayLinearBrightnessKey, lin);
        IODisplay::addParameter(params, gIODisplayUsableLinearBrightnessKey, 0, XIFB_BL_LMAX);
        IODisplay::setParameter(params, gIODisplayUsableLinearBrightnessKey, lin);
        IODisplay::addParameter(params, gIODisplayBrightnessProbeKey, 0, XIFB_BL_MAX);
        IODisplay::setParameter(params, gIODisplayBrightnessProbeKey, cur);
        IODisplay::addParameter(params, gIODisplayLinearBrightnessProbeKey, 0, XIFB_BL_LMAX);
        IODisplay::setParameter(params, gIODisplayLinearBrightnessProbeKey, lin);
        display->setProperty(gIODisplayParametersKey, params);
        params->release();
        fDisplay = display;
        fIsBacklightDisplay = (display->metaCast("AppleBacklightDisplay") != nullptr);
        clock_get_uptime(&gBlReconfigAt);
        gBlHandlerDisplay = display;
        XIFBLOG("backlight: brightness %d of %d on %s", cur, XIFB_BL_MAX, display->getName());
        return true;
    }
    bool doIntegerSet(OSDictionary *params, const OSSymbol *name, UInt32 value) override {
        if (gMuxParked != 0) return true;
        uint64_t now = 0; clock_get_uptime(&now);
        uint64_t nsReconfig = 0;
        if (gBlReconfigAt && now >= gBlReconfigAt) absolutetime_to_nanoseconds(now - gBlReconfigAt, &nsReconfig);
        uint32_t v; uint32_t logMax = XIFB_BL_MAX;
        if (name == gIODisplayBrightnessKey || name == gIODisplayBrightnessProbeKey) {
            // <auxbl> 0.10.7: at every login/WindowServer start CoreBrightness puts back ITS idea of the level, which here
            // is always 100 % (0.10.6 log: brightness = 1024 then brightness-probe = 1024, three times, after the user's
            // level was set). The slider itself only speaks brightness-probe. So "brightness" is not followed, and a
            // brightness-probe of the maximum right behind a "brightness" of the maximum is that same restore.
            const uint32_t pmax = xifbDisplayParamMax(fDisplay, name, XIFB_BL_MAX);
            logMax = pmax;
            static uint64_t fullAt; uint64_t ns = 0; if (fullAt && now >= fullAt) absolutetime_to_nanoseconds(now - fullAt, &ns);
            if (name == gIODisplayBrightnessKey) {
                if (value >= pmax) fullAt = now;
                if (value == 0) {
                    fZeroAt = now;
                    if (fIsBacklightDisplay && gBlReconfigAt && nsReconfig < 2500000000ull) {
                        static unsigned q0; if (q0++ < 30) XIFBLOG("backlight: brightness = 0 during display reconfig ignored (level stays %d) [%u]", xifbBlGet(), q0);
                        return true;
                    }
                    if (gXifbMain) gXifbMain->setPanelBlank(true);
                    else xifbAuxSetZero();
                    XIFBLOG("backlight: brightness = 0: panel blanked");
                    return true;
                }
                if (gPanelBlank) {
                    if (gXifbMain) gXifbMain->setPanelBlank(false);
                    XIFBLOG("backlight: brightness = %u: panel woken", (unsigned)value);
                    return true;
                }
                static unsigned q; if (q++ < 30) XIFBLOG("backlight: brightness = %u/%u not followed (level stays %d) [%u]", (unsigned)value, pmax, xifbBlGet(), q);
                return true;
            }
            if (value >= pmax && fullAt && ns < 1500000000ull) {
                static unsigned q2; if (q2++ < 30) XIFBLOG("backlight: brightness-probe = %u/%u right after a restore, not followed [%u]", (unsigned)value, pmax, q2);
                return true;
            }
            v = (uint32_t)((uint64_t)(value > pmax ? pmax : value) * XIFB_BL_MAX / pmax);
            uint64_t nsZero = 0;
            if (fZeroAt && now >= fZeroAt) absolutetime_to_nanoseconds(now - fZeroAt, &nsZero);
            const int curBl = xifbBlGet();
            if (fIsBacklightDisplay && v <= 16 && curBl > 32 &&
                ((fZeroAt && nsZero < 500000000ull) || (gBlReconfigAt && nsReconfig < 2500000000ull))) {
                xifbBlPublish((uint32_t)curBl);
                static unsigned q3; if (q3++ < 30) XIFBLOG("backlight: brightness-probe = %u/%u during reconfig/zero-burst ignored (level stays %d) [%u]", (unsigned)value, pmax, curBl, q3);
                return true;
            }
        }
        else if (name == gIODisplayLinearBrightnessKey || name == gIODisplayUsableLinearBrightnessKey
                 || name == gIODisplayLinearBrightnessProbeKey) {
            if (fIsBacklightDisplay) {
                static unsigned li; if (li++ < 6) XIFBLOG("backlight: %s = %u ignored on AppleBacklightDisplay (level stays %d) [%u]", name->getCStringNoCopy(), (unsigned)value, xifbBlGet(), li);
                return true;
            }
            // 0.9.6 log: the slider arrives as brightness-probe (526, 0, 174, 610 ...) while CoreBrightness keeps writing
            // linear-brightness = 65536 (1000+ times), which put the panel back at 100% after every move. The linear keys
            // are accepted and left alone; brightness-probe and brightness (fades, display sleep) drive the PWM.
            // <auxbl> 0.10.5: on the Zenbook the panel is a plain AppleDisplay and the slider reached none of the keys
            // 0.10.4 acted on (8 writes in a session, all 1024, while the slider was moved). A linear key is now followed
            // when its value CHANGES: CoreBrightness repeating the same 65536 after every move is still left alone, a
            // slider that speaks only the linear keys is obeyed.
            const uint32_t lmax = xifbDisplayParamMax(fDisplay, name, XIFB_BL_LMAX);
            static UInt32 lastLin = 0xffffffffu; static unsigned l;
            if (value == lastLin || (lastLin == 0xffffffffu && value >= lmax)) {
                lastLin = value;
                if (gPanelBlank && value > 0 && value < lmax && gXifbMain) {
                    gXifbMain->setPanelBlank(false);
                    XIFBLOG("backlight: %s = %u (repeated while blanked) -> panel woken", name->getCStringNoCopy(), (unsigned)value);
                }
                if (l++ < 6 || l % 1000 == 0) XIFBLOG("backlight: %s = %u repeated, unchanged [%u]", name->getCStringNoCopy(), (unsigned)value, l);
                return true;
            }
            lastLin = value;
            v = (uint32_t)((uint64_t)(value > lmax ? lmax : value) * XIFB_BL_MAX / lmax);
            static unsigned k; if (k++ < 80 || k % 200 == 0) XIFBLOG("backlight: %s = %u/%u (changed) -> %u of %d [%u]", name->getCStringNoCopy(), (unsigned)value, lmax, v, XIFB_BL_MAX, k);
            if (v > 0 && gPanelBlank && gXifbMain) {
                gXifbMain->setPanelBlank(false);
                XIFBLOG("backlight: %s = %u -> panel woken", name->getCStringNoCopy(), (unsigned)v);
            }
            return xifbBlSet(v);
        } else {
            static unsigned m; if (m++ < 40) XIFBLOG("backlight: not ours: %s = %u", name ? name->getCStringNoCopy() : "?", (unsigned)value);
            return false;
        }
        static unsigned n; if (n++ < 40 || n % 200 == 0) XIFBLOG("backlight: %s = %u/%u -> %u of %d [%u]", name->getCStringNoCopy(), (unsigned)value, logMax, v, XIFB_BL_MAX, n);
        if (v > 0 && gPanelBlank && gXifbMain) {
            gXifbMain->setPanelBlank(false);
            XIFBLOG("backlight: %s = %u -> panel woken", name->getCStringNoCopy(), (unsigned)v);
        }
        return xifbBlSet(v);
    }
    bool doDataSet(const OSSymbol *name, OSData *value) override { return false; }
    bool doUpdate() override { return true; }
};
OSDefineMetaClassAndStructors(XeGfxBacklight, IODisplayParameterHandler)
// <auxbl> 0.10.4: IODisplay::start looks for parameter handlers under its own framebuffer for every display, and under
// the "backlight" service only for an AppleBacklightDisplay. A second handler directly under the framebuffer serves the
// panel when macOS made it a plain AppleDisplay.
static void xifbBlAttachHandler(IOService *fb)
{
    static bool done; if (done || xifbBlOff()) return;
    done = true;
    XeGfxBacklight *h = OSTypeAlloc(XeGfxBacklight);
    if (!h) return;
    if (!h->init() || !h->attach(fb)) { h->release(); return; }
    if (!h->start(fb)) { h->detach(fb); h->release(); return; }
    // kept for the life of the framebuffer
}
// </backlight>
