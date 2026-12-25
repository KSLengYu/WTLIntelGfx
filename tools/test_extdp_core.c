/* Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT */
/*
 * Host register-model unit test for xg_extdp_core.h and xeflip_core.h.
 * Tests Display 14 (Arrow Lake XELPDP) TC/C20/TBT/MBUS/Pipe B bring-up,
 * zero-write probe invariant, 2-lane Pin D isolation, fault-injection rollback,
 * and dual-head xeflip GGTT non-overlap.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../shim/include/xg_extdp_core.h"
#include "../kexts/XeGfxAccel/accel/xeflip_core.h"

static int g_failures = 0;

#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
		g_failures++; \
		return 1; \
	} \
} while (0)

struct sim {
	uint32_t regs[0x180000u / 4u];
	uint8_t c20_vdr[4][2][0x1000];
	uint16_t c20_sram[4][2][0x10000];
	uint16_t c20_wr_addr[4][2];
	uint16_t c20_rd_addr[4][2];
	uint8_t c20_wr_hi[4][2];
	uint8_t c20_wr_data_hi[4][2];
	uint8_t dpcd[4][0x700];
	uint8_t dpcd_ext[4][16];
	uint8_t lttpr[4][0x300];
	int lttpr_cr_tries[4];
	int lttpr_eq_tries[4];
	int lttpr_10_cleared[4];
	int dprx_touched_c20_vdr;
	uint8_t edid[4][256];
	uint32_t edid_len[4];
	uint8_t aux_rx[4][20];
	int aux_rx_len[4];
	uint32_t i2c_off[4];
	uint32_t mmio_writes;
	uint32_t pcode_calls;
	uint32_t msgbus_writes[4][2];
	uint32_t lane1_reset_touches;
	uint32_t c20_sram_writes;
	uint32_t pwb_writes;
	uint32_t pipe_a_writes;
	uint32_t pipe_a_shrink_before_unjoin;
	int mbus_unjoin_seen;
	int tccold_blocked;
	int cr_tries, eq_tries;
	int unplug_at_cr;
	int unplug_at_eq;
	int fail_tccold;
	int fail_tcss_pwr;
	int fail_aux;
	int fail_pll_lock;
	int fail_cr;
	int fail_eq;
	int fail_frmcount;
	int dpcd_102_cleared_before_normal;
	int transconf_before_plane;
	int tc_active;
	int tbt_mode;
	uint32_t first_dpcd_addr;
	int burst_107_108;
	int dpcd_108_rechecked;
	uint8_t ddc_last_tx[16];
	uint32_t ddc_tx_len;
	uint8_t ddc_reply[16];
	uint32_t ddc_reply_pos;
	int ddc_defer_left;
	int ddc_tx_had_stop;
	int aud_wake_low_seen;
};

static struct sim g_sim;

static void make_edid(uint8_t e[128], uint32_t clk_khz, uint16_t ha, uint16_t hb,
		      uint16_t hso, uint16_t hsw, uint16_t va, uint16_t vb,
		      uint16_t vso, uint16_t vsw, const char *name)
{
	uint8_t *d = e + 54, sum = 0;
	int i;
	memset(e, 0, 128);
	e[1] = e[2] = e[3] = e[4] = e[5] = e[6] = 0xFFu;
	e[8] = 0x10; e[9] = 0xAC; e[10] = 0x34; e[11] = 0x12;
	e[21] = 60; e[22] = 34;
	/* DTD 0 */
	uint16_t c10 = (uint16_t)(clk_khz / 10u);
	d[0] = (uint8_t)(c10 & 0xFFu); d[1] = (uint8_t)(c10 >> 8);
	d[2] = (uint8_t)(ha & 0xFFu); d[3] = (uint8_t)(hb & 0xFFu);
	d[4] = (uint8_t)(((ha >> 8) << 4) | ((hb >> 8) & 0xFu));
	d[5] = (uint8_t)(va & 0xFFu); d[6] = (uint8_t)(vb & 0xFFu);
	d[7] = (uint8_t)(((va >> 8) << 4) | ((vb >> 8) & 0xFu));
	d[8] = (uint8_t)(hso & 0xFFu); d[9] = (uint8_t)(hsw & 0xFFu);
	d[10] = (uint8_t)(((vso & 0xFu) << 4) | (vsw & 0xFu));
	d[11] = (uint8_t)((((hso >> 8) & 3u) << 6) | (((hsw >> 8) & 3u) << 4) |
			  (((vso >> 4) & 3u) << 2) | ((vsw >> 4) & 3u));
	d[17] = 0x1E;
	/* Monitor name descriptor */
	d = e + 72;
	d[3] = 0xFC;
	for (i = 0; i < 13 && name[i]; i++)
		d[5 + i] = (uint8_t)name[i];
	for (; i < 13; i++)
		d[5 + i] = ' ';
	for (i = 0; i < 127; i++)
		sum = (uint8_t)(sum + e[i]);
	e[127] = (uint8_t)(0u - sum);
}

static void make_vbt(uint8_t *v, uint32_t *len_out)
{
	memset(v, 0, 512);
	memcpy(v, "$VBT ARROWLAKE", 14);
	v[20] = 250; v[21] = 0;
	v[28] = 48; /* bdb offset */
	memcpy(v + 48, "BIOS_DATA_BLOCK ", 16);
	v[48 + 16] = 0; v[48 + 17] = 1;
	v[48 + 18] = 22;  v[48 + 19] = 0;
	v[48 + 20] = 100; v[48 + 21] = 0;
	/* BDB block 2 (general definitions) */
	uint8_t *b = v + 48 + 22;
	b[0] = 2; /* id */
	b[1] = 5 + 39; b[2] = 0; /* size */
	b[3 + 4] = 39; /* child_dev_size */
	uint8_t *c = b + 3 + 5;
	c[0] = 0x08; c[1] = 0x00; /* handle */
	c[2] = 0xC6; c[3] = 0x60; /* device_type DP */
	c[16] = 15; /* DVO_PORT_DPG -> TC2 */
	c[24] = 0x02; /* dp_support */
	c[25] = 0x50; /* aux_ch */
	c[33] = 0x03; /* is_type_c | is_tbt */
	*len_out = 256;
}

static void sim_init(int tc, int pin_assign, int tbt, int mbus_join, int pipe_a_end)
{
	int i;
	memset(&g_sim, 0, sizeof(g_sim));
	g_sim.tc_active = tc;
	g_sim.tbt_mode = tbt;
	g_sim.regs[XGD_DSSM / 4] = 2u << 29; /* 38.4 MHz */
	g_sim.regs[XGD_CDCLK_PLL_ENABLE / 4] = XGD_CDCLK_PLL_EN_BIT | XGD_CDCLK_PLL_LOCK | 34u;
	g_sim.regs[XGD_CDCLK_CTL / 4] = 0u; /* div 2 -> 652.8 MHz */
	g_sim.regs[XGD_PWR_WELL_CTL2 / 4] = XGD_PW1_ST | XGD_PW1_REQ | XGD_PW2_ST | XGD_PW2_REQ | XGD_PWA_ST | XGD_PWA_REQ;
	g_sim.regs[XGD_FUSE_STATUS / 4] = XGD_FUSE_PG1 | XGD_FUSE_PG2 | XGD_FUSE_PGA;
	g_sim.regs[XGD_DBUF_CTL_S0 / 4] = XGD_DBUF_POWER_REQ | XGD_DBUF_POWER_STATE;
	g_sim.regs[XGD_DBUF_CTL_S1 / 4] = XGD_DBUF_POWER_REQ | XGD_DBUF_POWER_STATE;
	g_sim.regs[XGD_MBUS_CTL / 4] = mbus_join ? (XGD_MBUS_JOIN | XGD_MBUS_HASH_1X4) : XGD_MBUS_JOIN_PIPE_NONE;
	g_sim.regs[XGD_MTL_LAT_LP0_LP1 / 4] = (6u) | (10u << 16);
	g_sim.regs[XGD_MTL_LAT_LP2_LP3 / 4] = (15u) | (20u << 16);
	g_sim.regs[XGD_MTL_LAT_LP4_LP5 / 4] = (25u) | (30u << 16);
	g_sim.regs[XGD_PMDEMAND_REQ1 / 4] = (480u << 20) | (270u << 8) | 1u;
	/* Pipe A active 2560x1600@165Hz */
	g_sim.regs[XGD_TRANS_CONF_A / 4] = XGD_TRANS_CONF_ENABLE | XGD_TRANS_CONF_STATE;
	g_sim.regs[XGD_PLANE_SIZE_1_A / 4] = (1599u << 16) | 2559u;
	g_sim.regs[XGD_PLANE_BUF_CFG_1_A / 4] = ((uint32_t)pipe_a_end << 16) | 0u;
	g_sim.regs[XGD_PLANE_WM0_1_A / 4] = XGD_BIT(31) | (10u << 14) | 200u;
	g_sim.regs[XGD_PLANE_SURF_1_A / 4] = 0xFF000000u;
	g_sim.regs[XGD_PIPE_FRMCOUNT_A / 4] = 100u;

	if (tc >= 0 && tc < 4) {
		g_sim.regs[XGD_PICA_ISR / 4] = tbt ? XGD_BIT((uint32_t)tc) : XGD_BIT(16u + (uint32_t)tc);
		g_sim.regs[XGD_TCSS_DDI_STATUS(tc) / 4] = XGD_TCSS_READY | (tbt ? XGD_TCSS_HPD_TBT : XGD_TCSS_HPD_ALT);
		g_sim.regs[XGD_DFLEXPA1(tc / 2) / 4] = (uint32_t)pin_assign << (4u * (uint32_t)(tc % 2));
		g_sim.regs[XGD_PORT_BUF_CTL1(tc) / 4] = XGD_PB1_SOC_PHY_READY | XGD_PB1_PHY_IDLE;
		g_sim.dpcd[tc][0] = 0x14;
		g_sim.dpcd[tc][1] = 0x1E; /* HBR3 */
		g_sim.dpcd[tc][2] = 0xC4; /* 4 lanes + TPS3 + enhanced */
		make_edid(g_sim.edid[tc], 586000u, 2560u, 160u, 48u, 32u, 1440u, 81u, 3u, 5u, "SIM-QHD144");
		g_sim.edid_len[tc] = 128;
		for (i = 0; i < 4; i++)
			g_sim.c20_vdr[i][0][XGD_C20_SERDES_RATE] = 0x00;
	}
}

