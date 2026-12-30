/*
 * xeflip_core.h -- zero-copy scan-out on the Intel panel for XeGfxAccel (NMX_XEGFX), the hardware half.
 *
 * Today every frame WindowServer composites on the GPU is copied by the CPU into the boot framebuffer (22.5 MiB at
 * 3072x1920), because upstream's zero-copy flip is an NVIDIA display-engine call. The Intel display engine reads the
 * panel through PLANE_SURF, a GGTT address, so it can scan the composited surface directly: map the surface's pages
 * into a GGTT slot once, then point PLANE_SURF at the slot. The write latches at the next vblank (no tearing), so a
 * frame costs one register write. The same two moves XgFbMove makes once at boot (fbreloc_core.h).
 *
 * Slots: XF_SLOTS ranges of 24 MiB, placed by xf_place() in ranges that read all one entry (see there); before that
 * at XF_SLOT_BASE, between XgFbMove's targets 0x40000000 and 0x80000000. i915 places
 * its GGTT objects at the bottom (bottom-up) and just under GUC_GGTT_TOP (PIN_HIGH), and clears every hole to its
 * scratch entry at init, so a slot must read all-scratch before its first use; after that every entry must be scratch
 * or what we wrote, or the slot is abandoned. Entries: present + PAT index 2 (uncached), what i915 gives scanout on MTL.
 *
 * Shared by the accelerator glue (xeflip_glue.inc, kernel) and the host test (test_xeflip.py through xf_test_dll.c).
 * Register offsets as fbreloc_core.h and NMIntelFB (display 14, pipe stride 0x1000).
 */
#ifndef XEFLIP_CORE_H
#define XEFLIP_CORE_H

typedef unsigned long long xf_u64;
typedef unsigned int xf_u32;
typedef unsigned char xf_u8;

#define XF_SLOTS		4
#define XF_SLOT_BASE		0x50000000u
#define XF_SLOT_STRIDE		0x02800000u		/* 40 MiB; supports up to 3840x2400 HiDPI (35.16 MiB) zero-copy */
#define XF_SLOT_PAGES		(XF_SLOT_STRIDE >> 12)
#define XF_GSM			0x800000u		/* GGTT entries at BAR0 + 8 MiB, 8 bytes each */
#define XF_PTE_FLAGS		(1ull | (1ull << 53))	/* present, PAT index 2 */
#define XF_PTE_ADDR		0x00003ffffffff000ull	/* address bits of an entry */
/* bits that are zero in every entry i915 or the firmware writes (2-11, 46-51, 54-63; 52-53 are the PAT index). The
 * GGTT outside i915's objects holds stale memory in this boot (2026-11-03, ggtt-peek.py: random 64-bit values from
 * 0x81680000 up), which passes this test with odds of about 2^-27 per entry. */
#define XF_PTE_MBZ		0xffcfc00000000ffcull
static inline int xf_pte_real(xf_u64 v) { return (v & 1) && !(v & XF_PTE_MBZ); }

#define XF_TRANSCONF(p)		(0x70008u + (xf_u32)(p) * 0x1000u)
#define XF_CDCLK_CTL		0x46000u
#define XF_TRANS_HTOTAL(p)	(0x60000u + (xf_u32)(p) * 0x1000u)
#define XF_TRANS_VTOTAL(p)	(0x6000cu + (xf_u32)(p) * 0x1000u)
#define XF_FRMCOUNT(p)		(0x70040u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_CTL(p)		(0x70180u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_STRIDE(p)	(0x70188u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_SIZE(p)	(0x70190u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_SURF(p)	(0x7019cu + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_SURFLIVE(p)	(0x701acu + (xf_u32)(p) * 0x1000u)
#define XF_PIPE_DSL(p)		(0x70000u + (xf_u32)(p) * 0x1000u)
#define XF_PIPE_SRCSZ(p)	(0x6001cu + (xf_u32)(p) * 0x1000u)
#define XF_PIPE_MISC(p)		(0x70030u + (xf_u32)(p) * 0x1000u)
#define XF_PIPE_MISC_DITHER_EN	(1u << 4)
#define XF_PLANE_CTL_FMT_MASK	(0x1fu << 23)
#define XF_PLANE_CTL_FMT_XRGB8888	(8u << 23)
#define XF_PLANE_CTL_FMT_XRGB2101010	(4u << 23)
#define XF_PLANE_POS(p)		(0x7018cu + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_WM(p, l)	(0x70240u + (xf_u32)(p) * 0x1000u + (xf_u32)(l) * 4u)
#define XF_PLANE_WM_SAGV(p)	(0x70258u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_WM_SAGV_TR(p)	(0x7025cu + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_WM_TRANS(p)	(0x70268u + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_BUF_CFG(p)	(0x7027cu + (xf_u32)(p) * 0x1000u)
#define XF_PLANE_WM_EN		(1u << 31)
#define XF_PLANE_WM_LINES_SHIFT	14u
#define XF_PLANE_WM_LINES_MASK	(0x1fffu << 14)
#define XF_PLANE_WM_BLOCKS_MASK	0x1fffu
#define XF_PS_WIN_POS(p)	(0x68170u + (xf_u32)(p) * 0x800u)
#define XF_PS_WIN_SZ(p)		(0x68174u + (xf_u32)(p) * 0x800u)
#define XF_PS_CTRL(p)		(0x68180u + (xf_u32)(p) * 0x800u)
#define XF_PS_VPHASE(p)		(0x68188u + (xf_u32)(p) * 0x800u)
#define XF_PS_HPHASE(p)		(0x68194u + (xf_u32)(p) * 0x800u)
#define XF_PS_CTRL_PLANE1	((1u << 31) | (1u << 25))
#define XF_GFX_FLSH_CNTL	0x101008u		/* GGTT TLB invalidate */
#define XF_GUC_TLB_INV		0xcee8u			/* GuC is on: its TLB too, as the accelerator's fb_pat does */

