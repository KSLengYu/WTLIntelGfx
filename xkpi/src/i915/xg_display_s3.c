// SPDX-License-Identifier: MIT
/*
 * XeGfx Display 14 (MTL/ARL) internal eDP S3 suspend/resume helper.
 *
 * Snapshots the lit firmware GOP display pipeline (Pipe A, Port A, C10 PHY,
 * DPCD link & TCON backlight params, and GOP framebuffer GGTT PTEs) once at
 * stage 4 before xeflip/LRR touch it, then replays the full Display 14 cold
 * bring-up + eDP 1.4 link training sequence after ACPI S3 wake (where BIOS
 * leaves the entire display engine powered off).
 *
 * <wtl> project: xegfx | author: watchthelight </wtl>
 */
#include <linux/pci.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/string.h>

#include "i915_drv.h"
#include "gt/intel_gt.h"
#include "gt/intel_gtt.h"

#include "xg_i915.h"

/* Display 14 (MTL/ARL) register offsets */
#define D_FUSE_STATUS		0x42000u
#define D_MBUS_CTL		0x4438cu
#define D_DE_PIPE_IMR_A		0x44404u
#define D_DE_PIPE_IIR_A		0x44408u
#define D_DE_PIPE_IER_A		0x4440cu
#define D_DE_PIPE_UNDERRUN	(1u << 31)
#define D_DBUF_CTL_S1		0x44fe8u
#define D_DBUF_CTL_S0		0x45008u
#define D_MBUS_ABOX_CTL0	0x45038u
#define D_MBUS_ABOX_CTL1	0x45048u
#define D_MBUS_ABOX_CTL2	0x4504cu
#define D_BW_BUDDY0_CTL		0x45130u
#define D_BW_BUDDY0_PAGE_MASK	0x45134u
#define D_BW_BUDDY1_CTL		0x45140u
#define D_BW_BUDDY1_PAGE_MASK	0x45144u
#define D_PMDEMAND_REQ0		0x45230u
#define D_PMDEMAND_REQ1		0x45234u
#define D_WM_LINETIME_A		0x45270u
#define D_PWR_WELL_CTL2		0x45404u
#define D_DC_STATE_EN		0x45504u
#define D_CDCLK_CTL		0x46000u
#define D_CDCLK_SQUASH_CTL	0x46008u
#define D_CDCLK_PLL_ENABLE	0x46070u
#define D_TRANS_CLK_SEL_A	0x46140u
#define D_NDE_RSTWRN_OPT	0x46408u
#define D_GEN8_CHICKEN_DCPR_1	0x46430u
#define D_PIPE_CSC_MODE_A	0x49028u

#define D_HTOTAL_A		0x60000u
#define D_HBLANK_A		0x60004u
#define D_HSYNC_A		0x60008u
#define D_VTOTAL_A		0x6000cu
#define D_VBLANK_A		0x60010u
#define D_VSYNC_A		0x60014u
#define D_PIPE_SRCSZ_A		0x6001cu
#define D_PIPE_DATA_M1_A	0x60030u
#define D_PIPE_DATA_N1_A	0x60034u
#define D_PIPE_LINK_M1_A	0x60040u
#define D_PIPE_LINK_N1_A	0x60044u

#define D_TRANS_DDI_FUNC_CTL_A	0x60400u
#define D_TRANS_DDI_FUNC_CTL2_A	0x60404u
#define D_TRANS_MSA_MISC_A	0x60410u
#define D_TRANS_VRR_CTL_A	0x60420u
#define D_TRANS_VRR_VMAX_A	0x60424u
#define D_TRANS_VRR_VMIN_A	0x60428u
#define D_TRANS_VRR_FLIPLINE_A	0x60438u
#define D_MTL_CHICKEN_TRANS_A	0x604e0u
#define D_DP_TP_CTL_A		0x60540u

#define D_DDI_BUF_CTL_A		0x64000u
#define D_PORT_BUF_CTL1_A	0x64004u
#define D_PORT_BUF_CTL2_A	0x64008u
#define D_PORT_BUF_CTL3_A	0x6400cu
#define D_AUX_CTL_A		0x64010u
#define D_AUX_DATA_A		0x64014u
#define D_DDI_CLK_VALFREQ_A	0x64030u
#define D_M2P_MSGBUS_CTL_A(ln)	(0x64040u + (u32)(ln) * 4u)
#define D_P2M_MSGBUS_STA_A(ln)	(0x64048u + (u32)(ln) * 4u)
#define D_PORT_MSGBUS_TIMER(ln)	(0x640d8u + (u32)(ln) * 4u)
#define D_PORT_CLOCK_CTL_A	0x640e0u

#define D_TRANS_CONF_A		0x70008u
#define D_PIPE_MISC2_A		0x7002cu
#define D_PIPE_MISC_A		0x70030u
#define D_PIPE_CHICKEN_A	0x70038u
#define D_PIPE_MBUS_DBOX_CTL_A	0x7003cu
#define D_PIPE_FRMCOUNT_A	0x70040u
#define D_CUR_CTL_A		0x70080u
#define D_CUR_BASE_A		0x70084u
#define D_CUR_WM0_A		0x70140u
#define D_CUR_WM_TRANS_A	0x70168u
#define D_CUR_BUF_CFG_A		0x7017cu
#define D_PLANE_CTL_1_A		0x70180u
#define D_PLANE_STRIDE_1_A	0x70188u
#define D_PLANE_POS_1_A		0x7018cu
#define D_PLANE_SIZE_1_A	0x70190u
#define D_PLANE_SURF_1_A	0x7019cu
#define D_PLANE_OFFSET_1_A	0x701a4u
#define D_PLANE_COLOR_CTL_1_A	0x701ccu
#define D_PLANE_WM0_1_A		0x70240u
#define D_PLANE_WM_TRANS_1_A	0x70268u
#define D_PLANE_BUF_CFG_1_A	0x7027cu
#define D_PIPE_GAMMA_MODE_A	0x4a480u

#define D_SOUTH_CHICKEN1	0xc2000u
#define D_RAWCLK_FREQ		0xc6204u
#define D_PP_STATUS		0xc7200u
#define D_PP_CONTROL		0xc7204u
#define D_PP_ON_DELAYS		0xc7208u
#define D_PP_OFF_DELAYS		0xc720cu

#define D_GFX_FLSH_CNTL		0x101008u
#define D_GUC_TLB_INV		0xcee8u

#define D_GGTT_MAX_PTES		(0x800000u / 8u)
#define D_GGTT_CAP_PAGES	16384u

/* C10 PHY VDR / PIPE register addresses */
#define C10_VDR_PLL(i)		(0xC00u + (u16)(i))
#define C10_VDR_CMN0		0xC20u
#define C10_VDR_CMN3		0xC23u
#define C10_VDR_TX0		0xC30u
#define C10_VDR_TX1		0xC31u
#define C10_VDR_CTRL1		0xC70u
#define C10_VDR_CUSTOM_WIDTH	0xD02u
#define C10_VDR_OVRD		0xD71u
#define C10_VDR_TX_CTL2(tx)	(0x402u + (u16)((tx) - 1) * 0x200u)

#define C10_CTRL_UPDATE_CFG	0x01u
#define C10_CTRL_MASTER_LANE	0x02u
#define C10_CTRL_MSGBUS_ACCESS	0x04u

struct c10_trans_entry {
	u8 vswing;
	u8 pre_cursor;
	u8 post_cursor;
};

/* Exact _mtl_c10_trans_dp14 table from i915 intel_ddi_buf_trans.c */
static const struct c10_trans_entry mtl_c10_dp14[10] = {
	{ 26, 0, 0  },	/* preset 0: sw0 pe0 */
	{ 33, 0, 6  },	/* preset 1: sw0 pe1 */
	{ 38, 0, 11 },	/* preset 2: sw0 pe2 */
	{ 43, 0, 19 },	/* preset 3: sw0 pe3 */
	{ 39, 0, 0  },	/* preset 4: sw1 pe0 */
	{ 45, 0, 7  },	/* preset 5: sw1 pe1 */
	{ 46, 0, 13 },	/* preset 6: sw1 pe2 */
	{ 46, 0, 0  },	/* preset 7: sw2 pe0 */
	{ 55, 0, 7  },	/* preset 8: sw2 pe1 */
	{ 62, 0, 0  },	/* preset 9: sw3 pe0 */
};

struct xg_disp_s3_state {
	bool valid;

	/* Core / Power / DBUF / MBUS / PMdemand */
	u32 pwr_well_ctl2;
	u32 dbuf_ctl_s0;
	u32 dbuf_ctl_s1;
	u32 mbus_ctl;
	u32 mbus_abox[3];
	u32 bw_buddy_ctl[2];
	u32 bw_buddy_page_mask[2];
	u32 pmdemand[2];
	u32 cdclk_ctl;
	u32 cdclk_squash_ctl;
	u32 cdclk_pll_enable;
	u32 nde_rstwrn_opt;
	u32 chicken_dcpr_1;
	u32 south_chicken1;
	u32 rawclk_freq;

	/* PPS */
	u32 pp_control;
	u32 pp_on_delays;
	u32 pp_off_delays;