static xg_u32 sim_rd(void *ctx, xg_u32 off)
{
	struct sim *s = (struct sim *)ctx;
	if (off == XGD_PIPE_FRMCOUNT_A)
		return ++s->regs[off / 4];
	if (off == XGD_PIPE_FRMCOUNT_B || off == XGD_PIPE_FRMCOUNT_B + 0x1000u) {
		xg_u32 tc_off = (off == XGD_PIPE_FRMCOUNT_B) ? XGD_TRANS_CONF_B : (XGD_TRANS_CONF_B + 0x1000u);
		if (!s->fail_frmcount && (s->regs[tc_off / 4] & XGD_TRANS_CONF_STATE))
			s->regs[off / 4]++;
		return s->regs[off / 4];
	}
	if (off == XGD_PIPE_CRC_RES_1_B)
		return (s->regs[XGD_PIPE_CRC_CTL_B / 4] & XGD_BIT(31)) ? 0xCAFEBABEu : 0u;
	if (off == XGD_PIPE_CRC_RES_1_B + 0x1000u)
		return (s->regs[(XGD_PIPE_CRC_CTL_B + 0x1000u) / 4] & XGD_BIT(31)) ? 0xDEADBEEFu : 0u;
	return s->regs[off / 4];
}

static void sim_handle_aux(struct sim *s, int tc, xg_u32 ctl)
{
	uint8_t tx[20];
	uint32_t txn = (ctl >> 20) & 0x1Fu;
	int i;
	for (i = 0; i < (int)txn && i < 20; i++)
		tx[i] = (uint8_t)(s->regs[XGD_AUX_DATA(tc, i / 4) / 4] >> (24 - 8 * (i & 3)));
	if (s->fail_aux || tc != s->tc_active) {
		s->regs[XGD_AUX_CTL(tc) / 4] = (ctl & ~XGD_AUX_SEND_BUSY) | XGD_AUX_TIMEOUT_ERR | XGD_AUX_DONE;
		return;
	}
	if (s->tbt_mode && !(ctl & XGD_AUX_TBT_IO)) {
		s->regs[XGD_AUX_CTL(tc) / 4] = (ctl & ~XGD_AUX_SEND_BUSY) | XGD_AUX_TIMEOUT_ERR | XGD_AUX_DONE;
		return;
	}
	memset(s->aux_rx[tc], 0, 20);
	if ((tx[0] & 0xF0u) == 0x90u) { /* DPCD RD */
		uint32_t addr = ((uint32_t)(tx[0] & 0xFu) << 16) | ((uint32_t)tx[1] << 8) | tx[2];
		int n = tx[3] + 1;
		if (s->first_dpcd_addr == 0u)
			s->first_dpcd_addr = addr ? addr : 0xFFFFFFFFu;
		if (addr == 0x108u && s->lttpr_10_cleared[tc] == 1)
			s->dpcd_108_rechecked++;
		s->aux_rx[tc][0] = 0x00;
		if (addr >= 0xF0000u && addr + (uint32_t)n <= 0xF0300u) {
			uint32_t off = addr - 0xF0000u;
			if (addr == 0xF0030u) {
				uint8_t st[13];
				uint8_t tp = s->lttpr[tc][0x10] & 0x0Fu;
				memset(st, 0, sizeof(st));
				if (s->lttpr_10_cleared[tc] && tp == 0u) {
					st[0] = 0x77; st[1] = 0x77; st[2] = 0x01;
				} else if (tp == 1u) {
					s->lttpr_cr_tries[tc]++;
					if (s->lttpr_cr_tries[tc] >= 2) { st[0] = 0x11; st[1] = 0x11; }
					else { st[3] = 0x11; st[4] = 0x11; }
				} else if (tp == 2u || tp == 3u || tp == 7u) {
					s->lttpr_eq_tries[tc]++;
					if (s->lttpr_eq_tries[tc] >= 2) { st[0] = 0x77; st[1] = 0x77; st[2] = 0x01; }
					else { st[0] = 0x11; st[1] = 0x11; st[3] = 0x22; st[4] = 0x22; }
				}
				memcpy(&s->aux_rx[tc][1], st, (size_t)n);
			} else {
				memcpy(&s->aux_rx[tc][1], &s->lttpr[tc][off], (size_t)n);
			}
		} else if (addr == 0x200u) {
			uint8_t st[8] = { 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
			if (s->dpcd[tc][0x102] == 0u) {
				st[2] = 0x77; st[3] = 0x77; st[4] = 0x01; st[5] = 0x03;
			}
			memcpy(&s->aux_rx[tc][1], st, (size_t)n);
		} else if (addr == 0x210u) {
			memset(&s->aux_rx[tc][1], 0, (size_t)n);
		} else if (addr == 0x202u) {
			uint8_t st[6] = { 0, 0, 0, 0, 0, 0 };
			uint8_t tp = s->dpcd[tc][0x102] & 0x0Fu;
			if (tp == 1u) {
				s->cr_tries++;
				if (s->unplug_at_cr && s->cr_tries >= s->unplug_at_cr)
					s->regs[XGD_PICA_ISR / 4] = 0u;
				if (!s->fail_cr && s->cr_tries >= 2) {
					st[0] = 0x11; st[1] = 0x11;
				} else {
					st[4] = 0x11; st[5] = 0x11;
				}
			} else if (tp == 2u || tp == 3u || tp == 7u) {
				s->eq_tries++;
				if (s->unplug_at_eq && s->eq_tries >= s->unplug_at_eq)
					s->regs[XGD_PICA_ISR / 4] = 0u;
				if (!s->fail_eq && s->eq_tries >= 2) {
					st[0] = 0x77; st[1] = 0x77; st[2] = 0x01;
				} else {
					st[0] = 0x11; st[1] = 0x11;
					st[4] = 0x22; st[5] = 0x22;
				}
			}
			memcpy(&s->aux_rx[tc][1], st, (size_t)n);
		} else if (addr >= 0x2200u && addr + (uint32_t)n <= 0x2210u) {
			memcpy(&s->aux_rx[tc][1], &s->dpcd_ext[tc][addr - 0x2200u], (size_t)n);
		} else if (addr == 0x2002u && n <= 6) {
			memset(&s->aux_rx[tc][1], 0, (size_t)n);
		} else if (addr + (uint32_t)n <= 0x700u) {
			memcpy(&s->aux_rx[tc][1], &s->dpcd[tc][addr], (size_t)n);
		} else {
			memset(&s->aux_rx[tc][1], 0, (size_t)n);
		}
		s->aux_rx_len[tc] = 1 + n;
	} else if ((tx[0] & 0xF0u) == 0x80u) { /* DPCD WR */
		uint32_t addr = ((uint32_t)(tx[0] & 0xFu) << 16) | ((uint32_t)tx[1] << 8) | tx[2];
		int n = tx[3] + 1;
		if (addr == 0x107u && n == 2)
			s->burst_107_108 = 1;
		if (addr >= 0xF0000u && addr + (uint32_t)n <= 0xF0300u) {
			uint32_t off = addr - 0xF0000u;
			memcpy(&s->lttpr[tc][off], &tx[4], (size_t)n);
			if (addr == 0xF0010u && n >= 1 && tx[4] == 0x00u && s->lttpr_eq_tries[tc] > 0)
				s->lttpr_10_cleared[tc] = 1;
		} else if (addr + (uint32_t)n <= 0x700u) {
			memcpy(&s->dpcd[tc][addr], &tx[4], (size_t)n);
		}
		s->aux_rx[tc][0] = 0x00;
		s->aux_rx_len[tc] = 1;
	} else { /* I2C-over-AUX */
		uint8_t req = tx[0] >> 4;
		uint8_t addr7 = tx[2] & 0x7Fu;
		if (addr7 == 0x37u) {
			if (s->ddc_defer_left > 0) {
				s->ddc_defer_left--;
				s->aux_rx[tc][0] = 0x80; /* I2C_DEFER */
				s->aux_rx_len[tc] = 1;
			} else if ((req & 0x1u) == 0u) {
				int n = (txn >= 5) ? (tx[3] + 1) : 0;
				int k;
				for (k = 0; k < n && s->ddc_tx_len < sizeof(s->ddc_last_tx); k++)
					s->ddc_last_tx[s->ddc_tx_len++] = tx[4 + k];
				if ((req & 0x4u) == 0u && n > 0)
					s->ddc_tx_had_stop = 1;
				s->aux_rx[tc][0] = 0x00;
				s->aux_rx_len[tc] = 1;
			} else {
				int n = (txn >= 4) ? (tx[3] + 1) : 0;
				if (n > 16) n = 16;
				if (s->ddc_reply_pos + (uint32_t)n > sizeof(s->ddc_reply))
					n = (int)(sizeof(s->ddc_reply) - s->ddc_reply_pos);
				s->aux_rx[tc][0] = 0x00;
				if (n > 0) {
					memcpy(&s->aux_rx[tc][1], &s->ddc_reply[s->ddc_reply_pos], (size_t)n);
					s->ddc_reply_pos += (uint32_t)n;
				}
				s->aux_rx_len[tc] = 1 + n;
			}
		} else if (req == 0x4u && txn >= 5) {
			s->i2c_off[tc] = tx[4];
			s->aux_rx[tc][0] = 0x00;
			s->aux_rx_len[tc] = 1;
		} else if (req == 0x5u) {
			int n = tx[3] + 1;
			s->aux_rx[tc][0] = 0x00;
			memcpy(&s->aux_rx[tc][1], &s->edid[tc][s->i2c_off[tc]], (size_t)n);
			s->i2c_off[tc] += (uint32_t)n;
			s->aux_rx_len[tc] = 1 + n;
		} else {
			s->aux_rx[tc][0] = 0x00;
			s->aux_rx_len[tc] = 1;
		}
	}
	for (i = 0; i < s->aux_rx_len[tc]; i += 4) {
		uint32_t v = 0;
		int j;
		for (j = 0; j < 4 && i + j < s->aux_rx_len[tc]; j++)
			v |= (uint32_t)s->aux_rx[tc][i + j] << (24 - 8 * j);
		s->regs[XGD_AUX_DATA(tc, i / 4) / 4] = v;
	}
	s->regs[XGD_AUX_CTL(tc) / 4] = (ctl & ~(XGD_AUX_SEND_BUSY | XGD_AUX_TIMEOUT_ERR | XGD_AUX_RECV_ERR | (0x1Fu << 20))) |
				       XGD_AUX_DONE | ((uint32_t)s->aux_rx_len[tc] << 20);
}

static void sim_handle_msgbus(struct sim *s, int tc, int lane, uint32_t val)
{
	uint32_t cmd = (val >> 27) & 0xFu;
	uint16_t addr = (uint16_t)(val & 0xFFFu);
	uint8_t data = (uint8_t)((val >> 16) & 0xFFu);
	s->msgbus_writes[tc][lane]++;
	if (val & XGD_M2P_RESET) {
		s->regs[XGD_M2P_CTL(tc, lane) / 4] = 0u;
		return;
	}
	if (cmd == 3u) {
		uint8_t r = s->c20_vdr[tc][lane][addr];
		if (addr == XGD_C20_RD_DATA_H) r = (uint8_t)(s->c20_sram[tc][lane][s->c20_rd_addr[tc][lane]] >> 8);
		if (addr == XGD_C20_RD_DATA_L) r = (uint8_t)(s->c20_sram[tc][lane][s->c20_rd_addr[tc][lane]] & 0xFFu);
		s->regs[XGD_P2M_STAT(tc, lane) / 4] = XGD_P2M_READY | (XGD_P2M_RD_ACK << 27) | ((uint32_t)r << 16);
		s->regs[XGD_M2P_CTL(tc, lane) / 4] = 0u;
	} else {
		if (s->lttpr_10_cleared[tc] == 1 && ((addr >= 0xD80u && addr <= 0xD9Fu) || addr == 0xD71u))
			s->dprx_touched_c20_vdr = 1;
		s->c20_vdr[tc][lane][addr] = data;
		if (addr == XGD_C20_WR_ADDR_H) s->c20_wr_hi[tc][lane] = data;
		else if (addr == XGD_C20_WR_ADDR_L) s->c20_wr_addr[tc][lane] = (uint16_t)(((uint16_t)s->c20_wr_hi[tc][lane] << 8) | data);
		else if (addr == XGD_C20_WR_DATA_H) s->c20_wr_data_hi[tc][lane] = data;
		else if (addr == XGD_C20_WR_DATA_L) {
			uint16_t sa = s->c20_wr_addr[tc][lane];
			s->c20_sram[tc][lane][sa] = (uint16_t)(((uint16_t)s->c20_wr_data_hi[tc][lane] << 8) | data);
			s->c20_sram_writes++;
		} else if (addr == XGD_C20_RD_ADDR_H) s->c20_rd_addr[tc][lane] = (uint16_t)(data << 8);
		else if (addr == XGD_C20_RD_ADDR_L) s->c20_rd_addr[tc][lane] |= data;
		s->regs[XGD_M2P_CTL(tc, lane) / 4] = 0u;
		if (cmd == 2u)
			s->regs[XGD_P2M_STAT(tc, lane) / 4] = XGD_P2M_READY | (XGD_P2M_WR_ACK << 27);
	}
}

static void sim_wr(void *ctx, xg_u32 off, xg_u32 val)
{
	struct sim *s = (struct sim *)ctx;
	int tc;
	s->mmio_writes++;
	if (off >= 0x70000u && off < 0x70300u && off != XGD_PIPE_MBUS_DBOX_CTL_A)
		s->pipe_a_writes++;
	if (off == XGD_PLANE_BUF_CFG_1_A && ((val >> 16) & 0xFFFu) < 2048u && !s->mbus_unjoin_seen)
		s->pipe_a_shrink_before_unjoin = 1;
	if (off == XGD_MBUS_CTL && !(val & XGD_MBUS_JOIN))
		s->mbus_unjoin_seen = 1;
	uint32_t prev = s->regs[off / 4];
	s->regs[off / 4] = val;

	if (off == XGD_PWR_WELL_CTL2) {
		uint32_t st = val;
		if (val & XGD_PWB_REQ) { st |= XGD_PWB_ST; s->regs[XGD_FUSE_STATUS / 4] |= XGD_FUSE_PGB; s->pwb_writes++; }
		else { st &= ~XGD_PWB_ST; s->regs[XGD_FUSE_STATUS / 4] &= ~XGD_FUSE_PGB; }
		if (val & XGD_PWC_REQ) { st |= XGD_PWC_ST; s->regs[XGD_FUSE_STATUS / 4] |= XGD_FUSE_PGC; }
		else { st &= ~XGD_PWC_ST; s->regs[XGD_FUSE_STATUS / 4] &= ~XGD_FUSE_PGC; }
		s->regs[off / 4] = st;
		return;
	}
	if (off == XGD_DBUF_CTL_S2 || off == XGD_DBUF_CTL_S3) {
		s->regs[off / 4] = (val & XGD_DBUF_POWER_REQ) ? (val | XGD_DBUF_POWER_STATE) : (val & ~XGD_DBUF_POWER_STATE);
		return;
	}
	if (off == XGD_PMDEMAND_REQ1) {
		s->regs[off / 4] = val & ~XGD_PMDEMAND_REQ_EN;
		return;
	}
	if (off == XGD_DP_TP_CTL_B || off == XGD_DP_TP_CTL_B + 0x1000u) {
		xg_u32 st_off = (off == XGD_DP_TP_CTL_B) ? XGD_DP_TP_STATUS_B : (XGD_DP_TP_STATUS_B + 0x1000u);
		if ((val & XGD_DP_TP_PAT_MASK) == XGD_DP_TP_IDLE)
			s->regs[st_off / 4] |= XGD_DP_TP_IDLE_DONE;
		if ((val & XGD_DP_TP_PAT_MASK) == XGD_DP_TP_NORMAL &&
		    s->tc_active >= 0 && s->tc_active < 4 &&
		    s->dpcd[s->tc_active][0x102] == 0u)
			s->dpcd_102_cleared_before_normal = 1;
		return;
	}
	if ((off == XGD_PLANE_CTL_1_B || off == XGD_PLANE_CTL_1_B + 0x1000u) && (val & XGD_BIT(31))) {
		xg_u32 tc_off = (off == XGD_PLANE_CTL_1_B) ? XGD_TRANS_CONF_B : (XGD_TRANS_CONF_B + 0x1000u);
		if (s->regs[tc_off / 4] & XGD_TRANS_CONF_ENABLE)
			s->transconf_before_plane = 1;
		return;
	}
	if (off == XGD_TRANS_CONF_B || off == XGD_TRANS_CONF_B + 0x1000u) {
		s->regs[off / 4] = (val & XGD_TRANS_CONF_ENABLE) ? (val | XGD_TRANS_CONF_STATE) : (val & ~XGD_TRANS_CONF_STATE);
		return;
	}
	for (tc = 0; tc < 4; tc++) {
		if (off == XGD_PORT_BUF_CTL1(tc)) {
			uint32_t v = val;
			if (!s->fail_tcss_pwr)
				v = (val & XGD_PB1_TCSS_PWR_REQ) ? (v | XGD_PB1_TCSS_PWR_STATE) : (v & ~XGD_PB1_TCSS_PWR_STATE);
			v = (val & XGD_PB1_D2D_ENABLE) ? (v | XGD_PB1_D2D_STATE) : (v & ~XGD_PB1_D2D_STATE);
			s->regs[off / 4] = v;
			return;
		}
		if (off == XGD_PORT_BUF_CTL2(tc)) {
			uint32_t v = val & ~(XGD_PB2_PD_UPDATE(0) | XGD_PB2_PD_UPDATE(1));
			if (val & XGD_PB2_PIPE_RESET(1)) s->lane1_reset_touches++;
			v = (val & XGD_PB2_PIPE_RESET(0)) ? (v | XGD_PB2_PHY_STATUS(0)) : (v & ~XGD_PB2_PHY_STATUS(0));
			v = (val & XGD_PB2_PIPE_RESET(1)) ? (v | XGD_PB2_PHY_STATUS(1)) : (v & ~XGD_PB2_PHY_STATUS(1));
			s->regs[off / 4] = v;
			return;
		}
		if (off == XGD_DDI_BUF_CTL(tc)) {
			s->regs[off / 4] = val;
			if (val & XGD_DDI_BUF_ENABLE) s->regs[XGD_PORT_BUF_CTL1(tc) / 4] &= ~XGD_PB1_PHY_IDLE;
			else s->regs[XGD_PORT_BUF_CTL1(tc) / 4] |= XGD_PB1_PHY_IDLE;
			return;
		}
		if (off == XGD_PORT_CLOCK_CTL(tc)) {
			uint32_t v = val;
			v = (val & XGD_PCLK_REFCLK_REQ(0)) ? (v | XGD_PCLK_REFCLK_ACK(0)) : (v & ~XGD_PCLK_REFCLK_ACK(0));
			v = (val & XGD_PCLK_REFCLK_REQ(1)) ? (v | XGD_PCLK_REFCLK_ACK(1)) : (v & ~XGD_PCLK_REFCLK_ACK(1));
			if (!s->fail_pll_lock) {
				v = (val & XGD_PCLK_PLL_REQ(0)) ? (v | XGD_PCLK_PLL_ACK(0)) : (v & ~XGD_PCLK_PLL_ACK(0));
				v = (val & XGD_PCLK_PLL_REQ(1)) ? (v | XGD_PCLK_PLL_ACK(1)) : (v & ~XGD_PCLK_PLL_ACK(1));
				v = (val & XGD_TBT_CLK_REQ) ? (v | XGD_TBT_CLK_ACK) : (v & ~XGD_TBT_CLK_ACK);
			}
			s->regs[off / 4] = v;
			return;
		}
		if (off == XGD_AUX_CTL(tc)) {
			if (val & XGD_AUX_SEND_BUSY) {
				sim_handle_aux(s, tc, val);
				if (s->regs[off / 4] & XGD_AUX_POWER_REQ)
					s->regs[off / 4] |= XGD_AUX_POWER_ST;
			} else {
				s->regs[off / 4] = (val & XGD_AUX_POWER_REQ) ?
					(val | XGD_AUX_POWER_ST) : (val & ~XGD_AUX_POWER_ST);
			}
			return;
		}
		if (off == XGD_M2P_CTL(tc, 0)) { sim_handle_msgbus(s, tc, 0, val); return; }
		if (off == XGD_M2P_CTL(tc, 1)) { sim_handle_msgbus(s, tc, 1, val); return; }
		if (off == XGD_P2M_STAT(tc, 0) || off == XGD_P2M_STAT(tc, 1)) {
			s->regs[off / 4] = prev & ~(val & (XGD_P2M_READY | XGD_P2M_ERROR));
			return;
		}
	}
}

static int sim_pcode(void *ctx, xg_u32 mbox, xg_u32 *d0, xg_u32 *d1)
{
	struct sim *s = (struct sim *)ctx;
	(void)d1;
	s->pcode_calls++;
	if (mbox == XGD_PCODE_TCCOLD) {
		if (s->fail_tccold && d0 && *d0 == 0u) {
			*d0 = 1u;
			return -1;
		}
		s->tccold_blocked = (d0 && *d0 == 0u) ? 1 : 0;
	}
	return 0;
}

static void sim_noop_u32(void *ctx, xg_u32 x) { (void)ctx; (void)x; }
static void sim_log(void *ctx, const char *m) { (void)ctx; (void)m; }

static const struct xg_extdp_ops g_ops = {
	&g_sim, sim_rd, sim_wr, sim_pcode, sim_noop_u32, sim_noop_u32, sim_log
};

static int test_probe_zero_write(void)
{
	uint8_t vbt[512];
	uint32_t vlen = 0;
	struct xg_extdp_probe_report rep;
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 1, 3071);
	g_sim.regs[XGD_SDEISR / 4] = XGD_BIT(24) | XGD_BIT(25);
	make_vbt(vbt, &vlen);
	xgd_probe_ro(&g_ops, vbt, vlen, &rep);
	CHECK(g_sim.mmio_writes == 0, "probe must perform 0 MMIO writes");
	CHECK(g_sim.pcode_calls == 0, "probe must perform 0 PCODE calls");
	CHECK(rep.cdclk_khz == 652800u, "cdclk decode mismatch");
	CHECK(rep.mbus_joined == 1u, "mbus_joined mismatch");
	CHECK(rep.tc[0].mode == XGD_MODE_NONE, "non-legacy SDEISR bit 24 must not report legacy");
	CHECK(rep.tc[1].mode == XGD_MODE_DP_ALT, "TC2 DP-Alt not detected");
	CHECK(rep.tc[1].max_lanes == 4u, "Pin C must report 4 lanes");
	CHECK(rep.vbt_ok == 1u && rep.vbt_dev_count == 1u && rep.vbt_devs[0].is_type_c == 1u &&
	      rep.vbt_devs[0].dvo_port == 15u && rep.vbt_devs[0].dp_support == 1u &&
	      rep.vbt_devs[0].aux_channel == 0x50u, "VBT parse mismatch");
	printf("PASS: test_probe_zero_write\n");
	return 0;
}