/* why a frame is not flipped (the glue counts these) */
enum {
	XF_OK = 0,
	XF_NO_PIPE = -1,	/* no enabled pipe shows a plane of this size */
	XF_PLANE_FMT = -2,	/* the plane is not linear XRGB8888 */
	XF_PITCH = -3,		/* the surface's row pitch is not the plane's stride */
	XF_NO_SLOT = -4,	/* every slot is dead or the one on screen */
	XF_SLOT_BUSY = -5,	/* the slot's range holds entries that are neither scratch nor ours: abandoned */
	XF_TOO_BIG = -6,	/* more pages than a slot holds */
	XF_NO_LATCH = -7,	/* the panel did not take the slot; the boot surface was put back */
};

struct xf_slot {
	xf_u64 key;		/* the surface's identity (the glue uses its memory descriptor); 0 = unmapped */
	xf_u64 lru;
	xf_u32 pages;		/* entries we wrote last time */
	int state;		/* 0 never checked, 1 usable, 2 abandoned */
	xf_u64 clear;		/* what an entry we no longer use goes back to: scratch, or 0 in a range of stale data */
};

struct xf {
	volatile xf_u8 *bar;
	xf_u64 (*pte)[XF_SLOT_PAGES];	/* XF_SLOTS rows: what we wrote into each slot */
	xf_u64 scratch;			/* i915's scratch entry, read from the first slot range checked */
	int scratch_known;
	int pipe;
	xf_u32 boot;			/* the boot framebuffer's GGTT address (PLANE_SURF before the first flip) */
	xf_u32 front;			/* what PLANE_SURF shows now: boot or a slot */
	xf_u64 tick;
	struct xf_slot s[XF_SLOTS];
	xf_u32 base[XF_SLOTS];		/* GGTT address of each slot once xf_place() ran; 0 = no usable range */
	int placed;
	xf_u32 panel_w, panel_h, boot_stride, cur_w, cur_h, cur_pitch;
	xf_u32 boot_ctl, boot_pipe_misc;
	xf_u32 boot_wm[6], boot_wm_sagv, boot_wm_sagv_tr, boot_wm_trans, boot_buf_cfg;
	int scaler_on, cur_10bit, wm_saved;
};

/* the kernel sleeps here (IOSleep), the host test advances its fake panel */
#ifndef XF_PAUSE
#define XF_PAUSE(x) do { (void)(x); } while (0)
#endif
static void (*xf_poll_hook)(volatile xf_u8 *bar);

static inline xf_u32 xf_rd(volatile xf_u8 *bar, xf_u32 off) { return *(volatile xf_u32 *)(bar + off); }
static inline void xf_wr(volatile xf_u8 *bar, xf_u32 off, xf_u32 v) { *(volatile xf_u32 *)(bar + off) = v; }
static inline volatile xf_u64 *xf_gtt(volatile xf_u8 *bar) { return (volatile xf_u64 *)(bar + XF_GSM); }
static inline xf_u32 xf_slot_addr(const struct xf *x, int i)
{
	return x->placed ? x->base[i] : XF_SLOT_BASE + (xf_u32)i * XF_SLOT_STRIDE;
}
/* the slot whose range starts at addr, or -1 */
static inline int xf_slot_of(const struct xf *x, xf_u32 addr)
{
	int i;

	for (i = 0; i < XF_SLOTS; i++)
		if (xf_slot_addr(x, i) == addr && (!x->placed || x->base[i]))
			return i;
	return -1;
}