	/* Port A / C10 PHY */
	u32 port_buf_ctl1;
	u32 port_buf_ctl2;
	u32 port_buf_ctl3;
	u32 port_clock_ctl;
	u32 ddi_clk_valfreq;
	u32 ddi_buf_ctl;
	u32 dp_tp_ctl;
	u8 c10_pll[20];
	u8 c10_cmn0;
	u8 c10_cmn3;
	u8 c10_tx0;
	u8 c10_tx1;
	u8 c10_cw;
	u8 c10_txc2[2][2];

	/* DPCD */
	u8 dpcd_rev;
	u8 max_rate;
	u8 max_lanes;
	u8 max_downspread;
	u8 aux_rd_int;
	u8 link_bw_set;
	u8 lane_count_set;
	u8 train_lane[4];
	u8 downspread_ctrl;
	u8 coding_set;
	u8 edp_cfg_set;
	u8 link_rate_set;
	u8 tcon_ctl;
	u8 tcon_nits[4];
	u8 has_tcon;
	u8 edp_bl[8];
	u8 has_edp_bl;

	/* Transcoder A / Pipe A / VRR / Watermarks / Plane 1A */
	u32 trans_clk_sel;
	u32 trans_ddi_func_ctl;
	u32 trans_ddi_func_ctl2;
	u32 trans_msa_misc;
	u32 mtl_chicken_trans;
	u32 htotal, hblank, hsync;
	u32 vtotal, vblank, vsync;
	u32 pipe_srcsz;
	u32 data_m1, data_n1;
	u32 link_m1, link_n1;
	u32 vrr_ctl, vrr_vmax, vrr_vmin, vrr_flipline;
	u32 trans_conf;
	u32 pipe_misc2, pipe_misc, pipe_chicken;
	u32 pipe_mbus_dbox_ctl;
	u32 pipe_gamma_mode, pipe_csc_mode;
	u32 wm_linetime;
	u32 cur_wm[8], cur_wm_trans, cur_buf_cfg;
	u32 plane_ctl, plane_stride, plane_pos, plane_size;
	u32 plane_surf, plane_offset, plane_color_ctl;
	u32 plane_wm[8], plane_wm_trans, plane_buf_cfg;

	/* GOP framebuffer GGTT PTEs */
	u32 ggtt_surf;
	u32 ggtt_pages;
	u64 *ggtt_ptes;

	/* Runtime MUX state */
	u8 mux_parked;
};

static struct xg_disp_s3_state s3d;

static inline u32 d_rd(volatile u8 *mmio, u32 off)
{
	return *(volatile u32 *)(mmio + off);
}

static inline void d_wr(volatile u8 *mmio, u32 off, u32 val)
{
	*(volatile u32 *)(mmio + off) = val;
}

static int d_wait_mask(volatile u8 *mmio, u32 off, u32 mask, u32 want, int timeout_us)
{
	int elapsed = 0;
	int step = (timeout_us >= 10000) ? 100 : 10;

	while (elapsed <= timeout_us) {
		if ((d_rd(mmio, off) & mask) == want)
			return 0;
		if (step >= 1000)
			msleep(step / 1000);
		else
			udelay(step);
		elapsed += step;
		if (elapsed >= 2000 && step < 1000)
			step = 1000;
	}
	return -ETIMEDOUT;
}

static void arm_pipe_a_underrun_latch(volatile u8 *mmio)
{
	u32 imr = d_rd(mmio, D_DE_PIPE_IMR_A);
	u32 ier = d_rd(mmio, D_DE_PIPE_IER_A);

	/* Keep bit 31 masked in IMR so no interrupt fires; enable IER so IIR latches underruns. */
	d_wr(mmio, D_DE_PIPE_IMR_A, imr | D_DE_PIPE_UNDERRUN);
	(void)d_rd(mmio, D_DE_PIPE_IMR_A);
	d_wr(mmio, D_DE_PIPE_IIR_A, D_DE_PIPE_UNDERRUN);
	(void)d_rd(mmio, D_DE_PIPE_IIR_A);
	d_wr(mmio, D_DE_PIPE_IIR_A, D_DE_PIPE_UNDERRUN);
	(void)d_rd(mmio, D_DE_PIPE_IIR_A);
	d_wr(mmio, D_DE_PIPE_IER_A, ier | D_DE_PIPE_UNDERRUN);
	(void)d_rd(mmio, D_DE_PIPE_IER_A);
}

static struct drm_i915_private *
xg_disp_find_i915(struct pci_dev **pdevp)
{
	struct pci_dev *pdev = NULL;

	while ((pdev = lkpi_pci_get_device(PCI_VENDOR_ID_INTEL, PCI_ANY_ID, pdev)) != NULL) {
		if (pdev_to_i915(pdev) != NULL) {
			*pdevp = pdev;
			return pdev_to_i915(pdev);
		}
	}
	return NULL;
}

/* ---------- eDP AUX A helpers (Display 14 layout) ---------- */

static int aux_power_on(volatile u8 *mmio)
{
	u32 st = d_rd(mmio, D_AUX_CTL_A);
	int i;

	if (st & (1u << 18))
		return 0;
	d_wr(mmio, D_AUX_CTL_A, (st & ~0x80000000u) | (1u << 19));
	for (i = 0; i < 40; i++) {
		if (d_rd(mmio, D_AUX_CTL_A) & (1u << 18))
			return 0;
		msleep(1);
	}
	return -ETIMEDOUT;
}

static int aux_xfer(volatile u8 *mmio, const u8 *tx, int txn, u8 *rx, int rxmax)
{
	const u32 send = 0x80000000u | 0x40000000u | 0x10000000u | (3u << 26) |
			 0x02000000u | ((u32)txn << 20) | (1u << 19) |
			 ((18u - 1u) << 5) | (32u - 1u);
	u32 st = 0;
	int tries, i, j, n;

	if (txn < 1 || txn > 20)
		return -EINVAL;
	if (aux_power_on(mmio) != 0)
		return -ETIMEDOUT;
	for (i = 0; i < 5 && (d_rd(mmio, D_AUX_CTL_A) & 0x80000000u); i++)
		msleep(1);
	if (d_rd(mmio, D_AUX_CTL_A) & 0x80000000u)
		return -EBUSY;

	for (tries = 0; tries < 5; tries++) {
		for (i = 0; i < txn; i += 4) {
			u32 v = 0;
			for (j = 0; j < 4 && i + j < txn; j++)
				v |= (u32)tx[i + j] << (24 - 8 * j);
			d_wr(mmio, D_AUX_DATA_A + (u32)i, v);
		}
		d_wr(mmio, D_AUX_CTL_A, send);
		for (i = 0; i < 400; i++) {
			st = d_rd(mmio, D_AUX_CTL_A);
			if (!(st & 0x80000000u))
				break;
			udelay(50);
		}
		d_wr(mmio, D_AUX_CTL_A, st | 0x40000000u | 0x10000000u | 0x02000000u);
		if (st & 0x80000000u)
			return -ETIMEDOUT;
		if (st & 0x10000000u)
			continue;
		if (st & 0x02000000u) {
			udelay(500);
			continue;
		}
		if (!(st & 0x40000000u))
			continue;
		n = (int)((st >> 20) & 0x1fu);
		if (n <= 0 || n > 20)
			return -EIO;
		if (n > rxmax)
			n = rxmax;
		for (i = 0; i < n; i += 4) {
			u32 v = d_rd(mmio, D_AUX_DATA_A + (u32)i);
			for (j = 0; j < 4 && i + j < n; j++)
				rx[i + j] = (u8)(v >> (24 - 8 * j));
		}
		return n;
	}
	return -EIO;
}

static int dpcd_xfer(volatile u8 *mmio, bool wr, u32 addr, u8 *buf, int n)
{
	u8 tx[20], rx[20];
	int k, i, got, reply, ret = -EIO;

	if (n < 1 || n > 16)
		return -EINVAL;
	tx[0] = (u8)((wr ? 0x80u : 0x90u) | ((addr >> 16) & 0xfu));
	tx[1] = (u8)(addr >> 8);
	tx[2] = (u8)addr;
	tx[3] = (u8)(n - 1);
	if (wr) {
		for (i = 0; i < n; i++)
			tx[4 + i] = buf[i];
	}
	for (k = 0; k < 8; k++) {
		got = aux_xfer(mmio, tx, wr ? (4 + n) : 4, rx, (int)sizeof(rx));
		if (got < 0)
			return got;
		reply = rx[0] >> 4;
		if (reply == 2) {
			msleep(1);
			ret = -EAGAIN;
			continue;
		}
		if (reply != 0)
			return -EIO;
		if (wr)
			return n;
		if (got - 1 < n)
			return -EIO;
		for (i = 0; i < n; i++)
			buf[i] = rx[1 + i];
		return n;
	}
	return ret;
}

static int dpcd_rd(volatile u8 *mmio, u32 addr, u8 *buf, int n)
{
	return dpcd_xfer(mmio, false, addr, buf, n);
}

static int dpcd_wr(volatile u8 *mmio, u32 addr, const u8 *buf, int n)
{
	u8 tmp[16];

	if (n < 1 || n > 16)
		return -EINVAL;
	memcpy(tmp, buf, (size_t)n);
	return dpcd_xfer(mmio, true, addr, tmp, n);
}