static int test_dpalt_4lane(void)
{
	struct xg_extdp_ctx c;
	memset(&c, 0, sizeof(c));
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	int rc = xgd_enable(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1);
	if (rc != XGD_OK) fprintf(stderr, "  4L rc=%d\n", rc);
	CHECK(rc == XGD_OK, "4-lane DP-Alt enable failed");
	CHECK(c.tc == 1 && c.owned_lane_mask == 3u && c.lanes == 4u, "TC2 4L state mismatch");
	CHECK(c.link_rate_khz == 540000u || c.link_rate_khz == 810000u, "unexpected link rate");
	CHECK(g_sim.c20_sram_writes >= 18u, "C20 SRAM idle context not programmed");
	CHECK((g_sim.c20_vdr[1][0][XGD_C20_SERDES_RATE] & 1u) == 1u, "C20 context did not toggle A->B");
	CHECK(g_sim.regs[XGD_TRANS_CLK_SEL_B / 4] == ((6u + 1u) << 28), "TRANS_CLK_SEL_B must use PHY index (6+tc)<<28");
	CHECK(((g_sim.regs[XGD_TRANS_DDI_FUNC_CTL_B / 4] >> 27) & 0xFu) == (4u + 1u), "FUNC_CTL_B must use port index (4+tc)<<27");
	CHECK(c.frm_after > c.frm_start, "Pipe B FRMCOUNT did not advance");
	CHECK(g_sim.regs[XGD_TRANS_SET_CONTEXT_LATENCY_B / 4] == 0u, "TRANS_SET_CONTEXT_LATENCY_B must be 0");
	CHECK((g_sim.regs[XGD_VBLANK_B / 4] & 0xFFFFu) == 0u, "VBLANK_START must be 0 on Display 14");
	CHECK((g_sim.regs[XGD_PIPE_MISC_B / 4] & XGD_PIPE_MISC_ROUND_TRUNC) != 0u, "PIPE_MISC_ROUND_TRUNC missing");
	CHECK((g_sim.regs[XGD_PIPE_CHICKEN_B / 4] & XGD_PIPE_CHICKEN_MTL) == XGD_PIPE_CHICKEN_MTL, "PIPE_CHICKEN_MTL missing");
	CHECK((g_sim.regs[XGD_MTL_CHICKEN_TRANS_B / 4] & XGD_BIT(15)) != 0u, "DP_FEC_BS_JITTER_WA missing");
	CHECK(((g_sim.regs[XGD_PMDEMAND_REQ1 / 4] >> 8) & 0x7FFu) >= 540u, "PMDEMAND DDICLK not bumped");
	CHECK(g_sim.dpcd_102_cleared_before_normal == 1, "DPCD 0x102 must be cleared before DP_TP_CTL NORMAL");
	CHECK(g_sim.transconf_before_plane == 1, "TRANS_CONF_B must be enabled before Plane 1B");
	CHECK(c.post_diag.dpcd_ok == 1u && c.post_diag.dpcd_200[2] == 0x77u, "post_diag DPCD 0x200..0x205 mismatch");
	CHECK(g_sim.pipe_a_writes == 0u, "Pipe A must be untouched when MBUS unjoined");
	xgd_teardown(&g_ops, &c);
	CHECK(c.done == 0u && !g_sim.tccold_blocked, "teardown left resources held");
	CHECK(!(g_sim.regs[XGD_PWR_WELL_CTL2 / 4] & XGD_PWB_ST), "PW_B not disabled");
	printf("PASS: test_dpalt_4lane (rate=%u lanes=%u)\n", c.link_rate_khz, c.lanes);
	return 0;
}