/* validate an explicit pipe index p (0..3) and read its native geometry */
static int xf_pipe_for(volatile xf_u8 *bar, int p, xf_u32 *pw_out, xf_u32 *ph_out, xf_u32 *pitch_out)
{
	if (!bar || p < 0 || p >= 4)
		return XF_NO_PIPE;
	xf_u32 ctl = xf_rd(bar, XF_PLANE_CTL(p));
	xf_u32 srcs = xf_rd(bar, XF_PIPE_SRCSZ(p));
	xf_u32 pw = ((srcs >> 16) & 0xffffu) + 1u;
	xf_u32 ph = (srcs & 0xffffu) + 1u;
	xf_u32 stride = (xf_rd(bar, XF_PLANE_STRIDE(p)) & 0x7ffu) * 64u;
	if (!(xf_rd(bar, XF_TRANSCONF(p)) & 0x80000000u) || !(ctl & 0x80000000u))
		return XF_NO_PIPE;
	xf_u32 fmt = (ctl >> 23) & 0x1fu;
	if ((fmt != 8u && fmt != 4u) || ((ctl >> 10) & 0x7u) != 0)
		return XF_PLANE_FMT;
	if (pw < 640u || ph < 480u || stride < 4u * pw)
		return XF_NO_PIPE;
	if (pw_out) *pw_out = pw;
	if (ph_out) *ph_out = ph;
	if (pitch_out) *pitch_out = stride;
	return p;
}

/* find an enabled pipe with linear XRGB8888 primary plane and read its native geometry */
static int xf_pipe_native(volatile xf_u8 *bar, xf_u32 *pw_out, xf_u32 *ph_out, xf_u32 *pitch_out)
{
	int p, why = XF_NO_PIPE;

	for (p = 0; p < 4; p++) {
		xf_u32 ctl = xf_rd(bar, XF_PLANE_CTL(p));
		xf_u32 srcs = xf_rd(bar, XF_PIPE_SRCSZ(p));
		xf_u32 pw = ((srcs >> 16) & 0xffffu) + 1u;
		xf_u32 ph = (srcs & 0xffffu) + 1u;
		xf_u32 stride = (xf_rd(bar, XF_PLANE_STRIDE(p)) & 0x7ffu) * 64u;
		if (!(xf_rd(bar, XF_TRANSCONF(p)) & 0x80000000u) || !(ctl & 0x80000000u))
			continue;
		xf_u32 fmt = (ctl >> 23) & 0x1fu;
		if ((fmt != 8u && fmt != 4u) || ((ctl >> 10) & 0x7u) != 0) {
			why = XF_PLANE_FMT;
			continue;
		}
		if (pw >= 640u && ph >= 480u && stride >= 4u * pw) {
			if (pw_out) *pw_out = pw;
			if (ph_out) *ph_out = ph;
			if (pitch_out) *pitch_out = stride;
			return p;
		}
	}
	return why;
}

static inline xf_u32 xf_scaler_phase(xf_u32 src, xf_u32 dst)
{
	xf_u64 scale = dst ? (((xf_u64)src << 16) / dst) : 0x10000ull;
	long long phase = -0x8000ll + (long long)(scale >> 1);
	xf_u32 trip = 0u;

	if (phase < -0x8000ll)
		phase = -0x8000ll;
	else if (phase > 0x18000ll)
		phase = 0x18000ll;
	if (phase < 0)
		phase += 0x10000ll;
	else
		trip = 1u;	/* PS_PHASE_TRIP */
	return (((xf_u32)phase >> 2) & (0x7fffu << 1)) | trip;
}

static inline void xf_evade_vblank(volatile xf_u8 *bar, int p, xf_u32 panel_h)
{
	xf_u32 lo, n;

	if (!bar || p < 0 || p >= 4 || panel_h <= 120u)
		return;
	lo = panel_h - 80u;
	for (n = 0; n < 4000u; n++) {
		if ((xf_rd(bar, XF_PIPE_DSL(p)) & 0x1fffu) < lo)
			break;
		if (xf_poll_hook)
			xf_poll_hook(bar);
#if defined(__x86_64__)
		__asm__ volatile("pause");
#endif
	}
}

static void xf_save_boot_wm(struct xf *x)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe, l;

	if (!bar || p < 0 || p >= 4 || x->wm_saved)
		return;
	for (l = 0; l < 6; l++)
		x->boot_wm[l] = xf_rd(bar, XF_PLANE_WM(p, l));
	x->boot_wm_sagv = xf_rd(bar, XF_PLANE_WM_SAGV(p));
	x->boot_wm_sagv_tr = xf_rd(bar, XF_PLANE_WM_SAGV_TR(p));
	x->boot_wm_trans = xf_rd(bar, XF_PLANE_WM_TRANS(p));
	x->boot_buf_cfg = xf_rd(bar, XF_PLANE_BUF_CFG(p));
	x->wm_saved = 1;
}

static void xf_restore_boot_wm(struct xf *x)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe, l;

	if (!bar || p < 0 || p >= 4 || !x->wm_saved)
		return;
	for (l = 0; l < 6; l++)
		xf_wr(bar, XF_PLANE_WM(p, l), x->boot_wm[l]);
	xf_wr(bar, XF_PLANE_WM_SAGV(p), x->boot_wm_sagv);
	xf_wr(bar, XF_PLANE_WM_SAGV_TR(p), x->boot_wm_sagv_tr);
	xf_wr(bar, XF_PLANE_WM_TRANS(p), x->boot_wm_trans);
}