static int dpcd_wr1(volatile u8 *mmio, u32 addr, u8 v)
{
	return dpcd_wr(mmio, addr, &v, 1);
}

/* ---------- C10 PHY MsgBus helpers (Port A) ---------- */

static void c10_bus_reset(volatile u8 *mmio, int lane)
{
	u32 m2p = D_M2P_MSGBUS_CTL_A(lane);
	u32 p2m = D_P2M_MSGBUS_STA_A(lane);

	d_wr(mmio, m2p, 1u << 15);
	(void)d_wait_mask(mmio, m2p, 1u << 15, 0, 1000);
	d_wr(mmio, p2m, d_rd(mmio, p2m) | (1u << 31) | (1u << 15));
}

static int c10_read(volatile u8 *mmio, int lane, u16 addr)
{
	u32 m2p = D_M2P_MSGBUS_CTL_A(lane);
	u32 p2m = D_P2M_MSGBUS_STA_A(lane);
	int tries;

	for (tries = 0; tries < 3; tries++) {
		u32 st = 0;
		int val;

		if (d_wait_mask(mmio, m2p, 1u << 31, 0, 1000) != 0) {
			c10_bus_reset(mmio, lane);
			continue;
		}
		d_wr(mmio, m2p, (1u << 31) | (3u << 27) | (addr & 0xfffu));
		if (d_wait_mask(mmio, p2m, 1u << 31, 1u << 31, 2000) != 0) {
			c10_bus_reset(mmio, lane);
			continue;
		}
		st = d_rd(mmio, p2m);
		if ((st & (1u << 15)) || (((st >> 27) & 0xfu) != 4u)) {
			c10_bus_reset(mmio, lane);
			continue;
		}
		val = (int)((st >> 16) & 0xffu);
		d_wr(mmio, p2m, st | (1u << 31) | (1u << 15));
		c10_bus_reset(mmio, lane);	/* Display 14 settle WA */
		return val;
	}
	return -ETIMEDOUT;
}

static int c10_write(volatile u8 *mmio, int lane, u16 addr, u8 data, bool committed)
{
	u32 m2p = D_M2P_MSGBUS_CTL_A(lane);
	u32 p2m = D_P2M_MSGBUS_STA_A(lane);
	u32 cmd = committed ? (2u << 27) : (1u << 27);
	int tries;

	for (tries = 0; tries < 3; tries++) {
		u32 st;

		if (d_wait_mask(mmio, m2p, 1u << 31, 0, 1000) != 0) {
			c10_bus_reset(mmio, lane);
			continue;
		}
		d_wr(mmio, m2p, (1u << 31) | cmd | ((u32)data << 16) | (addr & 0xfffu));
		if (d_wait_mask(mmio, m2p, 1u << 31, 0, 1000) != 0) {
			c10_bus_reset(mmio, lane);
			continue;
		}
		if (committed) {
			if (d_wait_mask(mmio, p2m, 1u << 31, 1u << 31, 2000) != 0) {
				c10_bus_reset(mmio, lane);
				continue;
			}
			st = d_rd(mmio, p2m);
			if ((st & (1u << 15)) || (((st >> 27) & 0xfu) != 5u)) {
				c10_bus_reset(mmio, lane);
				continue;
			}
		} else {
			st = d_rd(mmio, p2m);
			if (st & (1u << 15)) {
				c10_bus_reset(mmio, lane);
				continue;
			}
		}
		d_wr(mmio, p2m, st | (1u << 31) | (1u << 15));
		c10_bus_reset(mmio, lane);	/* Display 14 settle WA */
		return 0;
	}
	return -ETIMEDOUT;
}

static void c10_rmw(volatile u8 *mmio, int lane, u16 addr, u8 clear, u8 set, bool committed)
{
	int cur = c10_read(mmio, lane, addr);
	u8 next = (u8)(((cur >= 0 ? (u8)cur : 0u) & (u8)~clear) | set);

	(void)c10_write(mmio, lane, addr, next, committed);
}

static void c10_powerdown_change(volatile u8 *mmio, u8 state)
{
	u32 val = d_rd(mmio, D_PORT_BUF_CTL2_A);

	val &= ~(0xffu << 16);
	val |= ((u32)(state & 0xfu) << 20) | ((u32)(state & 0xfu) << 16);
	d_wr(mmio, D_PORT_BUF_CTL2_A, val);

	(void)d_wait_mask(mmio, D_M2P_MSGBUS_CTL_A(0), 1u << 31, 0, 1000);
	(void)d_wait_mask(mmio, D_M2P_MSGBUS_CTL_A(1), 1u << 31, 0, 1000);

	val = d_rd(mmio, D_PORT_BUF_CTL2_A) | (3u << 24);
	d_wr(mmio, D_PORT_BUF_CTL2_A, val);
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL2_A, 3u << 24, 0, 2000);
}

static void c10_set_signal_levels(volatile u8 *mmio, const u8 train[4], u8 cmn3, u8 tx1)
{
	int lane, ln;

	for (lane = 0; lane < 2; lane++) {
		c10_rmw(mmio, lane, C10_VDR_CTRL1, 0, C10_CTRL_MSGBUS_ACCESS, true);
		c10_rmw(mmio, lane, C10_VDR_CMN3, 0xe0u, (u8)(cmn3 & 0xe0u), false);
		c10_rmw(mmio, lane, C10_VDR_TX1, 0xe0u, (u8)(tx1 & 0xe0u), true);
	}
	for (ln = 0; ln < 4; ln++) {
		int sw = train[ln] & 3;
		int pe = (train[ln] >> 3) & 3;
		int level, tx;
		u16 base;

		if (pe > 3 - sw)
			pe = 3 - sw;
		if (sw == 0)
			level = pe;
		else if (sw == 1)
			level = 4 + pe;
		else if (sw == 2)
			level = 7 + pe;
		else
			level = 9;

		lane = ln / 2;
		tx = ln % 2;
		base = (u16)(0xD80u + (u16)((lane ^ tx) * 0x10u));
		c10_rmw(mmio, lane, base + 0u, 0x3fu, (u8)(mtl_c10_dp14[level].pre_cursor & 0x3fu), true);
		c10_rmw(mmio, lane, base + 1u, 0x3fu, (u8)(mtl_c10_dp14[level].vswing & 0x3fu), true);
		c10_rmw(mmio, lane, base + 2u, 0x3fu, (u8)(mtl_c10_dp14[level].post_cursor & 0x3fu), true);
	}
	for (lane = 0; lane < 2; lane++) {
		c10_rmw(mmio, lane, C10_VDR_OVRD, 0, 0x05u, true);
		c10_rmw(mmio, lane, C10_VDR_CTRL1, 0, C10_CTRL_UPDATE_CFG, true);
	}
}

/* ---------- Public hooks ---------- */