static int test_dpalt_2lane_isolation(void)
{
	struct xg_extdp_ctx c;
	memset(&c, 0, sizeof(c));
	sim_init(0, XGD_PIN_ASSIGN_D, 0, 0, 2047);
	make_edid(g_sim.edid[0], 241500u, 2560u, 160u, 48u, 32u, 1440u, 41u, 3u, 5u, "SIM-QHD60");
	int rc = xgd_enable(&g_ops, &c, -1, 0x22000000u, 36u * 1024u * 1024u, -1);
	if (rc != XGD_OK) fprintf(stderr, "  2L rc=%d\n", rc);
	CHECK(rc == XGD_OK, "2-lane Pin D enable failed");
	CHECK(c.owned_lane_mask == 1u && c.lanes == 2u, "Pin D must own only lane 0");
	CHECK(g_sim.msgbus_writes[0][1] == 0u, "USB-owned lane 1 MsgBus was touched!");
	CHECK(g_sim.lane1_reset_touches == 0u, "USB-owned lane 1 reset was touched!");
	xgd_teardown(&g_ops, &c);
	CHECK(g_sim.lane1_reset_touches == 0u && g_sim.msgbus_writes[0][1] == 0u, "teardown touched lane 1!");
	printf("PASS: test_dpalt_2lane_isolation\n");
	return 0;
}

static int test_tbt_alt(void)
{
	struct xg_extdp_ctx c;
	memset(&c, 0, sizeof(c));
	sim_init(2, XGD_PIN_ASSIGN_C, 1, 0, 2047);
	int rc = xgd_enable(&g_ops, &c, -1, 0x24000000u, 36u * 1024u * 1024u, -1);
	if (rc != XGD_OK) fprintf(stderr, "  TBT rc=%d\n", rc);
	CHECK(rc == XGD_OK, "TBT-Alt enable failed");
	CHECK(c.tc_mode == XGD_MODE_TBT_ALT, "expected TBT-Alt");
	CHECK(g_sim.regs[XGD_PORT_BUF_CTL1(2) / 4] & XGD_PB1_IO_SELECT_TBT, "IO_SELECT_TBT not set");
	CHECK(g_sim.regs[XGD_PORT_CLOCK_CTL(2) / 4] & XGD_TBT_CLK_ACK, "TBT clock not acked");
	CHECK(g_sim.c20_sram_writes == 0u, "TBT-Alt must not write C20 SRAM");
	xgd_teardown(&g_ops, &c);
	CHECK(!(g_sim.regs[XGD_PORT_BUF_CTL1(2) / 4] & XGD_PB1_IO_SELECT_TBT), "IO_SELECT_TBT not cleared");
	printf("PASS: test_tbt_alt\n");
	return 0;
}