static void xf_apply_scaler_wm(struct xf *x, xf_u32 src_w, xf_u32 src_h)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe, l;
	xf_u32 ddb_start, ddb_end, ddb_blocks, blocks, lines, max_blocks;
	xf_u64 num, den;

	if (!bar || p < 0 || p >= 4 || !x->wm_saved || !x->panel_w || !x->panel_h)
		return;
	if (!(x->boot_wm[0] & XF_PLANE_WM_EN))
		return;
	ddb_start = x->boot_buf_cfg & 0xfffu;
	ddb_end = (x->boot_buf_cfg >> 16) & 0xfffu;
	ddb_blocks = (ddb_end >= ddb_start) ? (ddb_end - ddb_start + 1u) : 0u;
	if (!ddb_blocks)
		return;
	for (l = 1; l < 6; l++)
		xf_wr(bar, XF_PLANE_WM(p, l), 0);
	xf_wr(bar, XF_PLANE_WM_SAGV(p), 0);
	xf_wr(bar, XF_PLANE_WM_SAGV_TR(p), 0);
	xf_wr(bar, XF_PLANE_WM_TRANS(p), 0);
	blocks = x->boot_wm[0] & XF_PLANE_WM_BLOCKS_MASK;
	lines = (x->boot_wm[0] & XF_PLANE_WM_LINES_MASK) >> XF_PLANE_WM_LINES_SHIFT;
	num = (xf_u64)(src_w > x->panel_w ? src_w : x->panel_w) * (xf_u64)(src_h > x->panel_h ? src_h : x->panel_h);
	den = (xf_u64)x->panel_w * (xf_u64)x->panel_h;
	blocks = (xf_u32)((blocks * num + den - 1ull) / den) + 4u;
	max_blocks = (ddb_blocks > 4u) ? (ddb_blocks - 4u) : ddb_blocks;
	if (max_blocks > XF_PLANE_WM_BLOCKS_MASK)
		max_blocks = XF_PLANE_WM_BLOCKS_MASK;
	if (blocks > max_blocks)
		blocks = max_blocks;
	if (src_h > x->panel_h)
		lines = (xf_u32)(((xf_u64)lines * src_h + x->panel_h - 1ull) / x->panel_h);
	lines += 2u;
	if (lines > 31u)
		lines = 31u;
	xf_wr(bar, XF_PLANE_WM(p, 0),
	      (x->boot_wm[0] & (XF_PLANE_WM_EN | (3u << 29))) |
	      (lines << XF_PLANE_WM_LINES_SHIFT) | blocks);
}

static inline int xf_scaler_cdclk_ok(volatile xf_u8 *bar, int p, xf_u32 src_w, xf_u32 src_h, xf_u32 pw, xf_u32 ph)
{
	xf_u32 cdclk_ctl = xf_rd(bar, XF_CDCLK_CTL);
	xf_u32 cdclk_khz = ((cdclk_ctl & 0x7ffu) + 2u) * 500u;
	xf_u32 htotal = ((xf_rd(bar, XF_TRANS_HTOTAL(p)) >> 16) & 0x1fffu) + 1u;
	xf_u32 vtotal = ((xf_rd(bar, XF_TRANS_VTOTAL(p)) >> 16) & 0x1fffu) + 1u;
	xf_u64 req_khz;

	if (cdclk_khz < 100000u || cdclk_khz > 1000000u || htotal < pw || vtotal < ph)
		return 0;
	req_khz = ((xf_u64)htotal * (xf_u64)vtotal * 165ull) / 1000ull;
	if (src_w > pw)
		req_khz = (req_khz * src_w + pw - 1u) / pw;
	if (src_h > ph)
		req_khz = (req_khz * src_h + ph - 1u) / ph;
	return req_khz <= ((xf_u64)cdclk_khz * 2ull * 95ull) / 100ull;
}