int
xg_i915_display_s3_snapshot(unsigned int boot_surf, unsigned long long boot_size)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	u8 dp0[16], dp1[12], dp115 = 0, tctl = 0, tnits[4];
	u32 surf, stride, h, first, pages;
	int i, lane, v;

	if (s3d.valid)
		return 0;
	i915 = xg_disp_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	if (!(d_rd(mmio, D_TRANS_CONF_A) & 0x80000000u) ||
	    !(d_rd(mmio, D_PLANE_CTL_1_A) & 0x80000000u)) {
		printf("xegfx: display S3 snapshot skipped (Pipe A or Plane 1A inactive)\n");
		pci_dev_put(pdev);
		return -ENODEV;
	}

	memset(&s3d, 0, sizeof(s3d));

	s3d.pwr_well_ctl2 = d_rd(mmio, D_PWR_WELL_CTL2);
	s3d.dbuf_ctl_s0 = d_rd(mmio, D_DBUF_CTL_S0);
	s3d.dbuf_ctl_s1 = d_rd(mmio, D_DBUF_CTL_S1);
	s3d.mbus_ctl = d_rd(mmio, D_MBUS_CTL);
	s3d.mbus_abox[0] = d_rd(mmio, D_MBUS_ABOX_CTL0);
	s3d.mbus_abox[1] = d_rd(mmio, D_MBUS_ABOX_CTL1);
	s3d.mbus_abox[2] = d_rd(mmio, D_MBUS_ABOX_CTL2);
	s3d.bw_buddy_ctl[0] = d_rd(mmio, D_BW_BUDDY0_CTL);
	s3d.bw_buddy_page_mask[0] = d_rd(mmio, D_BW_BUDDY0_PAGE_MASK);
	s3d.bw_buddy_ctl[1] = d_rd(mmio, D_BW_BUDDY1_CTL);
	s3d.bw_buddy_page_mask[1] = d_rd(mmio, D_BW_BUDDY1_PAGE_MASK);
	s3d.pmdemand[0] = d_rd(mmio, D_PMDEMAND_REQ0);
	s3d.pmdemand[1] = d_rd(mmio, D_PMDEMAND_REQ1) & ~0x80000000u;
	s3d.cdclk_ctl = d_rd(mmio, D_CDCLK_CTL);
	s3d.cdclk_squash_ctl = d_rd(mmio, D_CDCLK_SQUASH_CTL);
	s3d.cdclk_pll_enable = d_rd(mmio, D_CDCLK_PLL_ENABLE);
	s3d.nde_rstwrn_opt = d_rd(mmio, D_NDE_RSTWRN_OPT);
	s3d.chicken_dcpr_1 = d_rd(mmio, D_GEN8_CHICKEN_DCPR_1);
	s3d.south_chicken1 = d_rd(mmio, D_SOUTH_CHICKEN1);
	s3d.rawclk_freq = d_rd(mmio, D_RAWCLK_FREQ);

	s3d.pp_control = d_rd(mmio, D_PP_CONTROL);
	s3d.pp_on_delays = d_rd(mmio, D_PP_ON_DELAYS);
	s3d.pp_off_delays = d_rd(mmio, D_PP_OFF_DELAYS);

	s3d.port_buf_ctl1 = d_rd(mmio, D_PORT_BUF_CTL1_A);
	s3d.port_buf_ctl2 = d_rd(mmio, D_PORT_BUF_CTL2_A);
	s3d.port_buf_ctl3 = d_rd(mmio, D_PORT_BUF_CTL3_A);
	s3d.port_clock_ctl = d_rd(mmio, D_PORT_CLOCK_CTL_A);
	s3d.ddi_clk_valfreq = d_rd(mmio, D_DDI_CLK_VALFREQ_A);
	s3d.ddi_buf_ctl = d_rd(mmio, D_DDI_BUF_CTL_A);
	s3d.dp_tp_ctl = d_rd(mmio, D_DP_TP_CTL_A);

	s3d.trans_clk_sel = d_rd(mmio, D_TRANS_CLK_SEL_A);
	s3d.trans_ddi_func_ctl = d_rd(mmio, D_TRANS_DDI_FUNC_CTL_A);
	s3d.trans_ddi_func_ctl2 = d_rd(mmio, D_TRANS_DDI_FUNC_CTL2_A);
	s3d.trans_msa_misc = d_rd(mmio, D_TRANS_MSA_MISC_A);
	s3d.mtl_chicken_trans = d_rd(mmio, D_MTL_CHICKEN_TRANS_A);
	s3d.htotal = d_rd(mmio, D_HTOTAL_A);
	s3d.hblank = d_rd(mmio, D_HBLANK_A);
	s3d.hsync = d_rd(mmio, D_HSYNC_A);
	s3d.vtotal = d_rd(mmio, D_VTOTAL_A);
	s3d.vblank = d_rd(mmio, D_VBLANK_A);
	s3d.vsync = d_rd(mmio, D_VSYNC_A);
	s3d.pipe_srcsz = d_rd(mmio, D_PIPE_SRCSZ_A);
	s3d.data_m1 = d_rd(mmio, D_PIPE_DATA_M1_A);
	s3d.data_n1 = d_rd(mmio, D_PIPE_DATA_N1_A);
	s3d.link_m1 = d_rd(mmio, D_PIPE_LINK_M1_A);
	s3d.link_n1 = d_rd(mmio, D_PIPE_LINK_N1_A);
	s3d.vrr_ctl = d_rd(mmio, D_TRANS_VRR_CTL_A);
	s3d.vrr_vmax = d_rd(mmio, D_TRANS_VRR_VMAX_A);
	s3d.vrr_vmin = d_rd(mmio, D_TRANS_VRR_VMIN_A);
	s3d.vrr_flipline = d_rd(mmio, D_TRANS_VRR_FLIPLINE_A);
	s3d.trans_conf = d_rd(mmio, D_TRANS_CONF_A);
	s3d.pipe_misc2 = d_rd(mmio, D_PIPE_MISC2_A);
	s3d.pipe_misc = d_rd(mmio, D_PIPE_MISC_A);
	s3d.pipe_chicken = d_rd(mmio, D_PIPE_CHICKEN_A);
	s3d.pipe_mbus_dbox_ctl = d_rd(mmio, D_PIPE_MBUS_DBOX_CTL_A);
	s3d.pipe_gamma_mode = d_rd(mmio, D_PIPE_GAMMA_MODE_A);
	s3d.pipe_csc_mode = d_rd(mmio, D_PIPE_CSC_MODE_A);
	s3d.wm_linetime = d_rd(mmio, D_WM_LINETIME_A);

	for (i = 0; i < 8; i++)
		s3d.cur_wm[i] = d_rd(mmio, D_CUR_WM0_A + (u32)i * 4u);
	s3d.cur_wm_trans = d_rd(mmio, D_CUR_WM_TRANS_A);
	s3d.cur_buf_cfg = d_rd(mmio, D_CUR_BUF_CFG_A);

	s3d.plane_ctl = d_rd(mmio, D_PLANE_CTL_1_A);
	s3d.plane_stride = d_rd(mmio, D_PLANE_STRIDE_1_A);
	s3d.plane_pos = d_rd(mmio, D_PLANE_POS_1_A);
	s3d.plane_size = d_rd(mmio, D_PLANE_SIZE_1_A);
	s3d.plane_surf = d_rd(mmio, D_PLANE_SURF_1_A) & ~0xfffu;
	s3d.plane_offset = d_rd(mmio, D_PLANE_OFFSET_1_A);
	s3d.plane_color_ctl = d_rd(mmio, D_PLANE_COLOR_CTL_1_A);
	for (i = 0; i < 8; i++)
		s3d.plane_wm[i] = d_rd(mmio, D_PLANE_WM0_1_A + (u32)i * 4u);
	s3d.plane_wm_trans = d_rd(mmio, D_PLANE_WM_TRANS_1_A);
	s3d.plane_buf_cfg = d_rd(mmio, D_PLANE_BUF_CFG_1_A);

	/* C10 PHY readout (NEVER set UPDATE_CFG during snapshot!) */
	for (lane = 0; lane < 2; lane++) {
		u32 tmr = d_rd(mmio, D_PORT_MSGBUS_TIMER(lane));
		d_wr(mmio, D_PORT_MSGBUS_TIMER(lane), (tmr & ~0xffffffu) | 0xa000u);
		v = c10_read(mmio, lane, C10_VDR_CTRL1);
		if (v >= 0 && !(v & C10_CTRL_MSGBUS_ACCESS))
			(void)c10_write(mmio, lane, C10_VDR_CTRL1, (u8)(v | C10_CTRL_MSGBUS_ACCESS), true);
	}
	for (i = 0; i < 20; i++) {
		v = c10_read(mmio, 0, C10_VDR_PLL(i));
		s3d.c10_pll[i] = (v >= 0) ? (u8)v : 0;
	}
	v = c10_read(mmio, 0, C10_VDR_CMN0); s3d.c10_cmn0 = (v >= 0) ? (u8)v : 0x21;
	v = c10_read(mmio, 0, C10_VDR_CMN3); s3d.c10_cmn3 = (v >= 0) ? (u8)v : 0;
	v = c10_read(mmio, 0, C10_VDR_TX0);  s3d.c10_tx0  = (v >= 0) ? (u8)v : 0x10;
	v = c10_read(mmio, 0, C10_VDR_TX1);  s3d.c10_tx1  = (v >= 0) ? (u8)v : 0;
	v = c10_read(mmio, 0, C10_VDR_CUSTOM_WIDTH); s3d.c10_cw = (v >= 0) ? (u8)v : 0;
	for (lane = 0; lane < 2; lane++) {
		v = c10_read(mmio, lane, C10_VDR_TX_CTL2(1)); s3d.c10_txc2[lane][0] = (v >= 0) ? (u8)v : 0;
		v = c10_read(mmio, lane, C10_VDR_TX_CTL2(2)); s3d.c10_txc2[lane][1] = (v >= 0) ? (u8)v : 0;
	}

	/* DPCD snapshot */
	memset(dp0, 0, sizeof(dp0));
	memset(dp1, 0, sizeof(dp1));
	if (dpcd_rd(mmio, 0x000u, dp0, 16) == 16) {
		s3d.dpcd_rev = dp0[0];
		s3d.max_rate = dp0[1];
		s3d.max_lanes = dp0[2];
		s3d.max_downspread = dp0[3];
		s3d.aux_rd_int = dp0[14];
	}
	if (dpcd_rd(mmio, 0x100u, dp1, 12) == 12) {
		s3d.link_bw_set = dp1[0];
		s3d.lane_count_set = dp1[1];
		s3d.train_lane[0] = dp1[3];
		s3d.train_lane[1] = dp1[4];
		s3d.train_lane[2] = dp1[5];
		s3d.train_lane[3] = dp1[6];
		s3d.downspread_ctrl = dp1[7];
		s3d.coding_set = dp1[8];
		s3d.edp_cfg_set = dp1[10];
	}
	if (dpcd_rd(mmio, 0x115u, &dp115, 1) == 1)
		s3d.link_rate_set = dp115;

	/* Probe Intel TCON AUX backlight (DPCD 0x344 / 0x354..0x357) */
	if (dpcd_rd(mmio, 0x344u, &tctl, 1) == 1 && (tctl & 0x10u)) {
		s3d.tcon_ctl = tctl;
		if (dpcd_rd(mmio, 0x354u, tnits, 4) == 4) {
			memcpy(s3d.tcon_nits, tnits, 4);
			s3d.has_tcon = 1;
		}
	}

	/* Snapshot VESA eDP backlight DPCD 0x720..0x727 (dGPU drivers switch 0x720/0x721/0x724) */
	if (dpcd_rd(mmio, 0x720u, s3d.edp_bl, 8) == 8)
		s3d.has_edp_bl = 1;

	/* Snapshot GOP framebuffer GGTT PTEs so S3 wake restores the exact boot scanout */
	stride = (s3d.plane_stride & 0x7ffu) * 64u;
	h = ((s3d.plane_size >> 16) & 0xfffu) + 1u;
	if (boot_surf && boot_size) {
		surf = boot_surf & ~0xfffu;
		pages = (u32)((boot_size + 4095ull) >> 12);
	} else {
		surf = s3d.plane_surf & ~0xfffu;
		pages = (stride * h + 4095u) >> 12;
	}
	s3d.plane_surf = surf;
	first = surf >> 12;
	ggtt = to_gt(i915)->ggtt;
	if (ggtt && ggtt->gsm && pages > 0 && pages <= D_GGTT_CAP_PAGES &&
	    first + pages <= D_GGTT_MAX_PTES) {
		s3d.ggtt_ptes = kmalloc_array(pages, sizeof(u64), GFP_KERNEL);
		if (s3d.ggtt_ptes) {
			volatile u64 *gtt = (volatile u64 *)ggtt->gsm;
			for (i = 0; i < (int)pages; i++)
				s3d.ggtt_ptes[i] = gtt[first + (u32)i];
			s3d.ggtt_surf = surf;
			s3d.ggtt_pages = pages;
		}
	}

	arm_pipe_a_underrun_latch(mmio);

	s3d.valid = true;
	printf("xegfx: display S3 snapshot saved (surf=0x%08x pages=%u vtot=%08x cdclk=%08x/%08x dp101=%02x dp107=%02x dp10a=%02x dp115=%02x bl=%u pll0=%02x%02x%02x%02x dbox=%08x bwb0=%08x/%08x bwb1=%08x/%08x ier=%08x)\n",
	       s3d.plane_surf, s3d.ggtt_pages, s3d.vtotal, s3d.cdclk_ctl, s3d.cdclk_pll_enable,
	       s3d.lane_count_set, s3d.downspread_ctrl, s3d.edp_cfg_set, s3d.link_rate_set,
	       (unsigned)s3d.has_edp_bl,
	       s3d.c10_pll[0], s3d.c10_pll[1], s3d.c10_pll[2], s3d.c10_pll[3],
	       s3d.pipe_mbus_dbox_ctl,
	       s3d.bw_buddy_ctl[0], s3d.bw_buddy_page_mask[0],
	       s3d.bw_buddy_ctl[1], s3d.bw_buddy_page_mask[1],
	       d_rd(mmio, D_DE_PIPE_IER_A));
	pci_dev_put(pdev);
	return 0;
}