static int test_fault_rollbacks(void)
{
	static const char *names[] = { "tccold", "tcss_pwr", "aux", "pll_lock", "cr", "eq", "frmcount", "unplug_cr", "unplug_eq" };
	int f;
	for (f = 0; f < 9; f++) {
		struct xg_extdp_ctx c;
		memset(&c, 0, sizeof(c));
		sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
		if (f == 0) { g_sim.fail_tccold = 1; g_sim.regs[XGD_TCSS_DDI_STATUS(1) / 4] = 0xFFFFFFFFu; }
		if (f == 1) g_sim.fail_tcss_pwr = 1;
		if (f == 2) g_sim.fail_aux = 1;
		if (f == 3) g_sim.fail_pll_lock = 1;
		if (f == 4) g_sim.fail_cr = 1;
		if (f == 5) g_sim.fail_eq = 1;
		if (f == 6) g_sim.fail_frmcount = 1;
		if (f == 7) g_sim.unplug_at_cr = 1;
		if (f == 8) g_sim.unplug_at_eq = 1;
		int rc = xgd_enable(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1);
		CHECK(rc < 0, names[f]);
		CHECK(c.done == 0u, "rollback left done bits");
		CHECK(!g_sim.tccold_blocked, "rollback left TC-cold blocked");
		CHECK(!(g_sim.regs[XGD_PORT_BUF_CTL1(1) / 4] & XGD_PB1_TC_PHY_OWNERSHIP), "rollback left PHY ownership");
		CHECK(!(g_sim.regs[XGD_PWR_WELL_CTL2 / 4] & XGD_PWB_ST), "rollback left PW_B enabled");
		CHECK(g_sim.pipe_a_writes == 0u, "rollback modified Pipe A");
	}
	printf("PASS: test_fault_rollbacks (9/9 fault scenarios)\n");
	return 0;
}

static int test_mbus_unjoin_and_hotplug(void)
{
	struct xg_extdp_ctx c;
	memset(&c, 0, sizeof(c));
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 1, 3071);
	int rc = xgd_enable(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1);
	if (rc != XGD_OK) fprintf(stderr, "  MBUS rc=%d\n", rc);
	CHECK(rc == XGD_OK, "MBUS_JOIN unjoin enable failed");
	CHECK(g_sim.pipe_a_shrink_before_unjoin == 1, "Pipe A must shrink into [0,2047] BEFORE clearing MBUS_JOIN");
	CHECK(!(g_sim.regs[XGD_MBUS_CTL / 4] & XGD_MBUS_JOIN), "MBUS_JOIN not cleared");
	CHECK(((g_sim.regs[XGD_PLANE_BUF_CFG_1_A / 4] >> 16) & 0xFFFu) == 2047u, "Pipe A end != 2047");
	CHECK((g_sim.regs[XGD_PLANE_BUF_CFG_1_B / 4] & 0xFFFu) == 2048u, "Pipe B start != 2048");
	xgd_teardown(&g_ops, &c);
	/* Hotplug re-enable with a different monitor EDID */
	make_edid(g_sim.edid[1], 148500u, 1920u, 280u, 88u, 44u, 1080u, 45u, 4u, 5u, "SECOND-FHD");
	g_sim.cr_tries = g_sim.eq_tries = 0;
	rc = xgd_enable(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1);
	CHECK(rc == XGD_OK && c.active_mode.hactive == 1920u && c.active_mode.vactive == 1080u, "hotplug re-enable failed");
	xgd_teardown(&g_ops, &c);
	printf("PASS: test_mbus_unjoin_and_hotplug\n");
	return 0;
}

static int test_dual_xeflip_place_avoid(void)
{
	/* Fake BAR0 with 16 MiB (MMIO + 8 MiB GGTT covering 1M entries) */
	size_t bar_sz = 0x1000000u;
	uint8_t *bar = (uint8_t *)calloc(1, bar_sz);
	struct xf a, b;
	static xf_u64 pteA[XF_SLOTS][XF_SLOT_PAGES], pteB[XF_SLOTS][XF_SLOT_PAGES];
	char map[XF_MAP_CHUNKS + 1];
	int i, j;
	CHECK(bar != NULL, "alloc fake BAR0");
	/* Enable Pipe A and Pipe B */
	xf_wr(bar, XF_TRANSCONF(0), 0x80000000u);
	xf_wr(bar, XF_PLANE_CTL(0), 0x80000000u | (8u << 23));
	xf_wr(bar, XF_PIPE_SRCSZ(0), (2559u << 16) | 1599u);
	xf_wr(bar, XF_PLANE_STRIDE(0), (2560u * 4u) / 64u);
	xf_wr(bar, XF_TRANSCONF(1), 0x80000000u);
	xf_wr(bar, XF_PLANE_CTL(1), 0x80000000u | (8u << 23));
	xf_wr(bar, XF_PIPE_SRCSZ(1), (1919u << 16) | 1079u);
	xf_wr(bar, XF_PLANE_STRIDE(1), (1920u * 4u) / 64u);
	xf_wr(bar, XF_PLANE_SURF(1), 0x20000000u);
	xf_wr(bar, XF_PLANE_SURFLIVE(1), 0x20000000u);

	CHECK(xf_pipe_for(bar, 1, NULL, NULL, NULL) == 1, "xf_pipe_for(1) failed");
	memset(&a, 0, sizeof(a)); a.bar = bar; a.pte = pteA; a.pipe = 0;
	memset(&b, 0, sizeof(b)); b.bar = bar; b.pte = pteB; b.pipe = 1;
	int na = xf_place(&a, map, NULL, NULL);
	int nb = xf_place_avoid(&b, a.base, XF_SLOTS, map, NULL, NULL);
	CHECK(na == XF_SLOTS && nb == XF_SLOTS, "expected 4 slots for each pipe");
	for (i = 0; i < XF_SLOTS; i++)
		for (j = 0; j < XF_SLOTS; j++)
			CHECK(a.base[i] != b.base[j], "Pipe A and Pipe B GGTT slots overlapped!");
	/* Flip Pipe B surface and verify Pipe A SURF untouched */
	CHECK(xf_flip_async(&b, 0) == XF_OK, "Pipe B flip failed");
	CHECK(xf_rd(bar, XF_PLANE_SURF(1)) == b.base[0], "Pipe B SURF mismatch");
	CHECK(xf_rd(bar, XF_PLANE_SURF(0)) == 0u, "Pipe A SURF mutated by Pipe B flip!");
	free(bar);
	printf("PASS: test_dual_xeflip_place_avoid\n");
	return 0;
}