/* the pipe that shows a linear XRGB8888 plane matching (w,h,pitch) or scalable via Display 14 plane scaler */
static int xf_pipe_find(volatile xf_u8 *bar, xf_u32 w, xf_u32 h, xf_u32 pitch, int allow_scale)
{
	int p, why = XF_NO_PIPE;

	for (p = 0; p < 4; p++) {
		xf_u32 ctl = xf_rd(bar, XF_PLANE_CTL(p));
		xf_u32 srcs = xf_rd(bar, XF_PIPE_SRCSZ(p));
		xf_u32 pw = ((srcs >> 16) & 0xffffu) + 1u;
		xf_u32 ph = (srcs & 0xffffu) + 1u;
		if (!(xf_rd(bar, XF_TRANSCONF(p)) & 0x80000000u) || !(ctl & 0x80000000u))
			continue;
		xf_u32 fmt = (ctl >> 23) & 0x1fu;
		if ((fmt != 8u && fmt != 4u) || ((ctl >> 10) & 0x7u) != 0) {
			why = XF_PLANE_FMT;
			continue;
		}
		if (w == pw && h == ph) {
			if ((xf_rd(bar, XF_PLANE_STRIDE(p)) & 0x7ffu) * 64u == pitch)
				return p;
			if (allow_scale && (pitch & 63u) == 0 && (pitch / 64u) <= 0x7ffu &&
			    xf_scaler_cdclk_ok(bar, p, w, h, pw, ph))
				return p;
			why = XF_PITCH;
			continue;
		}
		if (allow_scale && pw >= 640u && ph >= 480u &&
		    w >= 640u && h >= 480u && w <= 3840u && h <= 2400u &&
		    (pitch & 63u) == 0 && (pitch / 64u) <= 0x7ffu &&
		    xf_scaler_cdclk_ok(bar, p, w, h, pw, ph))
			return p;
	}
	return why;
}

/* the slot already holding this surface, or -1 */
static int xf_lookup(struct xf *x, xf_u64 key)
{
	int i;

	for (i = 0; i < XF_SLOTS; i++)
		if (key && x->s[i].key == key && x->s[i].state == 1) {
			x->s[i].lru = ++x->tick;
			return i;
		}
	return -1;
}

/* a slot for a new surface: never the one on screen, never an abandoned one; the least recently used */
static int xf_pick(struct xf *x)
{
	int i, best = -1;
	xf_u32 live = 0;

	if (x->bar && x->pipe >= 0 && x->pipe < 4)
		live = xf_rd(x->bar, XF_PLANE_SURFLIVE(x->pipe)) & ~0xfffu;
	for (i = 0; i < XF_SLOTS; i++) {
		xf_u32 addr = xf_slot_addr(x, i);
		if (x->s[i].state == 2 || addr == x->front || (live && addr == live))
			continue;
		if (best < 0 || x->s[i].lru < x->s[best].lru)
			best = i;
	}
	return best;
}

static void xf_tlb_flush(volatile xf_u8 *bar)
{
	xf_wr(bar, XF_GFX_FLSH_CNTL, 1);
	(void)xf_rd(bar, XF_GFX_FLSH_CNTL);
	xf_wr(bar, XF_GUC_TLB_INV, 1);
}

/*
 * Point slot i at the n pages in phys[] (4 KiB aligned physical addresses) for surface key. The slot's range is checked
 * first: all one entry the first time (i915's scratch), afterwards each entry scratch or what we wrote. Entries past n
 * that we wrote before go back to scratch.
 */
static int xf_map(struct xf *x, int i, xf_u64 key, const xf_u64 *phys, xf_u32 n)
{
	volatile xf_u64 *g = xf_gtt(x->bar) + (xf_slot_addr(x, i) >> 12);
	struct xf_slot *sl = &x->s[i];
	xf_u64 *mine = x->pte[i];
	xf_u32 j;

	if (n > XF_SLOT_PAGES)
		return XF_TOO_BIG;
	if (sl->state == 0) {
		xf_u64 first = g[0];
		int uniform = 1;
		for (j = 1; j < XF_SLOT_PAGES && uniform; j++)
			if (g[j] != first)
				uniform = 0;
		if (uniform && (!x->scratch_known || first == x->scratch)) {
			x->scratch = first;
			x->scratch_known = 1;
			sl->clear = first;
		} else {
			/* stale data: free only when no entry is a real mapping; what is there now counts as ours */
			for (j = 0; j < XF_SLOT_PAGES; j++)
				if (xf_pte_real(g[j])) {
					sl->state = 2;
					return XF_SLOT_BUSY;
				}
			sl->clear = 0;
		}
		for (j = 0; j < XF_SLOT_PAGES; j++)
			mine[j] = g[j];
		sl->pages = 0;
		sl->state = 1;
	}
	for (j = 0; j < XF_SLOT_PAGES; j++)
		if (g[j] != mine[j] && g[j] != sl->clear) {
			sl->state = 2;
			sl->key = 0;
			return XF_SLOT_BUSY;
		}
	for (j = 0; j < n; j++) {
		mine[j] = (phys[j] & XF_PTE_ADDR) | XF_PTE_FLAGS;
		g[j] = mine[j];
	}
	for (; j < sl->pages; j++) {
		mine[j] = sl->clear;
		g[j] = sl->clear;
	}
	(void)g[n ? n - 1 : 0];		/* posting read */
	xf_tlb_flush(x->bar);
	sl->pages = n;
	sl->key = key;
	sl->lru = ++x->tick;
	return XF_OK;
}