void
xg_i915_display_s3_suspend(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev;
	volatile u8 *mmio;
	u8 tnits[4], dp107 = 0;
	int i;

	if (!s3d.valid)
		return;
	i915 = xg_disp_find_i915(&pdev);
	if (!i915)
		return;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (mmio && (d_rd(mmio, D_TRANS_CONF_A) & 0x80000000u)) {
		for (i = 0; i < 8; i++)
			s3d.cur_wm[i] = d_rd(mmio, D_CUR_WM0_A + (u32)i * 4u);
		s3d.cur_wm_trans = d_rd(mmio, D_CUR_WM_TRANS_A);
		s3d.cur_buf_cfg = d_rd(mmio, D_CUR_BUF_CFG_A);
		for (i = 0; i < 8; i++)
			s3d.plane_wm[i] = d_rd(mmio, D_PLANE_WM0_1_A + (u32)i * 4u);
		s3d.plane_wm_trans = d_rd(mmio, D_PLANE_WM_TRANS_1_A);
		s3d.plane_buf_cfg = d_rd(mmio, D_PLANE_BUF_CFG_1_A);
		if (s3d.has_tcon && dpcd_rd(mmio, 0x354u, tnits, 4) == 4 &&
		    (tnits[0] | tnits[1] | tnits[2] | tnits[3]) != 0)
			memcpy(s3d.tcon_nits, tnits, 4);
		if (dpcd_rd(mmio, 0x107u, &dp107, 1) == 1)
			s3d.downspread_ctrl = dp107;
	}
	pci_dev_put(pdev);
}