static int test_vbt_rev_lttpr_tps4(void)
{
	uint8_t vbt[512];
	uint32_t vlen = 0;
	struct xg_extdp_probe_report rep;
	struct xg_extdp_ctx c;

	struct xg_extdp_opts opts;

	make_vbt(vbt, &vlen);
	/* Patch BDB block 2 child_device_config[0]: c[10]=0x10 (lttpr_nt), c[23]=0x02 (lane_reversal) */
	vbt[48 + 22 + 3 + 5 + 10] = 0x10u;
	vbt[48 + 22 + 3 + 5 + 23] = 0x02u;
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	xgd_probe_ro(&g_ops, vbt, vlen, &rep);
	CHECK(rep.vbt_dev_count == 1u && rep.vbt_devs[0].lane_reversal == 1u &&
	      rep.vbt_devs[0].lttpr_non_transparent == 1u && rep.vbt_devs[0].flags_c23 == 0x02u,
	      "VBT lane_reversal / lttpr_non_transparent parse mismatch");

	/* Subtest 1: DP 1.2 (rev=0x12, dpcd[3]=0x81, no ext caps) must pick TPS3, NOT TPS4 */
	memset(&c, 0, sizeof(c));
	g_sim.dpcd[1][0] = 0x12u;
	g_sim.dpcd[1][1] = 0x14u;
	g_sim.dpcd[1][2] = 0xC4u;
	g_sim.dpcd[1][3] = 0x81u;
	g_sim.dpcd[1][14] = 0x00u;
	opts = (struct xg_extdp_opts){ 0u, 0, 0, -1, 0, 0, 0, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	int rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "DP 1.2 TPS3 enable failed");
	CHECK(c.eq_pat_used == 3u, "DP 1.2 with dpcd[3]=0x81 must pick TPS3, not TPS4");
	CHECK(c.dpcd_ext_present == 0u, "dpcd_ext_present must be 0 when bit7 of 0x0E is clear");
	CHECK(g_sim.dpcd[1][0x300] == 0x00u && g_sim.dpcd[1][0x301] == 0xAAu && g_sim.dpcd[1][0x302] == 0x01u,
	      "Intel Source OUI not written to 0x300");
	xgd_teardown(&g_ops, &c);

	/* Subtest 2: Extended DPCD (0x2200) + LTTPR NT + reversal + DSS/AUD2 clear */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	memset(&c, 0, sizeof(c));
	g_sim.regs[XGD_DC_STATE_EN / 4] = XGD_HOLD_PHY_PG1_LATCH | XGD_HOLD_PHY_CLKREQ_PG1_LATCH | 0x3u;
	g_sim.regs[XGD_VIDEO_DIP_CTL_B / 4] = 0x12340000u;
	g_sim.regs[XGD_DSS_CTL1_B / 4] = 0x80000000u;
	g_sim.regs[XGD_DSS_CTL2_B / 4] = 0x80000000u;
	g_sim.regs[XGD_AUD_DP2_CTRL_B / 4] = XGD_AUD_SDP_SPLIT_EN | 0x12u;
	g_sim.dpcd[1][0] = 0x12u;
	g_sim.dpcd[1][14] = 0x80u; /* extended caps present */
	g_sim.dpcd_ext[1][0] = 0x14u;
	g_sim.dpcd_ext[1][1] = 0x1Eu;
	g_sim.dpcd_ext[1][2] = 0xC4u;
	g_sim.dpcd_ext[1][3] = 0x81u; /* TPS4 supported in DP 1.4 ext caps */
	g_sim.lttpr[1][0] = 0x14u;
	g_sim.lttpr[1][1] = 0x1Eu;
	g_sim.lttpr[1][2] = 0x80u; /* 1 repeater */
	g_sim.lttpr[1][4] = 0x04u; /* 4 lanes */

	opts = (struct xg_extdp_opts){ (xg_u8)(1u << 1), -1, -1, -1, 0, 0, 0, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	if (rc != XGD_OK) fprintf(stderr, "  rev+lttpr rc=%d\n", rc);
	CHECK(rc == XGD_OK, "rev+LTTPR+TPS4 enable failed");
	CHECK(c.dpcd_ext_present == 1u && c.dpcd[0] == 0x14u, "extended DPCD 0x2200 not adopted");
	CHECK(c.lane_reversal == 1u, "lane_reversal must be enabled from vbt_rev_mask");
	CHECK((g_sim.regs[XGD_PORT_BUF_CTL1(1) / 4] & XGD_PB1_PORT_REVERSAL) != 0u, "PORT_BUF_CTL1 reversal bit missing");
	CHECK((g_sim.regs[XGD_DDI_BUF_CTL(1) / 4] & XGD_DDI_BUF_PORT_REVERSAL) != 0u, "DDI_BUF_CTL reversal bit missing");
	CHECK((g_sim.regs[XGD_PORT_CLOCK_CTL(1) / 4] & XGD_LANE1_PHY_CLK_SEL) != 0u, "LANE1_PHY_CLK_SEL missing");
	CHECK((g_sim.regs[XGD_PORT_CLOCK_CTL(1) / 4] & XGD_PCLK_PLL_ACK(1)) != 0u, "LANE1 PLL ACK missing");
	CHECK((g_sim.regs[XGD_PORT_CLOCK_CTL(1) / 4] & XGD_PCLK_REFCLK_ACK(1)) != 0u, "LANE1 REFCLK ACK missing");
	CHECK((g_sim.regs[XGD_DC_STATE_EN / 4] & (XGD_HOLD_PHY_PG1_LATCH | XGD_HOLD_PHY_CLKREQ_PG1_LATCH | 0x3u)) == 0u,
	      "DC_STATE_EN latches/states not cleared");
	CHECK(g_sim.regs[XGD_VIDEO_DIP_CTL_B / 4] == 0u, "VIDEO_DIP_CTL_B not cleared");
	CHECK(g_sim.regs[XGD_DSS_CTL1_B / 4] == 0u && g_sim.regs[XGD_DSS_CTL2_B / 4] == 0u, "DSS_CTL1/2_B not cleared");
	CHECK((g_sim.regs[XGD_AUD_DP2_CTRL_B / 4] & XGD_AUD_SDP_SPLIT_EN) == 0u, "AUD_DP2_CTRL_B SDP split not cleared");
	CHECK((g_sim.regs[XGD_PLANE_CHICKEN_1_B / 4] & XGD_PLANE_CHICKEN_DISABLE_DPT) != 0u, "PLANE_CHICKEN_DISABLE_DPT missing");
	CHECK(c.lttpr_count == 1u && c.lttpr_nt == 1u, "LTTPR non-transparent mode not enabled");
	CHECK(c.eq_pat_used == 4u, "expected TPS4 EQ pattern from ext DPCD");
	CHECK(g_sim.lttpr_10_cleared[1] == 1, "LTTPR 0xF0010 not cleared after training");
	CHECK(g_sim.dprx_touched_c20_vdr == 0, "DPRX training must not touch GPU C20 VDR under LTTPR NT");
	CHECK(g_sim.dpcd_102_cleared_before_normal == 1, "DPCD 0x102 not cleared before NORMAL");
	CHECK(c.post_diag.dpcd_ext_ok == 1u, "post_diag extended DPCD read failed");
	CHECK(c.post_diag.lttpr_st_ok == 1u, "post_diag LTTPR status read failed");
	CHECK(c.post_diag.dpcd_100[8] == 0x01u, "DPCD 0x108 ANSI 8B/10B coding bit missing");
	CHECK(g_sim.dpcd[1][0x300] == 0x00u && g_sim.dpcd[1][0x301] == 0xAAu && g_sim.dpcd[1][0x302] == 0x01u,
	      "Intel Source OUI missing in LTTPR subtest");
	xgd_teardown(&g_ops, &c);

	/* Subtest 3: Transparent override + SSC enable (PORT_CLOCK_CTL bit 0 & DPCD 0x107=0x10) */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.dpcd[1][0] = 0x14u;
	g_sim.dpcd[1][3] = 0x80u;
	g_sim.lttpr[1][0] = 0x14u;
	g_sim.lttpr[1][1] = 0x1Eu;
	g_sim.lttpr[1][2] = 0x80u;
	g_sim.lttpr[1][4] = 0x04u;
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, -1, 1, 0, 0, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "transparent LTTPR + SSC enable failed");
	CHECK(c.lttpr_nt == 0u && c.lttpr_count == 0u, "transparent override must keep lttpr_nt=0,count=0");
	CHECK(g_sim.lttpr[1][3] == 0x55u, "transparent override must leave 0xF0003=0x55");
	CHECK((g_sim.regs[XGD_PORT_CLOCK_CTL(1) / 4] & XGD_SSC_EN_PLLB) != 0u, "PORT_CLOCK_CTL SSC bit missing");
	CHECK(g_sim.dpcd[1][0x107] == 0x10u, "DPCD 0x107 must be 0x10 when ssc_enable=1");
	CHECK(c.post_diag.dpcd_100[8] == 0x01u, "DPCD 0x108 missing in transparent mode");
	xgd_teardown(&g_ops, &c);
	printf("PASS: test_vbt_rev_lttpr_tps4\n");
	return 0;
}

static int test_round4_features(void)
{
	struct xg_extdp_ctx c;
	struct xg_extdp_opts opts;
	xg_u16 rgb[3] = { 0, 0, 0 };
	xg_u8 misc = 0;
	int rc;

	/* 1. 0xF0000 probe ordering, 0x107..0x108 burst, 0x108 recheck, OUI, C20 readback, Sink CRC */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.dpcd[1][0] = 0x14u;
	g_sim.dpcd[1][1] = 0x1Eu;
	g_sim.dpcd[1][2] = 0xC4u;
	g_sim.dpcd[1][3] = 0x80u;
	g_sim.lttpr[1][0] = 0x14u;
	g_sim.lttpr[1][1] = 0x1Eu;
	g_sim.lttpr[1][2] = 0x80u;
	g_sim.lttpr[1][4] = 0x04u;
	g_sim.dpcd[1][0x240] = 0x34u; g_sim.dpcd[1][0x241] = 0x12u;
	g_sim.dpcd[1][0x242] = 0x78u; g_sim.dpcd[1][0x243] = 0x56u;
	g_sim.dpcd[1][0x244] = 0xBCu; g_sim.dpcd[1][0x245] = 0x9Au;
	g_sim.dpcd[1][0x246] = 0x23u;
	g_sim.dpcd[1][0x400] = 0x00u; g_sim.dpcd[1][0x401] = 0x1Cu; g_sim.dpcd[1][0x402] = 0xE7u;
	g_sim.dpcd[1][0x500] = 0x00u; g_sim.dpcd[1][0x501] = 0xAAu; g_sim.dpcd[1][0x502] = 0x55u;
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 1, 3, 0, 0, 0, 1, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "round4 LTTPR NT enable failed");
	CHECK(g_sim.first_dpcd_addr == 0xF0000u, "must probe 0xF0000 before DPRX caps");
	CHECK(g_sim.burst_107_108 == 1, "must write 0x107..0x108 as 2-byte burst");
	CHECK(g_sim.dpcd_108_rechecked >= 1, "must recheck 0x108 after LTTPR PHY training");
	CHECK(c.post_diag.c20_ok == 1u && c.post_diag.c20_mpllb0 != 0u, "C20 SRAM readback failed");
	CHECK((c.post_diag.oui_ok & 7u) == 7u &&
	      c.post_diag.sink_oui[1] == 0x1Cu && c.post_diag.branch_oui[2] == 0x55u, "OUI readback failed");
	CHECK(c.post_diag.sink_crc_ok == 1u && c.post_diag.sink_crc[0] == 0x1234u &&
	      c.post_diag.sink_crc[1] == 0x5678u && c.post_diag.sink_crc[2] == 0x9ABCu &&
	      c.post_diag.sink_crc_misc == 0x23u, "sink CRC readback failed");
	CHECK(xgd_sink_crc_ctrl(&g_ops, 1u, 0, 1) == 0 && (g_sim.dpcd[1][0x270] & 1u) == 1u, "CRC start failed");
	CHECK(xgd_sink_crc_read(&g_ops, 1u, 0, rgb, &misc) == 0 && rgb[2] == 0x9ABCu, "CRC helper read failed");
	CHECK(xgd_sink_crc_ctrl(&g_ops, 1u, 0, 0) == 0 && (g_sim.dpcd[1][0x270] & 1u) == 0u, "CRC stop failed");
	xgd_teardown(&g_ops, &c);

	/* 2. pa=1 matches Pipe A registers + bpc=10 + mode=16 (1080p60) + rate=540000 */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 0, 10, 540000, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, XGD_MODE_FB_1080P, &opts);
	CHECK(rc == XGD_OK, "round4 pa=1/bpc=10/1080p60/rate=540 enable failed");
	CHECK(c.active_mode.hactive == 1920u && c.active_mode.vactive == 1080u &&
	      c.active_mode.clock_khz == 148500u && c.mode_idx == XGD_MODE_FB_1080P, "mode=16 did not pick 1080p60");
	CHECK(c.link_rate_khz == 540000u, "force_rate 540000 not honored");
	CHECK(g_sim.regs[XGD_PIPE_MISC_B / 4] == (0x01000000u | (1u << 5)), "pa=1 bpc=10 PIPE_MISC_B mismatch");
	CHECK(g_sim.regs[XGD_PIPE_MISC2_B / 4] == 0x00008000u, "pa=1 PIPE_MISC2_B mismatch");
	CHECK(g_sim.regs[XGD_PIPE_CHICKEN_B / 4] == 0x40000000u, "pa=1 PIPE_CHICKEN_B mismatch");
	CHECK(g_sim.regs[XGD_TRANS_SET_CONTEXT_LATENCY_B / 4] == 1u, "pa=1 ctx_lat mismatch");
	CHECK((g_sim.regs[XGD_VBLANK_B / 4] & 0xFFFFu) == 1079u, "pa=1 VBLANK_START mismatch");
	CHECK((g_sim.regs[XGD_TRANS_DDI_FUNC_CTL_B / 4] & (7u << 20)) == (1u << 20), "bpc=10 DDI_FUNC_CTL mismatch");
	CHECK(g_sim.regs[XGD_TRANS_MSA_MISC_B / 4] == 0x40u, "bpc=10 sync=0 MSA_MISC mismatch");
	{
		xg_u32 exp_dm, exp_dn;
		xgd_reduce_mn(&exp_dm, &exp_dn, xgd_required_kbps(148500u, 30u),
			      c.link_rate_khz * c.lanes, 0x8000000u);
		CHECK((g_sim.regs[XGD_DATA_M1_B / 4] & 0xFFFFFFu) == exp_dm, "bpc=10 DATA_M1 mismatch");
	}
	xgd_teardown(&g_ops, &c);
	printf("PASS: test_round4_features\n");
	return 0;
}