/* PLANE_SURF := surf (its low flag bits kept); 1 when SURFLIVE shows it within a few frames */
static int xf_show(struct xf *x, xf_u32 surf)
{
	volatile xf_u8 *bar = x->bar;
	xf_u32 reg = xf_rd(bar, XF_PLANE_SURF(x->pipe)), f0, n;

	xf_wr(bar, XF_PLANE_SURF(x->pipe), surf | (reg & 0xfffu));
	f0 = xf_rd(bar, XF_FRMCOUNT(x->pipe));
	for (n = 0; n < 200u; n++) {
		if (xf_poll_hook)
			xf_poll_hook(bar);
		if ((xf_rd(bar, XF_PLANE_SURFLIVE(x->pipe)) & ~0xfffu) == surf)
			return 1;
		if (xf_rd(bar, XF_FRMCOUNT(x->pipe)) - f0 > 3)
			break;
		XF_PAUSE(n);
	}
	return (xf_rd(bar, XF_PLANE_SURFLIVE(x->pipe)) & ~0xfffu) == surf;
}

static void xf_apply_plane_fmt(struct xf *x, int is10)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe;
	xf_u32 ctl, new_ctl, misc;

	if (!bar || p < 0 || p >= 4)
		return;
	ctl = xf_rd(bar, XF_PLANE_CTL(p));
	new_ctl = (ctl & ~XF_PLANE_CTL_FMT_MASK) | (is10 ? XF_PLANE_CTL_FMT_XRGB2101010 : XF_PLANE_CTL_FMT_XRGB8888);
	if (new_ctl != ctl)
		xf_wr(bar, XF_PLANE_CTL(p), new_ctl);
	misc = is10 ? (x->boot_pipe_misc | XF_PIPE_MISC_DITHER_EN) : x->boot_pipe_misc;
	if (xf_rd(bar, XF_PIPE_MISC(p)) != misc)
		xf_wr(bar, XF_PIPE_MISC(p), misc);
	x->cur_10bit = is10 ? 1 : 0;
}

static void xf_restore_native_plane(struct xf *x)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe;

	if (!bar || !x->panel_w || !x->panel_h)
		return;
	xf_evade_vblank(bar, p, x->panel_h);
	xf_wr(bar, XF_PS_CTRL(p), 0);
	xf_wr(bar, XF_PS_WIN_POS(p), 0);
	xf_wr(bar, XF_PS_WIN_SZ(p), 0);
	xf_restore_boot_wm(x);
	xf_apply_plane_fmt(x, (((x->boot_ctl >> 23) & 0x1fu) == 4u) ? 1 : 0);
	xf_wr(bar, XF_PLANE_STRIDE(p), x->boot_stride);
	xf_wr(bar, XF_PLANE_POS(p), 0);
	xf_wr(bar, XF_PLANE_SIZE(p), ((x->panel_h - 1u) << 16) | (x->panel_w - 1u));
	x->scaler_on = 0;
	x->cur_w = x->panel_w;
	x->cur_h = x->panel_h;
	x->cur_pitch = (x->boot_stride & 0x7ffu) * 64u;
}

/* show slot i at (src_w x src_h, src_pitch) with Display 14 plane scaler when scaled */
static int xf_flip_scaled(struct xf *x, int i, xf_u32 src_w, xf_u32 src_h, xf_u32 src_pitch, int is10)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe;
	xf_u32 want = xf_slot_addr(x, i);
	int need_scale;

	if (!x->boot) {
		xf_u32 srcs = xf_rd(bar, XF_PIPE_SRCSZ(p));
		x->boot = xf_rd(bar, XF_PLANE_SURF(p)) & ~0xfffu;
		x->boot_stride = xf_rd(bar, XF_PLANE_STRIDE(p));
		x->boot_ctl = xf_rd(bar, XF_PLANE_CTL(p));
		x->boot_pipe_misc = xf_rd(bar, XF_PIPE_MISC(p));
		x->cur_10bit = (((x->boot_ctl >> 23) & 0x1fu) == 4u);
		x->panel_w = ((srcs >> 16) & 0xffffu) + 1u;
		x->panel_h = (srcs & 0xffffu) + 1u;
		x->cur_w = x->panel_w;
		x->cur_h = x->panel_h;
		x->cur_pitch = (x->boot_stride & 0x7ffu) * 64u;
		xf_save_boot_wm(x);
	}
	need_scale = (src_w != x->panel_w || src_h != x->panel_h);
	if (x->front == want && x->cur_w == src_w && x->cur_h == src_h &&
	    x->cur_pitch == src_pitch && x->scaler_on == need_scale && x->cur_10bit == (is10 ? 1 : 0))
		return XF_OK;
	if (x->cur_10bit != (is10 ? 1 : 0))
		xf_apply_plane_fmt(x, is10);
	if (x->cur_w != src_w || x->cur_h != src_h || x->cur_pitch != src_pitch || x->scaler_on != need_scale) {
		xf_evade_vblank(bar, p, x->panel_h);
		if (need_scale && (src_w > x->panel_w || src_h > x->panel_h))
			xf_apply_scaler_wm(x, src_w, src_h);
		else if (need_scale || x->scaler_on)
			xf_restore_boot_wm(x);
		xf_wr(bar, XF_PLANE_STRIDE(p), (x->boot_stride & ~0xfffu) | ((src_pitch / 64u) & 0x7ffu));
		xf_wr(bar, XF_PLANE_POS(p), 0);
		xf_wr(bar, XF_PLANE_SIZE(p), ((src_h - 1u) << 16) | (src_w - 1u));
		if (need_scale) {
			xf_wr(bar, XF_PS_CTRL(p), XF_PS_CTRL_PLANE1);
			xf_wr(bar, XF_PS_VPHASE(p), xf_scaler_phase(src_h, x->panel_h));
			xf_wr(bar, XF_PS_HPHASE(p), xf_scaler_phase(src_w, x->panel_w));
			xf_wr(bar, XF_PS_WIN_POS(p), 0);
			xf_wr(bar, XF_PS_WIN_SZ(p), (x->panel_w << 16) | x->panel_h);
		} else if (x->scaler_on) {
			xf_wr(bar, XF_PS_CTRL(p), 0);
			xf_wr(bar, XF_PS_WIN_POS(p), 0);
			xf_wr(bar, XF_PS_WIN_SZ(p), 0);
		}
	}
	if (xf_show(x, want)) {
		x->front = want;
		x->cur_w = src_w;
		x->cur_h = src_h;
		x->cur_pitch = src_pitch;
		x->scaler_on = need_scale;
		x->s[i].lru = ++x->tick;
		return XF_OK;
	}
	xf_restore_native_plane(x);
	if (xf_show(x, x->boot))
		x->front = x->boot;
	return XF_NO_LATCH;
}