int
xg_i915_display_s3_resume(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev;
	struct i915_ggtt *ggtt;
	volatile u8 *mmio;
	u8 rev = 0, train[4] = { 0, 0, 0, 0 }, st[6] = { 0 };
	u8 eq_dpcd_pat, lanes, cfg[5];
	u32 eq_tp_pat, val, frm0, frm1;
	int i, lane, cr_ok = 0, eq_ok = 0;

	if (!s3d.valid)
		return 0;
	i915 = xg_disp_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	if (d_rd(mmio, D_TRANS_CONF_A) & 0x80000000u) {
		printf("xegfx: display S3 resume skipped (display already active)\n");
		pci_dev_put(pdev);
		return 0;
	}

	/* 1. Core, Power Wells, CDCLK, DBUF, MBUS, PMdemand (skip already-live blocks for runtime MUX return) */
	bool need_pmdemand = false;
	if (!(d_rd(mmio, D_PWR_WELL_CTL2) & 0x1u) || !(d_rd(mmio, D_CDCLK_PLL_ENABLE) & (1u << 30))) {
		d_wr(mmio, D_DC_STATE_EN, 0);
		d_wr(mmio, D_NDE_RSTWRN_OPT, s3d.nde_rstwrn_opt);
		d_wr(mmio, D_GEN8_CHICKEN_DCPR_1, s3d.chicken_dcpr_1);
		d_wr(mmio, D_SOUTH_CHICKEN1, s3d.south_chicken1);
		d_wr(mmio, D_RAWCLK_FREQ, s3d.rawclk_freq);
		need_pmdemand = true;
	}

	/* Enable PW_1 */
	if (!(d_rd(mmio, D_PWR_WELL_CTL2) & 0x1u)) {
		d_wr(mmio, D_PWR_WELL_CTL2, d_rd(mmio, D_PWR_WELL_CTL2) | 0x2u);
		(void)d_wait_mask(mmio, D_PWR_WELL_CTL2, 0x1u, 0x1u, 5000);
		(void)d_wait_mask(mmio, D_FUSE_STATUS, 1u << 26, 1u << 26, 5000);
		need_pmdemand = true;
	}

	/* Enable CDCLK PLL + squash + CDCLK_CTL (never glitch an already-locked PLL) */
	if (!(d_rd(mmio, D_CDCLK_PLL_ENABLE) & (1u << 30))) {
		d_wr(mmio, D_CDCLK_SQUASH_CTL, 0);
		val = s3d.cdclk_pll_enable & 0xffu;
		d_wr(mmio, D_CDCLK_PLL_ENABLE, val);
		d_wr(mmio, D_CDCLK_PLL_ENABLE, val | (1u << 31));
		(void)d_wait_mask(mmio, D_CDCLK_PLL_ENABLE, 1u << 30, 1u << 30, 5000);
		d_wr(mmio, D_CDCLK_SQUASH_CTL, s3d.cdclk_squash_ctl);
		d_wr(mmio, D_CDCLK_CTL, s3d.cdclk_ctl);
		need_pmdemand = true;
	}

	/* MBUS & DBUF */
	if (!(d_rd(mmio, D_DBUF_CTL_S0) & (1u << 30))) {
		d_wr(mmio, D_MBUS_CTL, s3d.mbus_ctl);
		d_wr(mmio, D_MBUS_ABOX_CTL0, s3d.mbus_abox[0]);
		d_wr(mmio, D_MBUS_ABOX_CTL1, s3d.mbus_abox[1]);
		d_wr(mmio, D_MBUS_ABOX_CTL2, s3d.mbus_abox[2]);
		d_wr(mmio, D_DBUF_CTL_S0, s3d.dbuf_ctl_s0 | (1u << 31));
		(void)d_wait_mask(mmio, D_DBUF_CTL_S0, 1u << 30, 1u << 30, 5000);
		need_pmdemand = true;
	}
	if ((s3d.dbuf_ctl_s1 & (1u << 31)) && !(d_rd(mmio, D_DBUF_CTL_S1) & (1u << 30))) {
		d_wr(mmio, D_DBUF_CTL_S1, s3d.dbuf_ctl_s1 | (1u << 31));
		(void)d_wait_mask(mmio, D_DBUF_CTL_S1, 1u << 30, 1u << 30, 5000);
		need_pmdemand = true;
	}

	/* Enable PW_2 and PW_A */
	if (!(d_rd(mmio, D_PWR_WELL_CTL2) & 0x4u)) {
		d_wr(mmio, D_PWR_WELL_CTL2, d_rd(mmio, D_PWR_WELL_CTL2) | 0x8u);
		(void)d_wait_mask(mmio, D_PWR_WELL_CTL2, 0x4u, 0x4u, 5000);
		(void)d_wait_mask(mmio, D_FUSE_STATUS, 1u << 25, 1u << 25, 5000);
		need_pmdemand = true;
	}
	if (!(d_rd(mmio, D_PWR_WELL_CTL2) & 0x400u)) {
		d_wr(mmio, D_PWR_WELL_CTL2, d_rd(mmio, D_PWR_WELL_CTL2) | 0x800u);
		(void)d_wait_mask(mmio, D_PWR_WELL_CTL2, 0x400u, 0x400u, 5000);
		(void)d_wait_mask(mmio, D_FUSE_STATUS, 1u << 21, 1u << 21, 5000);
		need_pmdemand = true;
	}

	/* Program BW_BUDDY and PMdemand only when core/power wells were re-initialized */
	if (need_pmdemand) {
		d_wr(mmio, D_BW_BUDDY0_PAGE_MASK, s3d.bw_buddy_page_mask[0]);
		d_wr(mmio, D_BW_BUDDY0_CTL, s3d.bw_buddy_ctl[0]);
		d_wr(mmio, D_BW_BUDDY1_PAGE_MASK, s3d.bw_buddy_page_mask[1]);
		d_wr(mmio, D_BW_BUDDY1_CTL, s3d.bw_buddy_ctl[1]);
		(void)d_wait_mask(mmio, D_PMDEMAND_REQ1, 1u << 31, 0, 10000);
		d_wr(mmio, D_PMDEMAND_REQ0, s3d.pmdemand[0]);
		d_wr(mmio, D_PMDEMAND_REQ1, s3d.pmdemand[1] & ~(1u << 31));
		d_wr(mmio, D_PMDEMAND_REQ1, s3d.pmdemand[1] | (1u << 31));
		(void)d_wait_mask(mmio, D_PMDEMAND_REQ1, 1u << 31, 0, 10000);
	}

	/* 2. Panel Power Sequencer (PPS) & AUX A */
	d_wr(mmio, D_PP_ON_DELAYS, s3d.pp_on_delays);
	d_wr(mmio, D_PP_OFF_DELAYS, s3d.pp_off_delays);
	d_wr(mmio, D_PP_CONTROL, s3d.pp_control | 0x0du);
	(void)d_wait_mask(mmio, D_PP_STATUS, 0x80000000u, 0x80000000u, 1000000);
	msleep(20);
	(void)aux_power_on(mmio);
	for (i = 0; i < 30; i++) {
		if (dpcd_rd(mmio, 0x000u, &rev, 1) == 1 && rev != 0)
			break;
		msleep(10);
	}
	for (i = 0; i < 3; i++) {
		if (dpcd_wr1(mmio, 0x600u, 0x01u) == 1)
			break;
		msleep(5);
	}

	/* 3. C10 PHY Reset, Ready, PLL Program, Lane Program, PLL Lock */
	d_wr(mmio, D_PORT_BUF_CTL1_A, d_rd(mmio, D_PORT_BUF_CTL1_A) & ~(1u << 11));
	d_wr(mmio, D_PORT_MSGBUS_TIMER(0), 0x0000a000u);
	d_wr(mmio, D_PORT_MSGBUS_TIMER(1), 0x0000a000u);
	d_wr(mmio, D_PORT_CLOCK_CTL_A, s3d.port_clock_ctl & ~0xff000000u);
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL1_A, 1u << 24, 1u << 24, 10000);

	/* Lane reset assert */
	d_wr(mmio, D_PORT_BUF_CTL2_A, d_rd(mmio, D_PORT_BUF_CTL2_A) | (3u << 30));
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL2_A, 3u << 28, 3u << 28, 2000);

	/* Request refclk on lane 0 */
	d_wr(mmio, D_PORT_CLOCK_CTL_A, d_rd(mmio, D_PORT_CLOCK_CTL_A) | (1u << 29));
	(void)d_wait_mask(mmio, D_PORT_CLOCK_CTL_A, 1u << 28, 1u << 28, 2000);

	/* Powerdown RESET -> setup powerdown -> de-assert lane reset -> READY */
	c10_powerdown_change(mmio, 0x2u);
	val = (d_rd(mmio, D_PORT_BUF_CTL2_A) & ~0xf0u) | 0x20u;
	d_wr(mmio, D_PORT_BUF_CTL2_A, val);
	d_wr(mmio, D_PORT_BUF_CTL3_A, 0x00000000u);

	d_wr(mmio, D_PORT_BUF_CTL2_A, d_rd(mmio, D_PORT_BUF_CTL2_A) & ~(3u << 30));
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL2_A, 3u << 28, 0, 30000);
	c10_powerdown_change(mmio, 0x2u);

	/* Program C10 PLL */
	for (lane = 0; lane < 2; lane++)
		c10_rmw(mmio, lane, C10_VDR_CTRL1, 0, C10_CTRL_MSGBUS_ACCESS, true);
	for (i = 0; i < 20; i++)
		(void)c10_write(mmio, 0, C10_VDR_PLL(i), s3d.c10_pll[i], (i % 4) ? false : true);
	(void)c10_write(mmio, 0, C10_VDR_CMN0, s3d.c10_cmn0, true);
	(void)c10_write(mmio, 0, C10_VDR_TX0, s3d.c10_tx0, true);
	for (lane = 0; lane < 2; lane++)
		c10_rmw(mmio, lane, C10_VDR_CUSTOM_WIDTH, 0x03u, (u8)(s3d.c10_cw & 0x03u), true);
	c10_rmw(mmio, 0, C10_VDR_CTRL1, 0, C10_CTRL_MASTER_LANE | C10_CTRL_UPDATE_CFG, true);

	/* Program PHY lanes (4 lanes enabled) */
	for (lane = 0; lane < 2; lane++) {
		c10_rmw(mmio, lane, C10_VDR_CTRL1, 0, C10_CTRL_MSGBUS_ACCESS, true);
		c10_rmw(mmio, lane, C10_VDR_TX_CTL2(1), 0x40u, (u8)(s3d.c10_txc2[lane][0] & 0x40u), true);
		c10_rmw(mmio, lane, C10_VDR_TX_CTL2(2), 0x40u, (u8)(s3d.c10_txc2[lane][1] & 0x40u), true);
		c10_rmw(mmio, lane, C10_VDR_CTRL1, 0, C10_CTRL_UPDATE_CFG, true);
	}

	/* DDI clock valfreq & PCLK PLL request/ack */
	d_wr(mmio, D_DDI_CLK_VALFREQ_A, s3d.ddi_clk_valfreq);
	d_wr(mmio, D_PORT_CLOCK_CTL_A, d_rd(mmio, D_PORT_CLOCK_CTL_A) | (1u << 31));
	(void)d_wait_mask(mmio, D_PORT_CLOCK_CTL_A, 1u << 30, 1u << 30, 10000);

	/* 4. Transcoder Clock, D2D Link, Signal Levels, DDI Enable, eDP Link Training */
	d_wr(mmio, D_TRANS_CLK_SEL_A, s3d.trans_clk_sel);
	d_wr(mmio, D_TRANS_DDI_FUNC_CTL2_A, s3d.trans_ddi_func_ctl2);
	d_wr(mmio, D_TRANS_DDI_FUNC_CTL_A, s3d.trans_ddi_func_ctl & ~(1u << 31));

	/* DP_TP_CTL_A: ENABLE + ENHANCED_FRAME + PAT1 (0) */
	d_wr(mmio, D_DP_TP_CTL_A, (s3d.dp_tp_ctl & ~(7u << 8)) | (1u << 31));
	(void)d_rd(mmio, D_DP_TP_CTL_A);

	/* Enable D2D Link */
	d_wr(mmio, D_PORT_BUF_CTL1_A, d_rd(mmio, D_PORT_BUF_CTL1_A) | (1u << 29));
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL1_A, 1u << 28, 1u << 28, 2000);

	/* Initial signal levels & PORT_BUF_CTL1 width/data-width/reversal */
	c10_set_signal_levels(mmio, train, s3d.c10_cmn3, s3d.c10_tx1);
	val = d_rd(mmio, D_PORT_BUF_CTL1_A);
	val &= ~((7u << 1) | (3u << 18) | (1u << 16));
	val |= (s3d.port_buf_ctl1 & ((7u << 1) | (3u << 18) | (1u << 16)));
	d_wr(mmio, D_PORT_BUF_CTL1_A, val);

	/* Enable DDI_BUF_CTL_A and wait PHY_IDLE == 0 */
	d_wr(mmio, D_DDI_BUF_CTL_A, s3d.ddi_buf_ctl | (1u << 31));
	(void)d_rd(mmio, D_DDI_BUF_CTL_A);
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL1_A, 1u << 7, 0, 2000);

	/* Write DPCD link config (NEVER write 0x100 when eDP 1.4 uses 0x115!) */
	(void)dpcd_wr1(mmio, 0x107u, s3d.downspread_ctrl);
	(void)dpcd_wr1(mmio, 0x108u, s3d.coding_set);
	(void)dpcd_wr1(mmio, 0x10au, s3d.edp_cfg_set);
	if (s3d.link_bw_set != 0) {
		(void)dpcd_wr1(mmio, 0x100u, s3d.link_bw_set);
		(void)dpcd_wr1(mmio, 0x101u, s3d.lane_count_set);
	} else {
		(void)dpcd_wr1(mmio, 0x101u, s3d.lane_count_set);
		(void)dpcd_wr1(mmio, 0x115u, s3d.link_rate_set);
	}

	lanes = s3d.lane_count_set & 0x1fu;
	if (lanes == 0)
		lanes = 4;

	/* CR loop (up to 10 tries) */
	for (i = 0; i < 10; i++) {
		if (i == 0) {
			cfg[0] = 0x21u;	/* TPS1 + scrambling disabled */
			memcpy(&cfg[1], train, 4);
			(void)dpcd_wr(mmio, 0x102u, cfg, 5);
		} else {
			c10_set_signal_levels(mmio, train, s3d.c10_cmn3, s3d.c10_tx1);
			(void)dpcd_wr(mmio, 0x103u, train, 4);
		}
		udelay(500);
		if (dpcd_rd(mmio, 0x202u, st, 6) != 6)
			continue;
		if (lanes == 4 ? ((st[0] & 0x11u) == 0x11u && (st[1] & 0x11u) == 0x11u) :
		    lanes == 2 ? ((st[0] & 0x11u) == 0x11u) :
				 ((st[0] & 0x01u) == 0x01u)) {
			cr_ok = 1;
			break;
		}
		for (lane = 0; lane < 4; lane++) {
			u8 adj = (lane < 2) ? (u8)(st[4] >> (4 * lane)) : (u8)(st[5] >> (4 * (lane - 2)));
			u8 sw = adj & 3u;
			u8 pe = (adj >> 2) & 3u;
			if (pe > 3u - sw)
				pe = (u8)(3u - sw);
			train[lane] = (u8)(sw | (sw == 3u ? 4u : 0u) | (pe << 3) | (pe == 3u ? 32u : 0u));
		}
	}

	/* EQ loop (up to 6 tries) */
	if (s3d.max_lanes & 0x40u) {
		eq_tp_pat = 4u << 8;	/* TPS3 */
		eq_dpcd_pat = 0x23u;
	} else {
		eq_tp_pat = 1u << 8;	/* TPS2 */
		eq_dpcd_pat = 0x22u;
	}
	d_wr(mmio, D_DP_TP_CTL_A, (s3d.dp_tp_ctl & ~(7u << 8)) | eq_tp_pat | (1u << 31));
	(void)d_rd(mmio, D_DP_TP_CTL_A);
	for (i = 0; i < 6; i++) {
		if (i == 0) {
			cfg[0] = eq_dpcd_pat;
			memcpy(&cfg[1], train, 4);
			(void)dpcd_wr(mmio, 0x102u, cfg, 5);
		} else {
			c10_set_signal_levels(mmio, train, s3d.c10_cmn3, s3d.c10_tx1);
			(void)dpcd_wr(mmio, 0x103u, train, 4);
		}
		msleep(10);
		if (dpcd_rd(mmio, 0x202u, st, 6) != 6)
			continue;
		if (lanes == 4 ? (st[0] == 0x77u && st[1] == 0x77u && (st[2] & 0x01u)) :
		    lanes == 2 ? (st[0] == 0x77u && (st[2] & 0x01u)) :
				 ((st[0] & 0x07u) == 0x07u && (st[2] & 0x01u))) {
			eq_ok = 1;
			break;
		}
		for (lane = 0; lane < 4; lane++) {
			u8 adj = (lane < 2) ? (u8)(st[4] >> (4 * lane)) : (u8)(st[5] >> (4 * (lane - 2)));
			u8 sw = adj & 3u;
			u8 pe = (adj >> 2) & 3u;
			if (pe > 3u - sw)
				pe = (u8)(3u - sw);
			train[lane] = (u8)(sw | (sw == 3u ? 4u : 0u) | (pe << 3) | (pe == 3u ? 32u : 0u));
		}
	}

	/* Stop training -> Normal */
	d_wr(mmio, D_DP_TP_CTL_A, (s3d.dp_tp_ctl & ~(7u << 8)) | (3u << 8) | (1u << 31));
	(void)d_rd(mmio, D_DP_TP_CTL_A);
	(void)dpcd_wr1(mmio, 0x102u, 0x00u);
	(void)dpcd_wr1(mmio, 0x10au, s3d.edp_cfg_set);

	/* 5. Transcoder A, Pipe A, VRR, Watermarks, GGTT PTEs, Primary Plane 1A */
	d_wr(mmio, D_PIPE_SRCSZ_A, s3d.pipe_srcsz);
	d_wr(mmio, D_PIPE_MISC2_A, s3d.pipe_misc2);
	d_wr(mmio, D_PIPE_MISC_A, s3d.pipe_misc);
	d_wr(mmio, D_PIPE_CHICKEN_A, s3d.pipe_chicken);
	d_wr(mmio, D_PIPE_MBUS_DBOX_CTL_A, s3d.pipe_mbus_dbox_ctl);
	d_wr(mmio, D_PIPE_GAMMA_MODE_A, s3d.pipe_gamma_mode);
	d_wr(mmio, D_PIPE_CSC_MODE_A, s3d.pipe_csc_mode);

	d_wr(mmio, D_PIPE_DATA_M1_A, s3d.data_m1);
	d_wr(mmio, D_PIPE_DATA_N1_A, s3d.data_n1);
	d_wr(mmio, D_PIPE_LINK_M1_A, s3d.link_m1);
	d_wr(mmio, D_PIPE_LINK_N1_A, s3d.link_n1);

	d_wr(mmio, D_HTOTAL_A, s3d.htotal);
	d_wr(mmio, D_HBLANK_A, s3d.hblank);
	d_wr(mmio, D_HSYNC_A, s3d.hsync);
	d_wr(mmio, D_VTOTAL_A, s3d.vtotal);
	d_wr(mmio, D_VBLANK_A, s3d.vblank);
	d_wr(mmio, D_VSYNC_A, s3d.vsync);

	d_wr(mmio, D_TRANS_MSA_MISC_A, s3d.trans_msa_misc);
	d_wr(mmio, D_MTL_CHICKEN_TRANS_A, s3d.mtl_chicken_trans);
	d_wr(mmio, D_WM_LINETIME_A, s3d.wm_linetime);

	d_wr(mmio, D_TRANS_VRR_VMAX_A, s3d.vrr_vmax);
	d_wr(mmio, D_TRANS_VRR_VMIN_A, s3d.vrr_vmin);
	d_wr(mmio, D_TRANS_VRR_FLIPLINE_A, s3d.vrr_flipline);
	d_wr(mmio, D_TRANS_VRR_CTL_A, s3d.vrr_ctl);

	d_wr(mmio, D_TRANS_DDI_FUNC_CTL_A, s3d.trans_ddi_func_ctl | (1u << 31));
	d_wr(mmio, D_TRANS_CONF_A, 1u << 31);
	(void)d_wait_mask(mmio, D_TRANS_CONF_A, 1u << 30, 1u << 30, 50000);

	/* Restore GOP framebuffer GGTT PTEs */
	ggtt = to_gt(i915)->ggtt;
	if (ggtt && ggtt->gsm && s3d.ggtt_ptes && s3d.ggtt_pages) {
		volatile u64 *gtt = (volatile u64 *)ggtt->gsm;
		u32 first = s3d.ggtt_surf >> 12;
		for (i = 0; i < (int)s3d.ggtt_pages; i++)
			gtt[first + (u32)i] = s3d.ggtt_ptes[i];
		(void)gtt[first + s3d.ggtt_pages - 1u];
		d_wr(mmio, D_GFX_FLSH_CNTL, 1u);
		d_wr(mmio, D_GUC_TLB_INV, 1u);
	}

	d_wr(mmio, D_CUR_BUF_CFG_A, s3d.cur_buf_cfg);
	for (i = 0; i < 8; i++)
		d_wr(mmio, D_CUR_WM0_A + (u32)i * 4u, s3d.cur_wm[i]);
	d_wr(mmio, D_CUR_WM_TRANS_A, s3d.cur_wm_trans);

	d_wr(mmio, D_PLANE_BUF_CFG_1_A, s3d.plane_buf_cfg);
	for (i = 0; i < 8; i++)
		d_wr(mmio, D_PLANE_WM0_1_A + (u32)i * 4u, s3d.plane_wm[i]);
	d_wr(mmio, D_PLANE_WM_TRANS_1_A, s3d.plane_wm_trans);

	d_wr(mmio, D_PLANE_STRIDE_1_A, s3d.plane_stride & 0xfffu);
	d_wr(mmio, D_PLANE_POS_1_A, s3d.plane_pos);
	d_wr(mmio, D_PLANE_SIZE_1_A, s3d.plane_size);
	d_wr(mmio, D_PLANE_OFFSET_1_A, s3d.plane_offset);
	d_wr(mmio, D_PLANE_COLOR_CTL_1_A, s3d.plane_color_ctl);
	d_wr(mmio, D_PLANE_CTL_1_A, s3d.plane_ctl);
	d_wr(mmio, D_PLANE_SURF_1_A, s3d.plane_surf);

	/* Clear temporary VDD force while keeping PANEL_POWER_ON | BACKLIGHT_ENABLE */
	d_wr(mmio, D_PP_CONTROL, s3d.pp_control);

	/* Restore boot VESA eDP backlight DPCD before Intel TCON nits control */
	if (s3d.has_edp_bl)
		(void)dpcd_wr(mmio, 0x720u, s3d.edp_bl, 8);

	/* Restore Intel TCON AUX backlight (9 bytes clears dGPU OUI device string at 0x303..0x308) */
	if (s3d.has_tcon) {
		static const u8 oui[9] = { 0x00u, 0xaau, 0x01u, 0, 0, 0, 0, 0, 0 };
		u8 ctl = 0;
		(void)dpcd_wr(mmio, 0x300u, oui, 9);
		msleep(30);
		if (s3d.mux_parked) {
			static const u8 zero_nits[4] = { 0, 0, 0, 0 };
			(void)dpcd_wr(mmio, 0x354u, zero_nits, 4);
		} else {
			(void)dpcd_wr(mmio, 0x354u, s3d.tcon_nits, 4);
		}
		if (dpcd_rd(mmio, 0x344u, &ctl, 1) == 1 && !(ctl & 0x10u))
			(void)dpcd_wr1(mmio, 0x344u, (u8)(ctl | 0x10u));
	}

	frm0 = d_rd(mmio, D_PIPE_FRMCOUNT_A);
	msleep(20);
	frm1 = d_rd(mmio, D_PIPE_FRMCOUNT_A);

	arm_pipe_a_underrun_latch(mmio);

	printf("xegfx: display S3 resume done (pw=%08x cdclk=%08x/%08x pclk=%08x cr=%d eq=%d dp=%02x/%02x/%02x tr=%02x tconf=%08x frm=%u->%u surf=%08x cbuf=%08x pbuf=%08x dbox=%08x bwb0=%08x/%08x bwb1=%08x/%08x ier=%08x iir=%08x)\n",
	       d_rd(mmio, D_PWR_WELL_CTL2),
	       d_rd(mmio, D_CDCLK_CTL), d_rd(mmio, D_CDCLK_PLL_ENABLE),
	       d_rd(mmio, D_PORT_CLOCK_CTL_A),
	       cr_ok, eq_ok, st[0], st[1], st[2], train[0],
	       d_rd(mmio, D_TRANS_CONF_A), frm0, frm1,
	       d_rd(mmio, D_PLANE_SURF_1_A),
	       d_rd(mmio, D_CUR_BUF_CFG_A),
	       d_rd(mmio, D_PLANE_BUF_CFG_1_A),
	       d_rd(mmio, D_PIPE_MBUS_DBOX_CTL_A),
	       d_rd(mmio, D_BW_BUDDY0_CTL), d_rd(mmio, D_BW_BUDDY0_PAGE_MASK),
	       d_rd(mmio, D_BW_BUDDY1_CTL), d_rd(mmio, D_BW_BUDDY1_PAGE_MASK),
	       d_rd(mmio, D_DE_PIPE_IER_A), d_rd(mmio, D_DE_PIPE_IIR_A));
	if (cr_ok && eq_ok && frm1 != frm0)
		s3d.mux_parked = 0;
	pci_dev_put(pdev);
	return (cr_ok && eq_ok && frm1 != frm0) ? 0 : -EIO;
}