static int test_round5_features(void)
{
	struct xg_extdp_ctx c;
	struct xg_extdp_opts opts;
	struct xg_extdp_td_trace tr;
	xg_u32 crc = 0u;
	int rc, tpo;

	/* 1. DSC/FEC/MSTM pre-clear, VRR clear, Pipe B CRC, traced teardown w/ nod3 */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.dpcd[1][0x060] = 0x01u;
	g_sim.dpcd[1][0x160] = 0x01u;
	g_sim.dpcd[1][0x090] = 0x01u;
	g_sim.dpcd[1][0x120] = 0x01u;
	g_sim.dpcd[1][0x021] = 0x01u;
	g_sim.dpcd[1][0x111] = 0x01u;
	g_sim.dpcd[1][0x270] = 0x01u;
	g_sim.regs[XGD_TRANS_VRR_VMAX_B / 4] = 0x555u;
	g_sim.regs[XGD_TRANS_VRR_VMIN_B / 4] = 0x444u;
	g_sim.regs[XGD_TRANS_VRR_FLIPLINE_B / 4] = 0x333u;
	g_sim.regs[XGD_TRANS_PUSH_B / 4] = 0x80000000u;
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 1, 0, 6, 1, 1, 32, 1, 0, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, XGD_MODE_FB_720P, &opts);
	CHECK(rc == XGD_OK, "round5 enable failed");
	CHECK(c.active_mode.hactive == 1280u && c.active_mode.vactive == 720u &&
	      c.mode_idx == XGD_MODE_FB_720P, "mode=17 did not pick 720p60");
	CHECK(g_sim.dpcd[1][0x160] == 0x00u && g_sim.dpcd[1][0x120] == 0x00u &&
	      g_sim.dpcd[1][0x111] == 0x00u, "DSC/FEC/MSTM not pre-cleared");
	CHECK(c.pre_vrr_vmax == 0x555u && c.pre_vrr_vmin == 0x444u &&
	      c.pre_vrr_flip == 0x333u && c.pre_trans_push == 0x80000000u, "pre VRR not recorded");
	CHECK(g_sim.regs[XGD_TRANS_VRR_VMAX_B / 4] == 0u &&
	      g_sim.regs[XGD_TRANS_VRR_VMIN_B / 4] == 0u &&
	      g_sim.regs[XGD_TRANS_VRR_FLIPLINE_B / 4] == 0u &&
	      g_sim.regs[XGD_TRANS_PUSH_B / 4] == 0u, "VRR regs not cleared");
	CHECK(c.port_sel_used == 6u && ((g_sim.regs[XGD_TRANS_DDI_FUNC_CTL_B / 4] >> 27) & 0xFu) == 6u,
	      "psel=6 not applied");
	CHECK(c.no_enh_used == 1u && !(g_sim.regs[XGD_DP_TP_CTL_B / 4] & XGD_DP_TP_ENHANCED) &&
	      !(g_sim.dpcd[1][0x101] & 0x80u), "noenh=1 not applied");
	CHECK(c.ign_msa_used == 1u && (g_sim.dpcd[1][0x107] & 0x80u), "ignmsa=1 not applied");
	CHECK(c.tu_used == 32u && (((g_sim.regs[XGD_DATA_M1_B / 4] >> 25) & 0x3Fu) + 1u) == 32u,
	      "tu=32 not applied");
	CHECK(c.idle_done_ok == 1u, "idle_done_ok expected 1 for tpo=0");
	CHECK(c.post_diag.dpcd_270 == 0x01u && (c.post_diag.dpcd_r5_ok & 0x1Fu) == 0x1Fu,
	      "round5 DPCD diag readback failed");
	CHECK(xgd_read_pipe_crc_b(&g_ops, &crc) == 0 && crc == 0xCAFEBABEu, "Pipe B CRC read failed");
	CHECK(g_sim.regs[XGD_PIPE_CRC_CTL_B / 4] == 0u, "Pipe B CRC ctl not disabled after read");
	xgd_teardown_traced(&g_ops, &c, &tr);
	CHECK(tr.valid == 1u && tr.tc == 1u && tr.tcss[0] != 0u && tr.tcss[12] != 0u,
	      "traced teardown invalid");
	CHECK(g_sim.dpcd[1][0x600] == 0x01u, "nod3=1 must skip writing DPCD 0x600=2");

	/* 2. tpo=1, 2, 3 */
	for (tpo = 1; tpo <= 3; tpo++) {
		sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
		memset(&c, 0, sizeof(c));
		opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 0, tpo, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
		rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
		CHECK(rc == XGD_OK, "tpo enable failed");
		CHECK(c.tp_order_used == (xg_u8)tpo, "tp_order_used mismatch");
		CHECK(c.idle_done_ok == ((tpo == 2) ? 1u : 2u), "idle_done_ok mismatch for tpo");
		CHECK((g_sim.regs[XGD_DP_TP_CTL_B / 4] & XGD_DP_TP_PAT_MASK) == XGD_DP_TP_NORMAL,
		      "DP_TP_CTL_B not left in NORMAL");
		xgd_teardown(&g_ops, &c);
	}
	printf("PASS: test_round5_features\n");
	return 0;
}

static int test_round6_features(void)
{
	struct xg_extdp_ctx c;
	struct xg_extdp_opts opts;
	xg_u32 crc = 0u, ctl_rb = 0u;
	int rc;

	/* 1. noplane=1: Plane 1B stays disabled, solid red bottom color */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.regs[XGD_PIPE_MBUS_DBOX_CTL_A / 4] = 0xA9030A48u;
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "noplane enable failed");
	CHECK(c.no_plane_used == 1u && c.pipe_idx == 1u, "noplane ctx flags mismatch");
	CHECK(g_sim.regs[XGD_PLANE_CTL_1_B / 4] == 0u && g_sim.regs[XGD_PLANE_SURF_1_B / 4] == 0u,
	      "noplane must leave PLANE_1_B disabled");
	CHECK(g_sim.regs[XGD_SKL_BOTTOM_COLOR_B / 4] == XGD_SKL_BOTTOM_RED,
	      "noplane must set red bottom color");
	CHECK(g_sim.regs[XGD_PLANE_BUF_CFG_1_B / 4] == 0u, "noplane must zero PLANE_BUF_CFG_1_B");
	xgd_teardown(&g_ops, &c);

	/* 2. dboxpa=1 + wm0=1 + planepa=1 */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.regs[XGD_PIPE_MBUS_DBOX_CTL_A / 4] = 0xA9030A48u;
	g_sim.regs[XGD_PLANE_CHICKEN_1_B / 4] = XGD_PLANE_CHICKEN_DISABLE_DPT;
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "dboxpa/wm0/planepa enable failed");
	CHECK(g_sim.regs[XGD_PIPE_MBUS_DBOX_CTL_B / 4] == 0xA9030A48u, "dboxpa did not copy Pipe A dbox");
	CHECK((g_sim.regs[XGD_PLANE_WM0_1_B / 4] & XGD_BIT(31)) &&
	      g_sim.regs[(XGD_PLANE_WM0_1_B + 4u) / 4] == 0u &&
	      g_sim.regs[XGD_PLANE_WM_SAGV_1_B / 4] == 0u, "wm0=1 did not zero WM1..5/SAGV");
	CHECK(g_sim.regs[XGD_PLANE_CTL_1_B / 4] == 0x84000008u, "planepa PLANE_CTL mismatch");
	CHECK(!(g_sim.regs[XGD_PLANE_CHICKEN_1_B / 4] & XGD_PLANE_CHICKEN_DISABLE_DPT),
	      "planepa did not clear DISABLE_DPT");
	CHECK(g_sim.regs[XGD_GAMMA_MODE_B / 4] == 0x20000000u &&
	      g_sim.regs[XGD_PIPE_CSC_MODE_B / 4] == 0x20000000u, "planepa gamma/csc mismatch");
	xgd_teardown(&g_ops, &c);

	/* 3. pipec=1: uses Pipe C (0x62xxx / 0x72xxx / 0x46148), leaves Pipe B untouched */
	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	g_sim.regs[XGD_DE_PIPE_ISR_A / 4] = XGD_BIT(31);
	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "pipec enable failed");
	CHECK(c.pipe_idx == 2u, "pipec pipe_idx mismatch");
	CHECK(g_sim.regs[XGD_TRANS_CONF_B / 4] == 0u &&
	      (g_sim.regs[(XGD_TRANS_CONF_B + 0x1000u) / 4] & XGD_TRANS_CONF_STATE),
	      "pipec must enable Pipe C and leave Pipe B off");
	CHECK(g_sim.regs[(XGD_TRANS_CLK_SEL_B + 4u) / 4] == (7u << 28),
	      "pipec TRANS_CLK_SEL_C mismatch");
	CHECK(c.post_diag.isr_a_burst == 0xFFFFu, "isr_a_burst did not capture Pipe A ISR");
	CHECK(xgd_read_pipe_crc_pipe(&g_ops, 2u, &crc, &ctl_rb) == 0 &&
	      crc == 0xDEADBEEFu && ctl_rb == (XGD_BIT(31) | (4u << 28)),
	      "Pipe C CRC readback failed");
	xgd_teardown(&g_ops, &c);
	CHECK(!(g_sim.regs[(XGD_TRANS_CONF_B + 0x1000u) / 4] & XGD_TRANS_CONF_ENABLE),
	      "pipec teardown did not disable Pipe C");
	printf("PASS: test_round6_features\n");
	return 0;
}