/* Lock-free non-blocking flip when plane geometry/scaler is already configured: latches at next vblank */
static int xf_flip_async(struct xf *x, int i)
{
	volatile xf_u8 *bar = x->bar;
	int p = x->pipe;
	xf_u32 want = xf_slot_addr(x, i);
	xf_u32 reg = xf_rd(bar, XF_PLANE_SURF(p));

	xf_wr(bar, XF_PLANE_SURF(p), want | (reg & 0xfffu));
	(void)xf_rd(bar, XF_PLANE_SURF(p));
	x->front = want;
	x->s[i].lru = ++x->tick;
	return XF_OK;
}

/* back to the boot framebuffer; 1 when the panel took it (or was there) */
static int xf_home(struct xf *x)
{
	if (!x->boot || !x->bar)
		return 1;
	if (x->front == x->boot && !x->scaler_on && !x->cur_10bit &&
	    (!x->panel_w || (x->cur_w == x->panel_w && x->cur_h == x->panel_h && x->cur_pitch == (x->boot_stride & 0x7ffu) * 64u)))
		return 1;
	if (x->scaler_on || x->cur_10bit || (x->panel_w && (x->cur_w != x->panel_w || x->cur_h != x->panel_h || x->cur_pitch != (x->boot_stride & 0x7ffu) * 64u)))
		xf_restore_native_plane(x);
	if (!xf_show(x, x->boot))
		return 0;
	x->front = x->boot;
	return 1;
}

/*
 * Place the slots (2026-11-03: the fixed ranges at 0x50000000 read as in use, all four were abandoned, nothing was
 * flipped). The free ranges are found, not assumed. Every XF_SLOT_STRIDE step from XF_PLACE_LO to XF_PLACE_HI (i915's
 * objects at both ends stay out; the framebuffer has real entries) is free when its entries all read one value -- the
 * value most such ranges hold is i915's scratch -- or when none of them is a real mapping (xf_pte_real): this i915
 * leaves stale memory in the holes. The slots go to the free ranges nearest XF_PLACE_MID, the farthest from both ends.
 * Only while the boot framebuffer is on screen. Returns the slots placed (the rest are abandoned), -1 when a slot is
 * shown. map[64] gets one character per 64 MiB of the 4 GiB GGTT from 64 samples: '.' all scratch, '~' no real entry
 * (stale data), '#' real entries, 's' a slot.
 */