int
xg_i915_display_mux_status(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev;
	volatile u8 *mmio;
	int mask = 0;

	if (s3d.valid)
		mask |= 0x01;
	if (s3d.has_tcon)
		mask |= 0x10;
	if (s3d.mux_parked)
		mask |= 0x20;
	i915 = xg_disp_find_i915(&pdev);
	if (!i915)
		return mask;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (mmio) {
		if (d_rd(mmio, D_TRANS_CONF_A) & 0x80000000u)
			mask |= 0x02;
		if (d_rd(mmio, D_DDI_BUF_CTL_A) & 0x80000000u)
			mask |= 0x04;
		if (d_rd(mmio, D_PP_STATUS) & 0x80000000u)
			mask |= 0x08;
	}
	pci_dev_put(pdev);
	return mask;
}

int
xg_i915_display_mux_teardown(void)
{
	struct drm_i915_private *i915;
	struct pci_dev *pdev;
	volatile u8 *mmio;
	u32 frm0, v;
	int i;

	if (!s3d.valid)
		return -EINVAL;
	xg_i915_display_s3_suspend();
	i915 = xg_disp_find_i915(&pdev);
	if (!i915)
		return -ENODEV;
	mmio = (volatile u8 *)to_gt(i915)->uncore->regs;
	if (!mmio) {
		pci_dev_put(pdev);
		return -ENODEV;
	}
	if (!(d_rd(mmio, D_TRANS_CONF_A) & 0x80000000u)) {
		s3d.mux_parked = 1;
		printf("xegfx: display mux teardown skipped (Transcoder A already off)\n");
		pci_dev_put(pdev);
		return 0;
	}

	/* 0. Blank OLED backlight to 0 nits before tearing down eDP & switching MUX */
	if (s3d.has_tcon) {
		static const u8 zero_nits[4] = { 0, 0, 0, 0 };
		(void)dpcd_wr(mmio, 0x354u, zero_nits, 4);
		msleep(10);
	}

	/* 1. Disable Cursor A & Primary Plane 1A, wait up to 1 frame (25 ms) */
	if (d_rd(mmio, D_CUR_CTL_A) != 0) {
		d_wr(mmio, D_CUR_CTL_A, 0);
		d_wr(mmio, D_CUR_BASE_A, 0);
	}
	frm0 = d_rd(mmio, D_PIPE_FRMCOUNT_A);
	v = d_rd(mmio, D_PLANE_CTL_1_A);
	if (v & 0x80000000u) {
		d_wr(mmio, D_PLANE_CTL_1_A, v & ~0x80000000u);
		d_wr(mmio, D_PLANE_SURF_1_A, d_rd(mmio, D_PLANE_SURF_1_A));
		for (i = 0; i < 25; i++) {
			if (d_rd(mmio, D_PIPE_FRMCOUNT_A) != frm0)
				break;
			msleep(1);
		}
	}

	/* 2. Disable VRR & Transcoder A */
	v = d_rd(mmio, D_TRANS_VRR_CTL_A);
	if (v & 0x80000000u) {
		d_wr(mmio, D_TRANS_VRR_CTL_A, v & ~0x80000000u);
		(void)d_wait_mask(mmio, D_TRANS_VRR_CTL_A, 1u << 30, 0, 20000);
	}
	d_wr(mmio, D_TRANS_CONF_A, d_rd(mmio, D_TRANS_CONF_A) & ~0x80000000u);
	(void)d_wait_mask(mmio, D_TRANS_CONF_A, 1u << 30, 0, 50000);

	/* 3. Disable TRANS_DDI_FUNC_CTL_A */
	d_wr(mmio, D_TRANS_DDI_FUNC_CTL_A, d_rd(mmio, D_TRANS_DDI_FUNC_CTL_A) & ~0x80000000u);

	/* 4. Disable DDI_BUF_CTL_A and wait PHY_IDLE == 1 */
	d_wr(mmio, D_DDI_BUF_CTL_A, d_rd(mmio, D_DDI_BUF_CTL_A) & ~0x80000000u);
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL1_A, 1u << 7, 1u << 7, 5000);

	/* 5. Disable D2D link, then DP_TP_CTL_A (matches Display 14 xgd_teardown_traced order) */
	d_wr(mmio, D_PORT_BUF_CTL1_A, d_rd(mmio, D_PORT_BUF_CTL1_A) & ~(1u << 29));
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL1_A, 1u << 28, 0, 5000);
	d_wr(mmio, D_DP_TP_CTL_A, d_rd(mmio, D_DP_TP_CTL_A) & ~0x80000000u);

	/* 6. Clear TRANS_CLK_SEL_A and PCLK_PLL_REQUEST */
	d_wr(mmio, D_TRANS_CLK_SEL_A, 0);
	d_wr(mmio, D_PORT_CLOCK_CTL_A, d_rd(mmio, D_PORT_CLOCK_CTL_A) & ~(1u << 31));
	(void)d_wait_mask(mmio, D_PORT_CLOCK_CTL_A, 1u << 30, 0, 10000);

	/* 7. C10 PHY powerdown, lane reset assert, refclk release */
	c10_powerdown_change(mmio, 0x3u);
	d_wr(mmio, D_PORT_BUF_CTL2_A, d_rd(mmio, D_PORT_BUF_CTL2_A) | (3u << 30));
	(void)d_wait_mask(mmio, D_PORT_BUF_CTL2_A, 3u << 28, 3u << 28, 5000);
	d_wr(mmio, D_PORT_CLOCK_CTL_A, d_rd(mmio, D_PORT_CLOCK_CTL_A) & ~(1u << 29));
	(void)d_wait_mask(mmio, D_PORT_CLOCK_CTL_A, 1u << 28, 0, 5000);

	/* 8. Preserve D_PP_CONTROL so panel VDD/BL remain up across the MUX switch */
	s3d.mux_parked = 1;
	printf("xegfx: display mux teardown done (tconf=%08x ddi=%08x pbuf1=%08x pclk=%08x ppst=%08x)\n",
	       d_rd(mmio, D_TRANS_CONF_A),
	       d_rd(mmio, D_DDI_BUF_CTL_A),
	       d_rd(mmio, D_PORT_BUF_CTL1_A),
	       d_rd(mmio, D_PORT_CLOCK_CTL_A),
	       d_rd(mmio, D_PP_STATUS));
	pci_dev_put(pdev);
	return 0;
}

int
xg_i915_display_mux_bringup(void)
{
	if (!s3d.valid)
		return -EINVAL;
	return xg_i915_display_s3_resume();
}