static int test_ddc_i2c_and_audio_eld(void)
{
	struct xg_extdp_ctx c;
	struct xg_extdp_opts opts;
	uint8_t *ext, sum = 0;
	xg_u16 cur = 0u, maxv = 0u;
	xg_u8 tx_cmd[5] = { 0x51u, 0x82u, 0x01u, 0x10u, 0xACu };
	xg_u8 rx_buf[16];
	xg_u32 sd = 0u, rd = 0u;
	int i, rc;

	sim_init(1, XGD_PIN_ASSIGN_C, 0, 0, 2047);
	/* Add CEA-861 extension block 1 with 1 LPCM SAD + Speaker Alloc */
	g_sim.edid[1][126] = 1u;
	sum = 0;
	for (i = 0; i < 127; i++) sum = (xg_u8)(sum + g_sim.edid[1][i]);
	g_sim.edid[1][127] = (xg_u8)(0u - sum);
	ext = g_sim.edid[1] + 128;
	memset(ext, 0, 128);
	ext[0] = 0x02u; ext[1] = 0x03u; ext[2] = 12u; /* DTD offset after 8 bytes of data blocks */
	ext[4] = (1u << 5) | 3u; /* Audio Data Block, 3 bytes (1 SAD) */
	ext[5] = 0x09u; ext[6] = 0x07u; ext[7] = 0x07u; /* LPCM 2ch, 32/44.1/48kHz, 16/20/24-bit */
	ext[8] = (4u << 5) | 3u; /* Speaker Allocation Data Block, 3 bytes */
	ext[9] = 0x01u; /* FL/FR */
	sum = 0;
	for (i = 0; i < 127; i++) sum = (xg_u8)(sum + ext[i]);
	ext[127] = (xg_u8)(0u - sum);
	g_sim.edid_len[1] = 256u;

	memset(&c, 0, sizeof(c));
	opts = (struct xg_extdp_opts){ 0u, 0, 0, 3, 0, 0, 0, 1, 8, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
	rc = xgd_enable_ex(&g_ops, &c, -1, 0x20000000u, 36u * 1024u * 1024u, -1, &opts);
	CHECK(rc == XGD_OK, "audio/ELD enable failed");
	CHECK(c.audio_enabled == 1u && c.audio_sads == 1u && c.audio_spk_alloc == 0x01u,
	      "audio_enabled/sads/spk mismatch");
	CHECK(c.eld_len >= 24u && (c.eld_len & 3u) == 0u, "ELD len invalid or unaligned");
	CHECK(c.eld[0] == 0x10u && ((c.eld[5] >> 2) & 3u) == 1u && ((c.eld[5] >> 4) & 0xFu) == 1u,
	      "ELD v2 DP header mismatch");
	CHECK((g_sim.regs[XGD_AUD_PIN_BUF_CTL / 4] & XGD_AUD_PIN_BUF_ENABLE) != 0u, "AUD_PIN_BUF_ENABLE missing");
	CHECK((g_sim.regs[XGD_AUD_TS_CDCLK_M / 4] & XGD_AUD_TS_CDCLK_M_EN) != 0u, "AUD_TS_CDCLK_M_EN missing");
	CHECK((g_sim.regs[XGD_AUD_CONFIG_BE / 4] & XGD_HBLANK_EARLY_EN_TGL(2)) != 0u, "HBLANK_EARLY_EN_TGL(C) missing");
	CHECK((g_sim.regs[XGD_HSW_AUD_PIN_ELD_CP_VLD / 4] & (XGD_AUD_OUTPUT_EN(2) | XGD_AUD_ELD_VALID(2))) ==
	      (XGD_AUD_OUTPUT_EN(2) | XGD_AUD_ELD_VALID(2)), "Pipe C OUTPUT_EN|ELD_VALID missing");
	CHECK((g_sim.regs[XGD_HSW_AUD_CFG(2) / 4] & XGD_AUD_CFG_N_VALUE_INDEX) != 0u,
	      "Pipe C HSW_AUD_CFG N_VALUE_INDEX missing");
	CHECK((g_sim.regs[XGD_HSW_AUD_CHICKENBIT / 4] & XGD_SKL_AUD_CODEC_WAKE) != 0u,
	      "SKL_AUD_CODEC_WAKE not asserted");
	CHECK(c.post_diag.aud_pin_vld == g_sim.regs[XGD_HSW_AUD_PIN_ELD_CP_VLD / 4],
	      "post_diag did not capture aud_pin_vld");

	/* DDC/CI VCP 0x10 get with 2 I2C_DEFER retries + DDCCI_REPLY length parsing */
	g_sim.ddc_reply[0] = 0x6Eu; g_sim.ddc_reply[1] = 0x88u; /* len = 8 -> total 11 */
	g_sim.ddc_reply[2] = 0x02u; g_sim.ddc_reply[3] = 0x00u; g_sim.ddc_reply[4] = 0x10u;
	g_sim.ddc_reply[5] = 0x00u; g_sim.ddc_reply[6] = 0x00u; g_sim.ddc_reply[7] = 100u;
	g_sim.ddc_reply[8] = 0x00u; g_sim.ddc_reply[9] = 42u;   g_sim.ddc_reply[10] = 0x00u;
	g_sim.ddc_defer_left = 2;
	g_sim.ddc_tx_len = 0u; g_sim.ddc_reply_pos = 0u; g_sim.ddc_tx_had_stop = 0;
	rc = xgd_ddc_get_vcp(&g_ops, 1u, 0, 0x10u, &cur, &maxv);
	CHECK(rc == 0 && cur == 42u && maxv == 100u, "DDC get VCP 0x10 failed");
	CHECK(g_sim.ddc_defer_left == 0 && g_sim.ddc_tx_had_stop == 1 && g_sim.ddc_tx_len == 5u &&
	      memcmp(g_sim.ddc_last_tx, tx_cmd, 5) == 0, "DDC write/defer/STOP mismatch");
	CHECK(g_sim.ddc_reply_pos == 11u, "DDCCI_REPLY did not stop at embedded length 11");

	/* Separate 0x6E write then 0x6F simple read (LegionMonitorHID pattern) */
	g_sim.ddc_tx_len = 0u; g_sim.ddc_reply_pos = 0u; g_sim.ddc_tx_had_stop = 0;
	memset(rx_buf, 0, sizeof(rx_buf));
	CHECK(xgd_i2c_aux_xfer(&g_ops, 1u, 0, XGD_I2C_SIMPLE, 0x6Eu, 0u, 0, tx_cmd, 5u,
			       XGD_I2C_NONE, 0u, 0, 0u, 0u, &sd, &rd) == 0 && sd == 5u && g_sim.ddc_tx_had_stop == 1,
	      "0x6E standalone write failed");
	CHECK(xgd_i2c_aux_xfer(&g_ops, 1u, 0, XGD_I2C_NONE, 0u, 0u, 0, 0, 0u,
			       XGD_I2C_SIMPLE, 0x6Fu, rx_buf, 12u, 0u, &sd, &rd) == 0 && rd == 12u && rx_buf[9] == 42u,
	      "0x6F standalone read failed");

	xgd_teardown(&g_ops, &c);
	CHECK((g_sim.regs[XGD_HSW_AUD_PIN_ELD_CP_VLD / 4] & (XGD_AUD_OUTPUT_EN(2) | XGD_AUD_ELD_VALID(2))) == 0u,
	      "teardown did not clear Pipe C OUTPUT_EN/ELD_VALID");
	CHECK((g_sim.regs[XGD_HSW_AUD_CFG(2) / 4] & XGD_AUD_CFG_N_PROG_ENABLE) != 0u,
	      "teardown did not disable audio timestamps");
	printf("PASS: test_ddc_i2c_and_audio_eld\n");
	return 0;
}

int main(void)
{
	(void)test_probe_zero_write();
	(void)test_dpalt_4lane();
	(void)test_dpalt_2lane_isolation();
	(void)test_tbt_alt();
	(void)test_fault_rollbacks();
	(void)test_mbus_unjoin_and_hotplug();
	(void)test_dual_xeflip_place_avoid();
	(void)test_vbt_rev_lttpr_tps4();
	(void)test_round4_features();
	(void)test_round5_features();
	(void)test_round6_features();
	(void)test_ddc_i2c_and_audio_eld();
	if (g_failures) {
		fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
		return 1;
	}
	printf("ALL PASSED (12/12 test suites)\n");
	return 0;
}