#define XF_PLACE_LO		0x08000000u
#define XF_PLACE_HI		0xfa000000u
#define XF_PLACE_MID		0xb8000000u
#define XF_PLACE_MAX		((XF_PLACE_HI - XF_PLACE_LO) / XF_SLOT_STRIDE)
#define XF_MAP_CHUNKS		64
static int xf_place_avoid(struct xf *x, const xf_u32 *avoid_bases, int navoid,
			  char map[XF_MAP_CHUNKS + 1], int *cand_out, int *free_out)
{
	volatile xf_u64 *g = xf_gtt(x->bar);
	xf_u64 val[8];
	int cnt[8], nv = 0, best = -1, nfree = 0, placed = 0, i, k;
	static xf_u64 cval[XF_PLACE_MAX];
	static unsigned char kind[XF_PLACE_MAX];	/* 0 in use, 1 uniform, 2 no real entry */

	if (x->boot && x->front != x->boot)
		return -1;
	for (k = 0; k < (int)XF_PLACE_MAX; k++) {
		xf_u32 base = XF_PLACE_LO + (xf_u32)k * XF_SLOT_STRIDE;
		xf_u32 first = base >> 12, j;
		int skip = 0;
		for (i = 0; i < navoid; i++)
			if (avoid_bases[i] && avoid_bases[i] == base)
				skip = 1;
		if (skip) {
			kind[k] = 0;
			cval[k] = 0;
			continue;
		}
		xf_u64 v = g[first];
		int uniform = 1, real = xf_pte_real(v);
		for (j = 1; j < XF_SLOT_PAGES; j++) {
			xf_u64 e = g[first + j];
			if (e != v)
				uniform = 0;
			if (xf_pte_real(e))
				real = 1;
			if (!uniform && real)
				break;
		}
		kind[k] = uniform ? 1 : real ? 0 : 2;
		cval[k] = v;
		if (!uniform)
			continue;
		for (i = 0; i < nv && val[i] != v; i++)
			;
		if (i == nv && nv < 8) {
			val[nv] = v;
			cnt[nv++] = 0;
		}
		if (i < nv)
			cnt[i]++;
	}
	for (i = 0; i < nv; i++)
		if (best < 0 || cnt[i] > cnt[best])
			best = i;
	if (best >= 0) {
		x->scratch = val[best];
		x->scratch_known = 1;
	}
	for (k = 0; k < (int)XF_PLACE_MAX; k++) {
		if (kind[k] == 1 && !(best >= 0 && cval[k] == val[best]) && xf_pte_real(cval[k]))
			kind[k] = 0;		/* one real entry repeated: someone's mapping, not scratch */
		else if (kind[k] == 1 && !(best >= 0 && cval[k] == val[best]))
			kind[k] = 2;
		if (kind[k])
			nfree++;
	}
	for (i = 0; i < XF_SLOTS; i++) {
		x->base[i] = 0;
		x->s[i].key = 0;
		x->s[i].lru = 0;
		x->s[i].pages = 0;
		x->s[i].state = 2;
	}
	/* nearest the middle first: k by distance of its centre from XF_PLACE_MID */
	while (placed < XF_SLOTS) {
		int pick = -1;
		xf_u32 pd = 0;
		for (k = 0; k < (int)XF_PLACE_MAX; k++) {
			xf_u32 c = XF_PLACE_LO + (xf_u32)k * XF_SLOT_STRIDE + XF_SLOT_STRIDE / 2;
			xf_u32 d = c > XF_PLACE_MID ? c - XF_PLACE_MID : XF_PLACE_MID - c;
			if (!kind[k])
				continue;
			for (i = 0; i < placed; i++)
				if (x->base[i] == XF_PLACE_LO + (xf_u32)k * XF_SLOT_STRIDE)
					break;
			if (i < placed)
				continue;
			if (pick < 0 || d < pd) {
				pick = k;
				pd = d;
			}
		}
		if (pick < 0)
			break;
		x->base[placed] = XF_PLACE_LO + (xf_u32)pick * XF_SLOT_STRIDE;
		x->s[placed].state = 0;
		placed++;
	}
	x->placed = 1;
	if (map) {
		for (k = 0; k < XF_MAP_CHUNKS; k++) {
			xf_u32 e0 = (xf_u32)k << 14, j;	/* 64 MiB = 16384 entries */
			xf_u64 v = g[e0];
			int uniform = 1, real = xf_pte_real(v);
			char c;
			for (j = 1; j < 64; j++) {
				xf_u64 e = g[e0 + j * 256u];
				if (e != v)
					uniform = 0;
				if (xf_pte_real(e))
					real = 1;
			}
			c = (uniform && best >= 0 && v == val[best]) ? '.' : real ? '#' : '~';
			for (i = 0; i < placed; i++)
				if ((x->base[i] >> 26) == (xf_u32)k)
					c = 's';
			map[k] = c;
		}
		map[XF_MAP_CHUNKS] = 0;
	}
	if (cand_out)
		*cand_out = (int)XF_PLACE_MAX;
	if (free_out)
		*free_out = nfree;
	return placed;
}

static int xf_place(struct xf *x, char map[XF_MAP_CHUNKS + 1], int *cand_out, int *free_out)
{
	return xf_place_avoid(x, 0, 0, map, cand_out, free_out);
}

/* forget every slot's surface (the glue releases them); the ranges stay ours */
static void xf_forget(struct xf *x)
{
	int i;

	for (i = 0; i < XF_SLOTS; i++)
		x->s[i].key = 0;
}

#endif
