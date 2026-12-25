/* Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT */
/*
 * Pure-C Display 14 (MTL/ARL, XELPDP) external DisplayPort bring-up core.
 *
 * Zero OS/Linux/FreeBSD headers so it compiles identically inside XeGfx.kext
 * (-nostdinc -ffreestanding) and in the host register-model unit test.
 * Register definitions and sequences match drm-kmod i915 display 14 (MIT).
 */
#ifndef _XG_EXTDP_CORE_H_
#define _XG_EXTDP_CORE_H_

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned char xg_u8;
typedef unsigned short xg_u16;
typedef unsigned int xg_u32;
typedef unsigned long long xg_u64;

/* ---------- Display 14 (XELPDP) register map ---------- */

#define XGD_BIT(n)			(1u << (n))

/* Power Wells, Fuses, CDCLK, DBUF, MBUS, PMDemand */
#define XGD_FUSE_STATUS			0x42000u
#define XGD_FUSE_PG1			XGD_BIT(26)
#define XGD_FUSE_PG2			XGD_BIT(25)
#define XGD_FUSE_PGA			XGD_BIT(21)
#define XGD_FUSE_PGB			XGD_BIT(20)
#define XGD_FUSE_PGC			XGD_BIT(19)

#define XGD_DBUF_CTL_S2			0x44300u
#define XGD_DBUF_CTL_S3			0x44304u
#define XGD_DBUF_CTL_S1			0x44FE8u
#define XGD_DBUF_CTL_S0			0x45008u
#define XGD_DBUF_POWER_REQ		XGD_BIT(31)
#define XGD_DBUF_POWER_STATE		XGD_BIT(30)

#define XGD_MBUS_CTL			0x4438Cu
#define XGD_MBUS_JOIN			XGD_BIT(31)
#define XGD_MBUS_HASH_1X4		XGD_BIT(30)
#define XGD_MBUS_JOIN_PIPE_MASK		(7u << 26)
#define XGD_MBUS_JOIN_PIPE_NONE		(7u << 26)

#define XGD_DISP_ARB_CTL		0x45000u
#define XGD_DISP_ARB_CTL2		0x45004u
#define XGD_MBUS_ABOX0_CTL		0x45038u
#define XGD_MBUS_ABOX1_CTL		0x45048u
#define XGD_MBUS_ABOX2_CTL		0x4504Cu
#define XGD_BW_BUDDY0_CTL		0x45130u
#define XGD_BW_BUDDY1_CTL		0x45140u
#define XGD_BW_BUDDY2_CTL		0x45150u
#define XGD_DE_PIPE_ISR_A		0x44400u
#define XGD_DE_PIPE_IMR_A		0x44404u
#define XGD_DE_PIPE_IIR_A		0x44408u
#define XGD_DE_PIPE_IER_A		0x4440Cu
#define XGD_DE_PIPE_ISR_B		0x44410u
#define XGD_DE_PIPE_IMR_B		0x44414u
#define XGD_DE_PIPE_IIR_B		0x44418u	/* GEN8_DE_PIPE_IIR(PIPE_B), bit 31 = FIFO underrun */
#define XGD_DE_PIPE_IER_B		0x4441Cu
#define XGD_PMDEMAND_REQ0		0x45230u
#define XGD_PMDEMAND_REQ1		0x45234u
#define XGD_MTL_PIPEDMC_CTL		0x45250u
#define XGD_GEN9_CLKGATE_DIS_0		0x46530u
#define XGD_PMDEMAND_VOLT_MASK		(7u << 12)
#define XGD_PMDEMAND_REQ_EN		XGD_BIT(31)
#define XGD_PMDEMAND_PIPES_MASK		(3u << 6)
#define XGD_PMDEMAND_DBUFS_MASK		(3u << 4)
#define XGD_PMDEMAND_PHYS_MASK		(7u << 0)
#define XGD_PMDEMAND_CDCLK_MASK		(0x7FFu << 20)
#define XGD_PMDEMAND_DDICLK_MASK	(0x7FFu << 8)
#define XGD_PMDEMAND_PLLS_MASK		(7u << 0)

#define XGD_DC_STATE_EN			0x45504u
#define XGD_HOLD_PHY_PG1_LATCH		XGD_BIT(20)
#define XGD_HOLD_PHY_CLKREQ_PG1_LATCH	XGD_BIT(21)

#define XGD_WM_LINETIME_A		0x45270u
#define XGD_WM_LINETIME_B		0x45274u

#define XGD_PWR_WELL_CTL2		0x45404u
#define XGD_PW1_REQ			0x00000002u
#define XGD_PW1_ST			0x00000001u
#define XGD_PW2_REQ			0x00000008u
#define XGD_PW2_ST			0x00000004u
#define XGD_PWA_REQ			0x00000800u
#define XGD_PWA_ST			0x00000400u
#define XGD_PWB_REQ			0x00002000u
#define XGD_PWB_ST			0x00001000u
#define XGD_PWC_REQ			0x00008000u
#define XGD_PWC_ST			0x00004000u

#define XGD_MTL_LAT_LP0_LP1		0x45780u
#define XGD_MTL_LAT_LP2_LP3		0x45784u
#define XGD_MTL_LAT_LP4_LP5		0x45788u

#define XGD_CDCLK_CTL			0x46000u
#define XGD_CDCLK_SQUASH_CTL		0x46008u
#define XGD_CDCLK_SQUASH_EN		XGD_BIT(31)
#define XGD_CDCLK_PLL_ENABLE		0x46070u
#define XGD_CDCLK_PLL_EN_BIT		XGD_BIT(31)
#define XGD_CDCLK_PLL_LOCK		XGD_BIT(30)

#define XGD_DSSM			0x51004u
#define XGD_TRANS_CLK_SEL_A		0x46140u
#define XGD_TRANS_CLK_SEL_B		0x46144u

/* Pipe A/B color */
#define XGD_PIPE_CSC_MODE_A		0x49028u
#define XGD_PIPE_CSC_MODE_B		0x49128u
#define XGD_GAMMA_MODE_A		0x4A480u
#define XGD_GAMMA_MODE_B		0x4AC80u

/* Transcoder A read-only ref (0x60000..) */
#define XGD_HTOTAL_A			0x60000u
#define XGD_HBLANK_A			0x60004u
#define XGD_HSYNC_A			0x60008u
#define XGD_VTOTAL_A			0x6000Cu
#define XGD_VBLANK_A			0x60010u
#define XGD_VSYNC_A			0x60014u
#define XGD_PIPE_SRCSZ_A		0x6001Cu
#define XGD_DATA_M1_A			0x60030u
#define XGD_DATA_N1_A			0x60034u
#define XGD_LINK_M1_A			0x60040u
#define XGD_LINK_N1_A			0x60044u
#define XGD_TRANS_SET_CONTEXT_LATENCY_A	0x6007Cu
#define XGD_VIDEO_DIP_CTL_A		0x60200u
#define XGD_TRANS_VRR_CTL_A		0x60420u
#define XGD_MTL_CHICKEN_TRANS_A		0x604E0u
#define XGD_DDI_BUF_CTL_A		0x64000u
#define XGD_PORT_BUF_CTL1_A		0x64004u
#define XGD_PORT_CLOCK_CTL_A		0x640E0u
#define XGD_AUD_DP2_CTRL_B		0x651BCu
#define XGD_AUD_SDP_SPLIT_EN		XGD_BIT(31)
#define XGD_AUD_PIN_BUF_CTL		0x48414u
#define XGD_AUD_PIN_BUF_ENABLE		XGD_BIT(31)
#define XGD_HSW_AUD_CFG(t)		(0x65000u + 0x100u * (xg_u32)(t))
#define XGD_AUD_CFG_N_VALUE_INDEX	XGD_BIT(29)
#define XGD_AUD_CFG_N_PROG_ENABLE	XGD_BIT(28)
#define XGD_AUD_CFG_HDMI_CLK_MASK	(0xFu << 16)
#define XGD_AUD_CFG_N_MASK		((0xFFu << 20) | (0xFFFu << 4))
#define XGD_HSW_AUD_EDID_DATA(t)	(0x65050u + 0x100u * (xg_u32)(t))
#define XGD_HSW_AUD_PIPE_CONV_CFG	0x6507Cu
#define XGD_HSW_AUD_DIP_ELD_CTRL(t)	(0x650B4u + 0x100u * (xg_u32)(t))
#define XGD_ELD_ADDR_MASK		(0x1Fu << 5)
#define XGD_HSW_AUD_PIN_ELD_CP_VLD	0x650C0u
#define XGD_AUD_ELD_VALID(t)		((1u << 0) << ((xg_u32)(t) * 4u))
#define XGD_AUD_CP_READY(t)		((1u << 1) << ((xg_u32)(t) * 4u))
#define XGD_AUD_OUTPUT_EN(t)		((1u << 2) << ((xg_u32)(t) * 4u))
#define XGD_AUD_FREQ_CNTRL		0x65900u
#define XGD_AUD_TS_CDCLK_M		0x65EA0u
#define XGD_AUD_TS_CDCLK_M_EN		XGD_BIT(31)
#define XGD_AUD_TS_CDCLK_N		0x65EA4u
#define XGD_AUD_CONFIG_BE		0x65EF0u
#define XGD_HBLANK_EARLY_EN_TGL(t)	XGD_BIT(24u + (xg_u32)(t))
#define XGD_HSW_AUD_CHICKENBIT		0x65F10u
#define XGD_SKL_AUD_CODEC_WAKE		XGD_BIT(15)
#define XGD_DSS_CTL1_A			0x67400u
#define XGD_DSS_CTL1_B			0x78200u
#define XGD_DSS_CTL2_B			0x78204u

/* Transcoder B (0x61000..) */
#define XGD_HTOTAL_B			0x61000u
#define XGD_HBLANK_B			0x61004u
#define XGD_HSYNC_B			0x61008u
#define XGD_VTOTAL_B			0x6100Cu
#define XGD_VBLANK_B			0x61010u
#define XGD_VSYNC_B			0x61014u
#define XGD_PIPE_SRCSZ_B		0x6101Cu
#define XGD_TRANS_VSYNCSHIFT_B		0x61028u
#define XGD_TRANS_MULT_B		0x6102Cu
#define XGD_DATA_M1_B			0x61030u
#define XGD_DATA_N1_B			0x61034u
#define XGD_LINK_M1_B			0x61040u
#define XGD_LINK_N1_B			0x61044u
#define XGD_PIPE_CRC_CTL_A		0x60050u
#define XGD_PIPE_CRC_RES_1_A		0x60064u
#define XGD_PIPE_CRC_CTL_B		0x61050u
#define XGD_PIPE_CRC_RES_1_B		0x61064u
#define XGD_PIPE_CRC_RES_2_B		0x61068u
#define XGD_TRANS_SET_CONTEXT_LATENCY_B	0x6107Cu
#define XGD_TRANS_DP2_CTL_B		0x610A0u
#define XGD_TRANS_DDI_FUNC_CTL_A	0x60400u
#define XGD_TRANS_MSA_MISC_A		0x60410u
#define XGD_DP_TP_CTL_A			0x60540u
#define XGD_DP_TP_STATUS_A		0x60544u
#define XGD_TRANS_DDI_FUNC_CTL_B	0x61400u
#define XGD_TRANS_DDI_FUNC_CTL2_B	0x61404u
#define XGD_TRANS_MSA_MISC_B		0x61410u
#define XGD_TRANS_VRR_CTL_B		0x61420u
#define XGD_TRANS_VRR_VMAX_B		0x61424u
#define XGD_TRANS_VRR_VMIN_B		0x61428u
#define XGD_TRANS_VRR_STATUS_B		0x6142Cu
#define XGD_TRANS_VRR_FLIPLINE_B	0x61438u
#define XGD_TRANS_PUSH_B		0x61A70u
#define XGD_VIDEO_DIP_CTL_B		0x61200u
#define XGD_MTL_CHICKEN_TRANS_B		0x614E0u
#define XGD_DP_TP_CTL_B			0x61540u	/* TGL_DP_TP_CTL(TRANSCODER_B) */
#define XGD_DP_TP_STATUS_B		0x61544u	/* TGL_DP_TP_STATUS(TRANSCODER_B) */
#define XGD_DDI_DP_COMP_CTL_B		0x615F0u
#define XGD_PS_1B_CTRL			0x68980u
#define XGD_PS_2B_CTRL			0x68A80u
#define XGD_DP_TP_ENABLE		XGD_BIT(31)
#define XGD_DP_TP_ENHANCED		XGD_BIT(18)
#define XGD_DP_TP_PAT_MASK		(7u << 8)
#define XGD_DP_TP_PAT1			(0u << 8)
#define XGD_DP_TP_PAT2			(1u << 8)
#define XGD_DP_TP_IDLE			(2u << 8)
#define XGD_DP_TP_NORMAL		(3u << 8)
#define XGD_DP_TP_PAT3			(4u << 8)
#define XGD_DP_TP_PAT4			(5u << 8)
#define XGD_DP_TP_IDLE_DONE		XGD_BIT(25)

/* Pipe A & Plane 1A (read-only except safe MBUS_JOIN unjoin shrink) */
#define XGD_TRANS_CONF_A		0x70008u
#define XGD_PIPE_MISC2_A		0x7002Cu
#define XGD_PIPE_MISC_A			0x70030u
#define XGD_PIPE_CHICKEN_A		0x70038u
#define XGD_PIPE_MBUS_DBOX_CTL_A	0x7003Cu
#define XGD_PIPE_FRMCOUNT_A		0x70040u
#define XGD_PLANE_CTL_1_A		0x70180u
#define XGD_PLANE_STRIDE_1_A		0x70188u
#define XGD_PLANE_SIZE_1_A		0x70190u
#define XGD_PLANE_SURF_1_A		0x7019Cu
#define XGD_PLANE_COLOR_CTL_1_A		0x701CCu
#define XGD_PLANE_WM0_1_A		0x70240u
#define XGD_PLANE_WM_SAGV_1_A		0x70258u
#define XGD_PLANE_WM_TRANS_1_A		0x70268u
#define XGD_PLANE_CHICKEN_1_A		0x7026Cu
#define XGD_PLANE_BUF_CFG_1_A		0x7027Cu

/* Pipe B & Plane 1B */
#define XGD_PIPE_DSL_B			0x71000u
#define XGD_TRANS_CONF_B		0x71008u
#define XGD_TRANS_CONF_ENABLE		XGD_BIT(31)
#define XGD_TRANS_CONF_STATE		XGD_BIT(30)
#define XGD_PIPE_MISC2_B		0x7102Cu
#define XGD_PIPE_MISC_B			0x71030u
#define XGD_PIPE_MISC_ROUND_TRUNC	XGD_BIT(8)	/* PIPE_MISC_PIXEL_ROUNDING_TRUNC */
#define XGD_SKL_BOTTOM_COLOR_B		0x71034u
#define XGD_SKL_BOTTOM_RED		0x3FF00000u	/* 10-bit pure red, gamma/CSC off */
#define XGD_PIPE_CHICKEN_B		0x71038u
#define XGD_PIPE_CHICKEN_MTL		(XGD_BIT(30) | XGD_BIT(15) | XGD_BIT(7))
#define XGD_PIPE_MBUS_DBOX_CTL_B	0x7103Cu
#define XGD_PIPE_FRMCOUNT_B		0x71040u
#define XGD_CUR_CTL_B			0x71080u
#define XGD_CUR_BUF_CFG_B		0x7117Cu
#define XGD_PLANE_CTL_1_B		0x71180u
#define XGD_PLANE_STRIDE_1_B		0x71188u
#define XGD_PLANE_POS_1_B		0x7118Cu
#define XGD_PLANE_SIZE_1_B		0x71190u
#define XGD_PLANE_KEYVAL_1_B		0x71194u
#define XGD_PLANE_KEYMSK_1_B		0x71198u
#define XGD_PLANE_SURF_1_B		0x7119Cu
#define XGD_PLANE_KEYMAX_1_B		0x711A0u
#define XGD_PLANE_OFFSET_1_B		0x711A4u
#define XGD_PLANE_SURFLIVE_1_B		0x711ACu
#define XGD_PLANE_AUX_DIST_1_B		0x711C0u
#define XGD_PLANE_AUX_OFFSET_1_B	0x711C4u
#define XGD_PLANE_CUS_CTL_1_B		0x711C8u
#define XGD_PLANE_COLOR_CTL_1_B		0x711CCu
#define XGD_PLANE_WM0_1_B		0x71240u
#define XGD_PLANE_WM_SAGV_1_B		0x71258u
#define XGD_PLANE_WM_SAGV_TRANS_1_B	0x7125Cu
#define XGD_PLANE_WM_TRANS_1_B		0x71268u
#define XGD_PLANE_CHICKEN_1_B		0x7126Cu
#define XGD_PLANE_CHICKEN_DISABLE_DPT	XGD_BIT(19)
#define XGD_PLANE_MIN_BUF_CFG_1_B	0x71274u
#define XGD_PLANE_BUF_CFG_1_B		0x7127Cu

/* Display 14 MBUS_DBOX_CTL value (single pipe per dbuf bank on MTL/ARL) */
#define XGD_MBUS_DBOX_MTL_SOLO		((2u << 5) | (16u << 20) | (1u << 17) | XGD_BIT(16) | 8u | (0xAu << 8) | (3u << 14))

/* DDI_BUF_CTL & VALFREQ for TC1..TC4 (port = 3 + tc) */
#define XGD_DDI_BUF_CTL(tc)		(0x64300u + 0x100u * (xg_u32)(tc))
#define XGD_DDI_CLK_VALFREQ(tc)		(0x64330u + 0x100u * (xg_u32)(tc))
#define XGD_DDI_BUF_ENABLE		XGD_BIT(31)
#define XGD_DDI_BUF_PORT_REVERSAL	XGD_BIT(16)

/* PCODE mailbox */
#define XGD_PCODE_MAILBOX		0x138124u
#define XGD_PCODE_DATA0			0x138128u
#define XGD_PCODE_DATA1			0x13812Cu
#define XGD_PCODE_TCCOLD		0x26u

/* PICA / SDE / TCSS / FIA (tc = 0..3) */
#define XGD_SDEISR			0xC4000u
#define XGD_PICA_ISR			0x16FE50u
#define XGD_PICA_PHY_CFG		0x16FE68u
#define XGD_TCSS_DDI_STATUS(tc)		(0x161500u + 4u * (xg_u32)(tc))
#define XGD_TCSS_PIN_ASSIGN_MASK	(0xFu << 25)
#define XGD_TCSS_READY			XGD_BIT(2)
#define XGD_TCSS_HPD_TBT		XGD_BIT(1)
#define XGD_TCSS_HPD_ALT		XGD_BIT(0)

#define XGD_FIA_BASE(fia)		((fia) == 0 ? 0x163000u : 0x16E000u)
#define XGD_DFLEXPA1(fia)		(XGD_FIA_BASE(fia) + 0x880u)
#define XGD_DFLEXDPPMS(fia)		(XGD_FIA_BASE(fia) + 0x890u)
#define XGD_DFLEXDPSP(fia)		(XGD_FIA_BASE(fia) + 0x8A0u)

#define XGD_PIN_ASSIGN_C		0x3u
#define XGD_PIN_ASSIGN_D		0x4u
#define XGD_PIN_ASSIGN_E		0x5u

/* USBC / C20 PHY port block (tc = 0..3) */
#define XGD_PORT_BUF_CTL1(tc)		(0x16F200u + 0x200u * (xg_u32)(tc))
#define XGD_PORT_BUF_CTL2(tc)		(0x16F204u + 0x200u * (xg_u32)(tc))
#define XGD_PORT_BUF_CTL3(tc)		(0x16F208u + 0x200u * (xg_u32)(tc))

#define XGD_PB1_D2D_ENABLE		XGD_BIT(29)
#define XGD_PB1_D2D_STATE		XGD_BIT(28)
#define XGD_PB1_SOC_PHY_READY		XGD_BIT(24)
#define XGD_PB1_DATA_WIDTH_MASK		(3u << 18)
#define XGD_PB1_DATA_10BIT		(0u << 18)
#define XGD_PB1_DATA_40BIT		(2u << 18)
#define XGD_PB1_PORT_REVERSAL		XGD_BIT(16)
#define XGD_PB1_IO_SELECT_TBT		XGD_BIT(11)
#define XGD_PB1_PHY_IDLE		XGD_BIT(7)
#define XGD_PB1_TC_PHY_OWNERSHIP	XGD_BIT(6)
#define XGD_PB1_TCSS_PWR_REQ		XGD_BIT(5)
#define XGD_PB1_TCSS_PWR_STATE		XGD_BIT(4)
#define XGD_PB1_PORT_WIDTH_MASK		(7u << 1)

#define XGD_PB2_PIPE_RESET(l)		XGD_BIT(31u - (xg_u32)(l))
#define XGD_PB2_PHY_STATUS(l)		XGD_BIT(29u - (xg_u32)(l))
#define XGD_PB2_PD_UPDATE(l)		XGD_BIT(25u - (xg_u32)(l))
#define XGD_PB2_PD_NEW(l, v)		(((xg_u32)(v) & 0xFu) << ((l) ? 16u : 20u))
#define XGD_PB2_PD_READY_MASK		(0xFu << 4)
#define XGD_PB2_PD_READY(v)		(((xg_u32)(v) & 0xFu) << 4)

#define XGD_PB3_ACTIVE_MASK		0xFu
#define XGD_PB3_STAGGER_MASK		(0xFFu << 8)

#define XGD_CX0_P0_ACTIVE		0x0u
#define XGD_CX0_P2_READY		0x2u
#define XGD_CX0_P2_RESET		0x2u
#define XGD_CX0_P4PG_DISABLE		0xCu

#define XGD_AUX_CTL(tc)			(0x16F210u + 0x200u * (xg_u32)(tc))
#define XGD_AUX_DATA(tc, i)		(0x16F214u + 0x200u * (xg_u32)(tc) + 4u * (xg_u32)(i))
#define XGD_AUX_SEND_BUSY		XGD_BIT(31)
#define XGD_AUX_DONE			XGD_BIT(30)
#define XGD_AUX_IRQ			XGD_BIT(29)
#define XGD_AUX_TIMEOUT_ERR		XGD_BIT(28)
#define XGD_AUX_TIMEOUT_MAX		(3u << 26)
#define XGD_AUX_RECV_ERR		XGD_BIT(25)
#define XGD_AUX_POWER_REQ		XGD_BIT(19)
#define XGD_AUX_POWER_ST		XGD_BIT(18)
#define XGD_AUX_TBT_IO			XGD_BIT(11)

#define XGD_M2P_CTL(tc, l)		(0x16F240u + 0x200u * (xg_u32)(tc) + 4u * (xg_u32)(l))
#define XGD_P2M_STAT(tc, l)		(0x16F248u + 0x200u * (xg_u32)(tc) + 4u * (xg_u32)(l))
#define XGD_MSGBUS_TIMER(tc, l)		(0x16F258u + 0x200u * (xg_u32)(tc) + 4u * (xg_u32)(l))
#define XGD_MSGBUS_TIMER_VAL		0x0000A000u

#define XGD_M2P_PENDING			XGD_BIT(31)
#define XGD_M2P_WR_UNC			(1u << 27)
#define XGD_M2P_WR_COM			(2u << 27)
#define XGD_M2P_RD			(3u << 27)
#define XGD_M2P_RESET			XGD_BIT(15)
#define XGD_P2M_READY			XGD_BIT(31)
#define XGD_P2M_ERROR			XGD_BIT(15)
#define XGD_P2M_RD_ACK			4u
#define XGD_P2M_WR_ACK			5u

#define XGD_PORT_CLOCK_CTL(tc)		(0x16F260u + 0x200u * (xg_u32)(tc))
#define XGD_PCLK_PLL_REQ(l)		XGD_BIT(31u - 4u * (xg_u32)(l))
#define XGD_PCLK_PLL_ACK(l)		XGD_BIT(30u - 4u * (xg_u32)(l))
#define XGD_PCLK_REFCLK_REQ(l)		XGD_BIT(29u - 4u * (xg_u32)(l))
#define XGD_PCLK_REFCLK_ACK(l)		XGD_BIT(28u - 4u * (xg_u32)(l))
#define XGD_TBT_CLK_REQ			XGD_BIT(19)
#define XGD_TBT_CLK_ACK			XGD_BIT(18)
#define XGD_DDI_CLK_SEL_MASK		(0xFu << 12)
#define XGD_DDI_CLK_SEL(v)		(((xg_u32)(v) & 0xFu) << 12)
#define XGD_DDI_CLK_MAXPCLK		0x8u
#define XGD_DDI_CLK_TBT_162		0xCu
#define XGD_DDI_CLK_TBT_270		0xDu
#define XGD_DDI_CLK_TBT_540		0xEu
#define XGD_DDI_CLK_TBT_810		0xFu
#define XGD_FWD_CLK_UNGATE		XGD_BIT(10)
#define XGD_LANE1_PHY_CLK_SEL		XGD_BIT(8)
#define XGD_SSC_EN_PLLB			XGD_BIT(0)

/* C20 MsgBus / SRAM addresses */
#define XGD_C20_WR_ADDR_L		0xC02u
#define XGD_C20_WR_ADDR_H		0xC03u
#define XGD_C20_WR_DATA_L		0xC04u
#define XGD_C20_WR_DATA_H		0xC05u
#define XGD_C20_RD_ADDR_L		0xC06u
#define XGD_C20_RD_ADDR_H		0xC07u
#define XGD_C20_RD_DATA_L		0xC08u
#define XGD_C20_RD_DATA_H		0xC09u
#define XGD_C20_SERDES_RATE		0xD00u
#define XGD_C20_CUSTOM_WIDTH		0xD02u
#define XGD_C20_OVRD			0xD71u
#define XGD_C20_VDROVRD(lane, tx, c)	(0xD80u + (xg_u32)(((lane) ^ (tx)) * 0x10u) + (xg_u32)(c))
#define XGD_CX0_TX_CTL2(tx)		(0x400u + (xg_u32)((tx) - 1) * 0x200u + 2u)
#define XGD_CX0_DISABLE_TX		0x40u

#define XGD_C20_A_TX(i)			(0xCF2Eu - (xg_u32)(i))
#define XGD_C20_B_TX(i)			(0xCF2Au - (xg_u32)(i))
#define XGD_C20_A_CMN(i)		(0xCDAAu - (xg_u32)(i))
#define XGD_C20_B_CMN(i)		(0xCDA5u - (xg_u32)(i))
#define XGD_C20_A_MPLLB(i)		(0xCB5Au - (xg_u32)(i))
#define XGD_C20_B_MPLLB(i)		(0xCB4Eu - (xg_u32)(i))

/* ---------- Modes, TC states, error & teardown flags ---------- */

#define XGD_MAX_MODES			16
#define XGD_MODE_FB_1080P		16
#define XGD_MODE_FB_720P		17
#define XGD_MAX_TC_PORTS		4
#define XGD_MAX_VBT_DEVS		16
#define XGD_WM_LEVELS			6
#define XGD_DBUF_TOTAL			4096u
#define XGD_DBUF_PIPE_A_END		2048u
#define XGD_DBUF_PIPE_B_START		2048u
#define XGD_DBUF_PIPE_B_END		4096u

enum {
	XGD_MODE_NONE = 0,
	XGD_MODE_DP_ALT = 1,
	XGD_MODE_TBT_ALT = 2,
	XGD_MODE_LEGACY = 3,
};

enum {
	XGD_OK = 0,
	XGD_E_NO_PORT = -1,
	XGD_E_TCCOLD = -2,
	XGD_E_TCSS_PWR = -3,
	XGD_E_OWNERSHIP = -4,
	XGD_E_POWER = -5,
	XGD_E_AUX = -6,
	XGD_E_DPCD = -7,
	XGD_E_EDID = -8,
	XGD_E_MODE = -9,
	XGD_E_WM = -10,
	XGD_E_PLL = -11,
	XGD_E_DDI = -12,
	XGD_E_TRAIN_CR = -13,
	XGD_E_TRAIN_EQ = -14,
	XGD_E_SCANOUT = -15,
	XGD_E_UNPLUGGED = -16,
	XGD_E_BUSY = -17,
	XGD_E_ARG = -18,
};

enum {
	XGD_D_TCCOLD	= (1u << 0),
	XGD_D_TCSS_PWR	= (1u << 1),
	XGD_D_OWNERSHIP	= (1u << 2),
	XGD_D_IO_TBT	= (1u << 3),
	XGD_D_PWB	= (1u << 4),
	XGD_D_AUX	= (1u << 5),
	XGD_D_SINK_PWR	= (1u << 6),
	XGD_D_PLL	= (1u << 7),
	XGD_D_TRANSCLK	= (1u << 8),
	XGD_D_DDI_BUF	= (1u << 9),
	XGD_D_D2D	= (1u << 10),
	XGD_D_DP_TP	= (1u << 11),
	XGD_D_PIPE	= (1u << 12),
	XGD_D_TRANSFUNC	= (1u << 13),
	XGD_D_TRANSCONF	= (1u << 14),
	XGD_D_AUDIO	= (1u << 15),
};

struct xg_extdp_ops {
	void *ctx;
	xg_u32 (*rd)(void *ctx, xg_u32 off);
	void (*wr)(void *ctx, xg_u32 off, xg_u32 val);
	int (*pcode)(void *ctx, xg_u32 mbox, xg_u32 *data0, xg_u32 *data1);
	void (*delay_us)(void *ctx, xg_u32 us);
	void (*sleep_ms)(void *ctx, xg_u32 ms);
	void (*log)(void *ctx, const char *msg);
};

struct xg_extdp_timing {
	xg_u32 clock_khz;
	xg_u16 hactive, hblank, hso, hsw;
	xg_u16 vactive, vblank, vso, vsw;
	xg_u32 refresh_mhz;
	xg_u8 hpos, vpos;
	xg_u8 fallback;
};

struct xg_extdp_modes {
	xg_u32 count;
	xg_u32 preferred_idx;
	char name[14];
	xg_u16 mfg_id;
	xg_u16 prod_code;
	xg_u16 mm_w, mm_h;
	struct xg_extdp_timing list[XGD_MAX_MODES];
};

struct xg_extdp_vbt_dev {
	xg_u16 handle;
	xg_u16 device_type;
	xg_u8 dvo_port;
	xg_u8 aux_channel;
	xg_u8 is_type_c;
	xg_u8 is_tbt;
	xg_u8 dp_support;
	xg_u8 hdmi_support;
	xg_u8 lane_reversal;
	xg_u8 lttpr_non_transparent;
	xg_u8 flags_c23;
};

struct xg_extdp_port_probe {
	xg_u32 pica_dpalt;
	xg_u32 pica_tbt;
	xg_u32 sde_legacy;
	xg_u32 tcss_status;
	xg_u32 dflex_pa1;
	xg_u32 dflex_dppms;
	xg_u32 dflex_dpsp;
	xg_u32 port_buf_ctl1;
	xg_u32 ddi_buf_ctl;
	xg_u32 aux_ctl;
	xg_u8 pin_assign;
	xg_u8 max_lanes;
	xg_u8 mode;		/* XGD_MODE_* */
};

struct xg_extdp_probe_report {
	xg_u32 pica_isr;
	xg_u32 sde_isr;
	xg_u32 pwr_well_ctl2;
	xg_u32 cdclk_ctl;
	xg_u32 cdclk_squash_ctl;
	xg_u32 cdclk_pll_enable;
	xg_u32 cdclk_khz;
	xg_u32 mbus_ctl;
	xg_u8 mbus_joined;
	xg_u32 dbuf_ctl[4];
	xg_u32 pipe_a_conf;
	xg_u32 pipe_a_size;
	xg_u32 pipe_a_buf_cfg;
	xg_u16 latency[XGD_WM_LEVELS];
	struct xg_extdp_port_probe tc[XGD_MAX_TC_PORTS];
	xg_u8 vbt_ok;
	xg_u16 vbt_ver;
	xg_u16 bdb_ver;
	xg_u32 vbt_dev_count;
	struct xg_extdp_vbt_dev vbt_devs[XGD_MAX_VBT_DEVS];
};

struct xg_extdp_wm_level {
	xg_u8 enable;
	xg_u16 blocks;
	xg_u16 lines;
	xg_u16 min_ddb;
};

struct xg_extdp_opts {
	xg_u8 vbt_rev_mask;
	int rev_override;	/* -1 auto, 0 normal, 1 reversed */
	int lttpr_override;	/* -1 auto, 0 transparent, 1 non-transparent */
	int eqp_override;	/* -1 auto, 2/3/4 force TPS2/TPS3/TPS4 */
	int ssc_enable;		/* 0 off (default), 1 on (PLLB SSC + DPCD 0x107=0x10) */
	int vblank_vactive;	/* 0 Display13+ VBLANK_START=0 (default), 1 VBLANK_START=vactive-1 */
	int ctx_lat;		/* 0 default, 1 sets TRANS_SET_CONTEXT_LATENCY_B=1 */
	int msa_sync;		/* -1/1 SYNC_CLOCK=1 (default), 0 SYNC_CLOCK=0 */
	int bpc;		/* 0/8 default (8bpc), 10 (10bpc) */
	int rate_khz;		/* 0 auto, or 162000/270000/540000/810000 */
	int pa_parity;		/* 0 default, 1 match Pipe A misc/misc2/chk/chkt/vblk/clat */
	int tp_order;		/* 0 IDLE->0x102->N->T, 1 N->0x102->T, 2 T->IDLE->0x102->N, 3 T->N->0x102 */
	int port_sel_ovr;	/* 0 default (4+tc), 2..7 override TRANS_DDI_FUNC_CTL_B[30:27] */
	int no_enhanced;	/* 0 default, 1 disable enhanced framing */
	int ign_msa;		/* 0 default, 1 set DPCD 0x107 bit 7 (MSA_TIMING_PAR_IGNORE_EN) */
	int tu_size;		/* 0 default (64), 32..64 override TU in DATA_M1_B */
	int no_d3_teardown;	/* 0 default, 1 skip DPCD 0x600=2 on teardown */
	int no_plane;		/* 0 default, 1 keep Plane 1 off and output solid red bottom color */
	int dbox_pa;		/* 0 default, 1 copy PIPE_MBUS_DBOX_CTL_A */
	int wm0_only;		/* 0 default, 1 only WM0, 2 copy PLANE_WM0_1_A into WM0 */
	int plane_pa;		/* 0 default, 1 match Pipe A DPT/PLANE_CTL/GAMMA/CSC */
	int use_pipe_c;		/* 0 Pipe B (default), 1 Pipe C / Transcoder C / Plane 1C */
};

struct xg_extdp_diag {
	xg_u32 trans_conf, trans_ddi_func, trans_clk_sel;
	xg_u32 dp_tp_ctl, dp_tp_stat, pclk_ctl, pb1, ddi_buf;
	xg_u32 data_m1, data_n1, link_m1, link_n1;
	xg_u32 htotal, hblank, hsync, vtotal, vblank, vsync, pipesrc, ctx_lat;
	xg_u32 pipe_misc, pipe_misc2, pipe_chicken, dbox_b, plane_ctl, plane_surflive;
	xg_u32 pipe_dsl, pipe_frm, pipe_iir;
	xg_u32 pmdemand0, pmdemand1;
	xg_u32 dc_state, pb2, pb3, dip_ctl, plane_chicken_b, msa_misc_b, pica_now, tcss_now;
	xg_u32 chicken_trans_b, vrr_ctl_b, dss1_b, dss2_b, aud_dp2_b;
	xg_u32 pipedmc_ctl, clkgate0, disp_arb, disp_arb2, gamma_b, csc_b, pcol_b;
	xg_u32 pa_tp_ctl, pa_tp_stat, pa_func, pa_msa, pa_misc, pa_chk, pa_pchk;
	xg_u32 pa_htotal, pa_hblank, pa_hsync, pa_vtotal, pa_vblank, pa_vsync, pa_srcsz, pa_ctxlat;
	xg_u32 pa_dm1, pa_dn1, pa_lm1, pa_ln1, pa_clksel, pa_vrr, pa_chkt;
	xg_u32 pa_misc2, pa_dbox, pa_pctl, pa_pcol, pa_gamma, pa_csc;
	xg_u32 pa_ddi, pa_pb1, pa_pclk, pa_dss1, pa_dip;
	xg_u8 dpcd_200[8];
	xg_u8 dpcd_ok;
	xg_u8 dpcd_210[8];
	xg_u8 dpcd_100[9];
	xg_u8 dpcd_600;
	xg_u8 dpcd_ext_ok;
	xg_u8 lttpr_st[13];
	xg_u8 lttpr_st_ok;
	xg_u8 dpcd_021, dpcd_111, dpcd_10a, dpcd_extra_ok;
	xg_u8 dpcd_esi[6];
	xg_u8 lttpr_phy1[5];
	xg_u32 ddi_valfreq, dp_comp_ctl_b;
	xg_u8 c20_serdes, c20_cwidth, c20_ovrd, c20_txctl[4], c20_vdr[3], c20_ok;
	xg_u16 c20_tx0, c20_tx1, c20_cmn0, c20_mpllb0, c20_mpllb1;
	xg_u8 sink_oui[12], branch_oui[12], lttpr_phy_cfg[5], oui_ok;
	xg_u16 sink_crc[3];
	xg_u8 sink_crc_misc, sink_crc_ok;
	xg_u32 pipe_isr_b, vrr_vmax_b, vrr_vmin_b, vrr_flip_b, trans_push_b, pica_cfg;
	xg_u8 dpcd_060, dpcd_090, dpcd_120, dpcd_160, dpcd_270, dpcd_r5_ok;
	xg_u32 pipe_isr_a, pipe_iir_a, pipe_ier_a, pipe_ier_b, pipe_imr_b;
	xg_u32 isr_a_burst, isr_b_burst;
	xg_u32 crc_ctl_a, crc_res_a, crc_res2_b;
	xg_u32 wm_a0, wm_a1, wm_b0, wm_b1, wm_b_sagv, pbuf_b, ltime_a, ltime_b;
	xg_u32 lat_r0, lat_r1, lat_r2, abox0, abox1, abox2, buddy0, buddy1, fuse;
	xg_u32 aud_pin_buf, aud_freq, aud_pin_vld, aud_cfg, aud_dip;
	xg_u32 aud_be, aud_chk, aud_ts_m, aud_ts_n, aud_pipe_conv;
};

struct xg_extdp_td_trace {
	xg_u8 valid;
	xg_u8 tc;
	xg_u32 tcss[13];
	xg_u32 pica[13];
};

struct xg_extdp_ctx {
	xg_u8 active;
	xg_u8 tc;			/* 0..3 (TC1..TC4) */
	xg_u8 tc_mode;			/* XGD_MODE_* */
	xg_u8 owned_lane_mask;		/* 0x1 (2L pin D) or 0x3 (4L/TBT) */
	xg_u8 max_tc_lanes;
	xg_u8 pin_assign;
	xg_u8 lane_reversal;
	xg_u8 we_enabled_pwb;
	xg_u8 we_enabled_aux;
	xg_u8 we_enabled_dbuf23;
	xg_u32 done;			/* XGD_D_* */
	int last_err;
	xg_u32 cr_ok, eq_ok;
	xg_u8 dpcd[16];
	xg_u8 dpcd_raw[16];
	xg_u8 dpcd_ext[16];
	xg_u8 dpcd_ext_present;
	xg_u8 ssc_enabled;
	xg_u8 vblank_vactive;
	xg_u8 bpc_used, msa_sync_used, ctx_lat_used, pa_parity_used;
	xg_u8 tp_order_used, port_sel_used, no_enh_used, ign_msa_used, tu_used, no_d3_used;
	xg_u8 pipe_idx;			/* 1 = Pipe B (default), 2 = Pipe C */
	xg_u8 no_plane_used, dbox_pa_used, wm0_only_used, plane_pa_used;
	xg_u8 idle_done_ok;
	xg_u32 tp_stat_idle;
	xg_u8 dpcd_dsc_cap, dpcd_fec_cap, dpcd_dsc_pre, dpcd_fec_pre;
	xg_u32 pre_vrr_vmax, pre_vrr_vmin, pre_vrr_flip, pre_trans_push;
	int eqp_override;
	xg_u8 lttpr_caps[6];
	xg_u8 lttpr_count;
	xg_u8 lttpr_nt;
	xg_u8 eq_pat_used;
	xg_u8 edid[256];
	xg_u32 edid_len;
	struct xg_extdp_modes modes;
	xg_u32 mode_idx;
	struct xg_extdp_timing active_mode;
	xg_u32 link_rate_khz;		/* 162000/270000/540000/810000 */
	xg_u8 lanes;			/* 1, 2, or 4 */
	xg_u8 train_byte[4];
	xg_u8 lttpr_train_byte[4];
	xg_u8 audio_enabled, audio_sads, audio_spk_alloc, eld_len;
	xg_u8 eld[84];
	xg_u32 surf_ggtt;
	xg_u32 buf_capacity;
	xg_u32 pitch;
	xg_u32 cdclk_khz;
	xg_u32 frm_start, frm_after;
	xg_u32 pipe_a_saved_buf_cfg;
	xg_u32 pipe_a_saved_mbus;
	xg_u32 ddb_start, ddb_end;
	struct xg_extdp_diag post_diag;
};

/* ---------- Tiny freestanding helpers ---------- */

static inline void xgd_zero(void *dst, unsigned long n)
{
	xg_u8 *p = (xg_u8 *)dst;
	while (n--)
		*p++ = 0;
}

static inline void xgd_copy(void *dst, const void *src, unsigned long n)
{
	xg_u8 *d = (xg_u8 *)dst;
	const xg_u8 *s = (const xg_u8 *)src;
	while (n--)
		*d++ = *s++;
}

static inline xg_u16 xgd_le16(const xg_u8 *p)
{
	return (xg_u16)((xg_u16)p[0] | ((xg_u16)p[1] << 8));
}

static inline xg_u32 xgd_le32(const xg_u8 *p)
{
	return (xg_u32)p[0] | ((xg_u32)p[1] << 8) | ((xg_u32)p[2] << 16) | ((xg_u32)p[3] << 24);
}

static inline xg_u32 xgd_hweight16(xg_u16 x)
{
	xg_u32 c = 0;
	while (x) {
		c += x & 1u;
		x >>= 1;
	}
	return c;
}

static inline xg_u32 xgd_rd(const struct xg_extdp_ops *o, xg_u32 off)
{
	return o->rd(o->ctx, off);
}

static inline void xgd_wr(const struct xg_extdp_ops *o, xg_u32 off, xg_u32 val)
{
	o->wr(o->ctx, off, val);
}

static inline void xgd_rmw(const struct xg_extdp_ops *o, xg_u32 off, xg_u32 clr, xg_u32 set)
{
	xgd_wr(o, off, (xgd_rd(o, off) & ~clr) | set);
}

static inline int xgd_wait_mask(const struct xg_extdp_ops *o, xg_u32 off,
				xg_u32 mask, xg_u32 want, xg_u32 timeout_us)
{
	xg_u32 elapsed = 0;
	xg_u32 step = (timeout_us >= 10000u) ? 100u : 10u;

	for (;;) {
		if ((xgd_rd(o, off) & mask) == want)
			return 0;
		if (elapsed >= timeout_us)
			return -1;
		if (step >= 1000u && o->sleep_ms)
			o->sleep_ms(o->ctx, step / 1000u);
		else if (o->delay_us)
			o->delay_us(o->ctx, step);
		elapsed += step;
		if (elapsed >= 2000u && step < 1000u)
			step = 1000u;
	}
}

static inline int xgd_pcode_tccold(const struct xg_extdp_ops *o, int block)
{
	xg_u32 tries;

	if (!o->pcode)
		return 0;
	for (tries = 0; tries < 3; tries++) {
		xg_u32 d0 = block ? 0u : 1u;
		xg_u32 d1 = 0u;
		int rc = o->pcode(o->ctx, XGD_PCODE_TCCOLD, &d0, &d1);
		if (rc == 0 && !(block && (d0 & 1u)))
			return 0;
		if (o->sleep_ms)
			o->sleep_ms(o->ctx, 1u);
		else if (o->delay_us)
			o->delay_us(o->ctx, 1000u);
	}
	return -1;
}

/* ---------- Exact MIT C20 DP 1.4 PLL & signal tables (drm-kmod intel_cx0_phy.c / intel_ddi_buf_trans.c) ---------- */

struct xg_c20_dp_state {
	xg_u32 clock;
	xg_u16 tx[3];
	xg_u16 cmn[4];
	xg_u16 mpllb[11];
};

static const struct xg_c20_dp_state xgd_c20_dp_tables[4] = {
	{ 162000u, { 0xbe88u, 0x5800u, 0x0000u }, { 0x0500u, 0x0005u, 0x0000u, 0x0000u },
	  { 0x50a8u, 0x2120u, 0xcd9au, 0xbfc1u, 0x5ab8u, 0x4c34u, 0x2000u, 0x0001u, 0x6000u, 0x0000u, 0x0000u } },
	{ 270000u, { 0xbe88u, 0x4800u, 0x0000u }, { 0x0500u, 0x0005u, 0x0000u, 0x0000u },
	  { 0x308cu, 0x2110u, 0xcc9cu, 0xbfc1u, 0x4b9au, 0x3f81u, 0x2000u, 0x0001u, 0x5000u, 0x0000u, 0x0000u } },
	{ 540000u, { 0xbe88u, 0x4800u, 0x0000u }, { 0x0500u, 0x0005u, 0x0000u, 0x0000u },
	  { 0x108cu, 0x2108u, 0xcc9cu, 0xbfc1u, 0x4b9au, 0x3f81u, 0x2000u, 0x0001u, 0x5000u, 0x0000u, 0x0000u } },
	{ 810000u, { 0xbe88u, 0x4800u, 0x0000u }, { 0x0500u, 0x0005u, 0x0000u, 0x0000u },
	  { 0x10d2u, 0x2108u, 0x8d98u, 0xbfc1u, 0x7166u, 0x5f42u, 0x2000u, 0x0001u, 0x7800u, 0x0000u, 0x0000u } },
};

struct xg_c20_trans {
	xg_u8 vswing;
	xg_u8 pre;
	xg_u8 post;
};

/* mtl_c20_trans_dp14 */
static const struct xg_c20_trans xgd_c20_trans_dp14[10] = {
	{ 20u, 0u,  0u },
	{ 24u, 0u,  4u },
	{ 30u, 0u,  9u },
	{ 34u, 0u, 14u },
	{ 29u, 0u,  0u },
	{ 34u, 0u,  5u },
	{ 38u, 0u, 10u },
	{ 36u, 0u,  0u },
	{ 40u, 0u,  6u },
	{ 48u, 0u,  0u },
};

static inline const struct xg_c20_dp_state *xgd_c20_find_rate(xg_u32 rate_khz)
{
	int i;
	for (i = 0; i < 4; i++)
		if (xgd_c20_dp_tables[i].clock == rate_khz)
			return &xgd_c20_dp_tables[i];
	return 0;
}

static inline xg_u32 xgd_c20_dp_rate_code(xg_u32 rate_khz)
{
	switch (rate_khz) {
	case 162000u: return 0u;
	case 270000u: return 1u;
	case 540000u: return 2u;
	case 810000u: return 3u;
	default: return 0u;
	}
}

static inline xg_u32 xgd_mtl_port_width(xg_u32 lanes)
{
	switch (lanes) {
	case 1u: return 0u;
	case 2u: return 1u;
	case 3u: return 4u;
	case 4u: return 3u;
	default: return 3u;
	}
}

/* ---------- CDCLK & Latency read-only helpers ---------- */

static inline xg_u32 xgd_decode_cdclk_khz(const struct xg_extdp_ops *o)
{
	xg_u32 dssm = xgd_rd(o, XGD_DSSM);
	xg_u32 ref = 38400u;
	xg_u32 pll_en = xgd_rd(o, XGD_CDCLK_PLL_ENABLE);
	xg_u32 cdctl = xgd_rd(o, XGD_CDCLK_CTL);
	xg_u32 squash = xgd_rd(o, XGD_CDCLK_SQUASH_CTL);
	xg_u32 vco, div, ratio;

	switch ((dssm >> 29) & 7u) {
	case 0u: ref = 24000u; break;
	case 1u: ref = 19200u; break;
	case 2u: ref = 38400u; break;
	default: ref = 38400u; break;
	}
	if ((pll_en & (XGD_CDCLK_PLL_EN_BIT | XGD_CDCLK_PLL_LOCK)) !=
	    (XGD_CDCLK_PLL_EN_BIT | XGD_CDCLK_PLL_LOCK))
		return ref / 2u;
	ratio = pll_en & 0xFFu;
	if (ratio == 0u)
		return ref / 2u;
	vco = ratio * ref;
	switch ((cdctl >> 22) & 3u) {
	case 0u: div = 2u; break;
	case 1u: div = 3u; break;
	case 2u: div = 4u; break;
	default: div = 8u; break;
	}
	if (squash & XGD_CDCLK_SQUASH_EN) {
		xg_u32 sz = ((squash >> 24) & 0xFu) + 1u;
		xg_u16 wave = (xg_u16)((squash & 0xFFFFu) >> (16u - sz));
		xg_u32 ones = xgd_hweight16(wave);
		if (ones > 0u)
			return (xg_u32)(((xg_u64)ones * vco + ((xg_u64)sz * div) / 2u) / ((xg_u64)sz * div));
	}
	return vco / div;
}

static inline void xgd_read_mtl_latencies(const struct xg_extdp_ops *o, xg_u16 wm[XGD_WM_LEVELS])
{
	xg_u32 r0 = xgd_rd(o, XGD_MTL_LAT_LP0_LP1);
	xg_u32 r1 = xgd_rd(o, XGD_MTL_LAT_LP2_LP3);
	xg_u32 r2 = xgd_rd(o, XGD_MTL_LAT_LP4_LP5);
	int i, n = XGD_WM_LEVELS;

	wm[0] = (xg_u16)(r0 & 0x1FFFu);
	wm[1] = (xg_u16)((r0 >> 16) & 0x1FFFu);
	wm[2] = (xg_u16)(r1 & 0x1FFFu);
	wm[3] = (xg_u16)((r1 >> 16) & 0x1FFFu);
	wm[4] = (xg_u16)(r2 & 0x1FFFu);
	wm[5] = (xg_u16)((r2 >> 16) & 0x1FFFu);

	for (i = 1; i < n; i++) {
		if (wm[i] == 0u) {
			int j;
			for (j = i + 1; j < n; j++)
				wm[j] = 0u;
			n = i;
			break;
		}
	}
	if (wm[0] == 0u) {
		for (i = 0; i < n; i++)
			wm[i] = (xg_u16)(wm[i] + 6u);
	}
}

/* ---------- Bounds-checked VBT BDB block 2 parser (read-only) ---------- */

static inline int xgd_dvo_port_to_tc(xg_u8 dvo_port)
{
	switch (dvo_port) {
	case 13u: /* DVO_PORT_DPF */
	case 14u: /* DVO_PORT_HDMIF */
		return 0; /* TC1 */
	case 15u: /* DVO_PORT_DPG */
	case 16u: /* DVO_PORT_HDMIG */
		return 1; /* TC2 */
	case 17u: /* DVO_PORT_DPH */
	case 18u: /* DVO_PORT_HDMIH */
		return 2; /* TC3 */
	case 19u: /* DVO_PORT_DPI */
	case 20u: /* DVO_PORT_HDMII */
		return 3; /* TC4 */
	default:
		return -1;
	}
}

static inline void xgd_parse_vbt_devs(const xg_u8 *vbt, xg_u32 size, struct xg_extdp_probe_report *rep)
{
	static const char sig[16] = "BIOS_DATA_BLOCK";
	xg_u32 bdb, off, len, p = 0, i;
	xg_u16 hsize, bsize;

	rep->vbt_ok = 0;
	rep->vbt_ver = 0;
	rep->bdb_ver = 0;
	rep->vbt_dev_count = 0;
	if (!vbt || size < 48u)
		return;
	if (vbt[0] != '$' || vbt[1] != 'V' || vbt[2] != 'B' || vbt[3] != 'T')
		return;
	bdb = xgd_le32(vbt + 28);
	if (bdb > size || size - bdb < 22u)
		return;
	for (i = 0; i < 15u; i++)
		if (vbt[bdb + i] != (xg_u8)sig[i])
			return;
	rep->vbt_ver = xgd_le16(vbt + 20);
	rep->bdb_ver = xgd_le16(vbt + bdb + 16);
	hsize = xgd_le16(vbt + bdb + 18);
	bsize = xgd_le16(vbt + bdb + 20);
	if (hsize < 22u || bdb + hsize > size)
		return;
	if (bsize > size - bdb)
		bsize = (xg_u16)(size - bdb);
	if (bsize < hsize)
		return;
	off = bdb + hsize;
	len = (xg_u32)(bsize - hsize);
	if (len > size - off)
		len = size - off;
	rep->vbt_ok = 1;

	while (len - p >= 3u) {
		xg_u8 bid = vbt[off + p];
		xg_u16 bs = xgd_le16(vbt + off + p + 1u);
		if (bs > len - p - 3u)
			break;
		if (bid == 2u && bs >= 5u) {
			const xg_u8 *b = vbt + off + p + 3u;
			xg_u8 dsz = b[4];
			xg_u32 pos = 5u;
			if (dsz < 33u)
				break;
			while (pos + dsz <= bs && rep->vbt_dev_count < XGD_MAX_VBT_DEVS) {
				const xg_u8 *c = b + pos;
				xg_u16 dtype = xgd_le16(c + 2);
				pos += dsz;
				if (dtype == 0u)
					continue;
				{
					struct xg_extdp_vbt_dev *d = &rep->vbt_devs[rep->vbt_dev_count++];
					d->handle = xgd_le16(c);
					d->device_type = dtype;
					d->dvo_port = c[16];
					d->hdmi_support = (dsz >= 25u) ? (xg_u8)(c[24] & 1u) : 0u;
					d->dp_support = (dsz >= 25u) ? (xg_u8)((c[24] >> 1) & 1u) : 0u;
					d->aux_channel = (dsz >= 26u) ? c[25] : 0u;
					d->is_type_c = (dsz >= 34u) ? (xg_u8)(c[33] & 1u) : 0u;
					d->is_tbt = (dsz >= 34u) ? (xg_u8)((c[33] >> 1) & 1u) : 0u;
					d->lttpr_non_transparent = (xg_u8)((c[10] >> 4) & 1u);
					d->flags_c23 = (dsz >= 24u) ? c[23] : 0u;
					d->lane_reversal = (dsz >= 24u) ? (xg_u8)((c[23] >> 1) & 1u) : 0u;
				}
			}
			break;
		}
		p += 3u + bs;
	}
}

/* ---------- Stage 0: strictly read-only probe ---------- */

static inline xg_u8 xgd_pin_to_max_lanes(xg_u8 pin)
{
	switch (pin) {
	case XGD_PIN_ASSIGN_D: return 2u;
	case XGD_PIN_ASSIGN_C:
	case XGD_PIN_ASSIGN_E: return 4u;
	default: return 0u;
	}
}

static inline void xgd_probe_ro(const struct xg_extdp_ops *o,
				const xg_u8 *vbt, xg_u32 vbt_len,
				struct xg_extdp_probe_report *rep)
{
	xg_u32 tc, legacy_mask = 0u, vi;

	xgd_zero(rep, sizeof(*rep));
	rep->pica_isr = xgd_rd(o, XGD_PICA_ISR);
	rep->sde_isr = xgd_rd(o, XGD_SDEISR);
	rep->pwr_well_ctl2 = xgd_rd(o, XGD_PWR_WELL_CTL2);
	rep->cdclk_ctl = xgd_rd(o, XGD_CDCLK_CTL);
	rep->cdclk_squash_ctl = xgd_rd(o, XGD_CDCLK_SQUASH_CTL);
	rep->cdclk_pll_enable = xgd_rd(o, XGD_CDCLK_PLL_ENABLE);
	rep->cdclk_khz = xgd_decode_cdclk_khz(o);
	rep->mbus_ctl = xgd_rd(o, XGD_MBUS_CTL);
	rep->mbus_joined = (rep->mbus_ctl & XGD_MBUS_JOIN) ? 1u : 0u;
	rep->dbuf_ctl[0] = xgd_rd(o, XGD_DBUF_CTL_S0);
	rep->dbuf_ctl[1] = xgd_rd(o, XGD_DBUF_CTL_S1);
	rep->dbuf_ctl[2] = xgd_rd(o, XGD_DBUF_CTL_S2);
	rep->dbuf_ctl[3] = xgd_rd(o, XGD_DBUF_CTL_S3);
	rep->pipe_a_conf = xgd_rd(o, XGD_TRANS_CONF_A);
	rep->pipe_a_size = xgd_rd(o, XGD_PLANE_SIZE_1_A);
	rep->pipe_a_buf_cfg = xgd_rd(o, XGD_PLANE_BUF_CFG_1_A);
	xgd_read_mtl_latencies(o, rep->latency);
	xgd_parse_vbt_devs(vbt, vbt_len, rep);
	for (vi = 0; vi < rep->vbt_dev_count; vi++) {
		const struct xg_extdp_vbt_dev *d = &rep->vbt_devs[vi];
		int ti = xgd_dvo_port_to_tc(d->dvo_port);
		if (ti >= 0 && ti < (int)XGD_MAX_TC_PORTS && !d->is_type_c && !d->is_tbt)
			legacy_mask |= (1u << (xg_u32)ti);
	}

	for (tc = 0; tc < XGD_MAX_TC_PORTS; tc++) {
		xg_u32 fia = tc / 2u;
		xg_u32 fia_idx = tc % 2u;
		struct xg_extdp_port_probe *p = &rep->tc[tc];

		p->pica_dpalt = (rep->pica_isr & XGD_BIT(16u + tc)) ? 1u : 0u;
		p->pica_tbt = (rep->pica_isr & XGD_BIT(tc)) ? 1u : 0u;
		p->sde_legacy = (rep->sde_isr & XGD_BIT(24u + tc)) ? 1u : 0u;
		p->tcss_status = xgd_rd(o, XGD_TCSS_DDI_STATUS(tc));
		p->dflex_pa1 = xgd_rd(o, XGD_DFLEXPA1(fia));
		p->dflex_dppms = xgd_rd(o, XGD_DFLEXDPPMS(fia));
		p->dflex_dpsp = xgd_rd(o, XGD_DFLEXDPSP(fia));
		p->port_buf_ctl1 = xgd_rd(o, XGD_PORT_BUF_CTL1(tc));
		p->ddi_buf_ctl = xgd_rd(o, XGD_DDI_BUF_CTL(tc));
		p->aux_ctl = xgd_rd(o, XGD_AUX_CTL(tc));

		if (p->dflex_pa1 != 0xFFFFFFFFu) {
			p->pin_assign = (xg_u8)((p->dflex_pa1 >> (4u * fia_idx)) & 0xFu);
			p->max_lanes = xgd_pin_to_max_lanes(p->pin_assign);
		}
		if (p->pin_assign == 0u && p->tcss_status != 0xFFFFFFFFu) {
			p->pin_assign = (xg_u8)((p->tcss_status >> 25) & 0xFu);
			p->max_lanes = xgd_pin_to_max_lanes(p->pin_assign);
		}
		if (p->pica_dpalt)
			p->mode = XGD_MODE_DP_ALT;
		else if (p->pica_tbt)
			p->mode = XGD_MODE_TBT_ALT;
		else if ((legacy_mask & (1u << tc)) && p->sde_legacy)
			p->mode = XGD_MODE_LEGACY;
		else
			p->mode = XGD_MODE_NONE;
	}
}

static inline int xgd_port_alive(const struct xg_extdp_ops *o, xg_u32 tc, xg_u8 tc_mode)
{
	if (tc_mode == XGD_MODE_LEGACY) {
		xg_u32 sde = xgd_rd(o, XGD_SDEISR);
		return (sde != 0xFFFFFFFFu && (sde & XGD_BIT(24u + tc))) ? 1 : 0;
	}
	{
		xg_u32 pica = xgd_rd(o, XGD_PICA_ISR);
		if (pica == 0xFFFFFFFFu)
			return 0;
		if (tc_mode == XGD_MODE_TBT_ALT)
			return (pica & XGD_BIT(tc)) ? 1 : 0;
		return (pica & XGD_BIT(16u + tc)) ? 1 : 0;
	}
}

/* ---------- AUX / DPCD / EDID (TC port, Display 14) ---------- */

static inline int xgd_aux_power(const struct xg_extdp_ops *o, xg_u32 tc, int on)
{
	xg_u32 reg = XGD_AUX_CTL(tc);
	xg_u32 val = xgd_rd(o, reg);
	if (val == 0xFFFFFFFFu)
		return -1;
	if (on) {
		xgd_wr(o, reg, (val & ~XGD_AUX_SEND_BUSY) | XGD_AUX_POWER_REQ);
		/* Per xelpdp_aux_power_well_enable: fixed wait >= 600 us */
		if (o->delay_us)
			o->delay_us(o->ctx, 800u);
		return 0;
	}
	xgd_wr(o, reg, val & ~(XGD_AUX_SEND_BUSY | XGD_AUX_POWER_REQ));
	if (o->delay_us)
		o->delay_us(o->ctx, 30u);
	return 0;
}

static inline int xgd_aux_xfer(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
			       const xg_u8 *tx, int txn, xg_u8 *rx, int rxmax)
{
	xg_u32 ctl_reg = XGD_AUX_CTL(tc);
	xg_u32 send = XGD_AUX_SEND_BUSY | XGD_AUX_DONE | XGD_AUX_TIMEOUT_ERR |
		      XGD_AUX_TIMEOUT_MAX | XGD_AUX_RECV_ERR |
		      ((xg_u32)txn << 20) | XGD_AUX_POWER_REQ |
		      (tbt_io ? XGD_AUX_TBT_IO : 0u) |
		      ((18u - 1u) << 5) | (32u - 1u);
	int tries, i, j, n;
	xg_u32 st = 0;

	if (txn < 1 || txn > 20)
		return -1;
	for (i = 0; i < 5 && (xgd_rd(o, ctl_reg) & XGD_AUX_SEND_BUSY); i++) {
		if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
		else if (o->delay_us) o->delay_us(o->ctx, 1000u);
	}
	if (xgd_rd(o, ctl_reg) & XGD_AUX_SEND_BUSY)
		return -1;

	for (tries = 0; tries < 5; tries++) {
		for (i = 0; i < txn; i += 4) {
			xg_u32 v = 0;
			for (j = 0; j < 4 && i + j < txn; j++)
				v |= (xg_u32)tx[i + j] << (24 - 8 * j);
			xgd_wr(o, XGD_AUX_DATA(tc, i / 4), v);
		}
		xgd_wr(o, ctl_reg, send);
		for (i = 0; i < 400; i++) {
			st = xgd_rd(o, ctl_reg);
			if (!(st & XGD_AUX_SEND_BUSY))
				break;
			if (o->delay_us) o->delay_us(o->ctx, 50u);
		}
		xgd_wr(o, ctl_reg, st | XGD_AUX_DONE | XGD_AUX_TIMEOUT_ERR | XGD_AUX_RECV_ERR);
		if (st & XGD_AUX_SEND_BUSY)
			return -1;
		if (st & XGD_AUX_TIMEOUT_ERR)
			continue;
		if (st & XGD_AUX_RECV_ERR) {
			if (o->delay_us) o->delay_us(o->ctx, 500u);
			continue;
		}
		if (!(st & XGD_AUX_DONE))
			continue;
		n = (int)((st >> 20) & 0x1Fu);
		if (n <= 0 || n > 20)
			return -1;
		if (n > rxmax)
			n = rxmax;
		for (i = 0; i < n; i += 4) {
			xg_u32 v = xgd_rd(o, XGD_AUX_DATA(tc, i / 4));
			for (j = 0; j < 4 && i + j < n; j++)
				rx[i + j] = (xg_u8)(v >> (24 - 8 * j));
		}
		return n;
	}
	return -1;
}

static inline int xgd_dpcd_xfer(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
				int wr, xg_u32 addr, xg_u8 *buf, int n)
{
	xg_u8 tx[20], rx[20];
	int k, i, got, reply;

	if (n < 1 || n > 16)
		return -1;
	tx[0] = (xg_u8)((wr ? 0x80u : 0x90u) | ((addr >> 16) & 0xFu));
	tx[1] = (xg_u8)(addr >> 8);
	tx[2] = (xg_u8)addr;
	tx[3] = (xg_u8)(n - 1);
	if (wr)
		for (i = 0; i < n; i++)
			tx[4 + i] = buf[i];
	for (k = 0; k < 8; k++) {
		got = xgd_aux_xfer(o, tc, tbt_io, tx, wr ? (4 + n) : 4, rx, (int)sizeof(rx));
		if (got < 0)
			return -1;
		reply = rx[0] >> 4;
		if (reply == 2) {
			if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
			else if (o->delay_us) o->delay_us(o->ctx, 1000u);
			continue;
		}
		if (reply != 0)
			return -1;
		if (wr)
			return n;
		if (got - 1 < n)
			return -1;
		for (i = 0; i < n; i++)
			buf[i] = rx[1 + i];
		return n;
	}
	return -1;
}

static inline int xgd_dpcd_rd(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
			      xg_u32 addr, xg_u8 *buf, int n)
{
	return xgd_dpcd_xfer(o, tc, tbt_io, 0, addr, buf, n);
}

static inline int xgd_dpcd_wr(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
			      xg_u32 addr, const xg_u8 *buf, int n)
{
	xg_u8 tmp[16];
	if (n < 1 || n > 16)
		return -1;
	xgd_copy(tmp, buf, (unsigned long)n);
	return xgd_dpcd_xfer(o, tc, tbt_io, 1, addr, tmp, n);
}

static inline int xgd_dpcd_wr1(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
			       xg_u32 addr, xg_u8 val)
{
	return xgd_dpcd_wr(o, tc, tbt_io, addr, &val, 1);
}

static inline int xgd_i2c_aux(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
			      xg_u8 req, const xg_u8 *data, int nd, xg_u8 *rx, int nrx)
{
	xg_u8 tx[20];
	int ntx = 3, i, t;

	tx[0] = (xg_u8)(req << 4);
	tx[1] = 0u;
	tx[2] = 0x50u;
	if (nd > 0 || nrx > 1) {
		tx[3] = (xg_u8)(nd > 0 ? (nd - 1) : (nrx - 2));
		ntx = 4;
	}
	for (i = 0; i < nd; i++)
		tx[ntx++] = data[i];
	for (t = 0; t < 7; t++) {
		int n = xgd_aux_xfer(o, tc, tbt_io, tx, ntx, rx, nrx);
		if (n >= 1 && (rx[0] & 0xF0u) == 0u)
			return n;
		if (n >= 1 && ((rx[0] >> 4) == 2u)) {
			if (o->delay_us) o->delay_us(o->ctx, 500u);
			continue;
		}
		if (o->delay_us) o->delay_us(o->ctx, 500u);
	}
	return -1;
}

static inline int xgd_edid_read(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
				xg_u8 edid[256], xg_u32 *len_out)
{
	xg_u8 off = 0u, rx[20];
	xg_u32 want = 128u, pos;

	xgd_zero(edid, 256u);
	if (xgd_i2c_aux(o, tc, tbt_io, 0x4u, &off, 1, rx, 1) < 1)
		return -1;
	for (pos = 0; pos < want; pos += 16u) {
		if (xgd_i2c_aux(o, tc, tbt_io, 0x5u, 0, 0, rx, 17) != 17)
			return -1;
		xgd_copy(edid + pos, rx + 1, 16u);
		if (pos == 112u && edid[126] != 0u)
			want = 256u;
	}
	(void)xgd_i2c_aux(o, tc, tbt_io, 0x1u, 0, 0, rx, 1);
	*len_out = want;
	return 0;
}

/* ---------- General I2C-over-DP-AUX (DDC/CI & IOI2CRequest) ---------- */

#define XGD_I2C_MAX_BYTES		128u
#define XGD_I2C_NONE			0u
#define XGD_I2C_SIMPLE			1u
#define XGD_I2C_DDCCI_REPLY		2u
#define XGD_I2C_COMBINED		3u
#define XGD_I2C_USE_SUBADDR		2u

static inline void xgd_i2c_wait_us(const struct xg_extdp_ops *o, xg_u32 us)
{
	if (!us)
		return;
	if (us >= 1000u && o->sleep_ms) {
		o->sleep_ms(o->ctx, us / 1000u);
		us %= 1000u;
	}
	if (us && o->delay_us)
		o->delay_us(o->ctx, us);
}

/* Returns bytes transferred (>=0), -2 on AUX/I2C NACK, -1 on timeout/error. */
static inline int xgd_i2c_aux_msg(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
				  xg_u8 addr7, int is_read, int mot, xg_u8 *buf, int len)
{
	xg_u8 tx[20], rx[20];
	int ntx = 3, i, t, errs = 0;

	if (len < 0 || len > 16)
		return -1;
	tx[0] = (xg_u8)((mot ? 0x40u : 0x00u) | (is_read ? 0x10u : 0x00u));
	tx[1] = 0u;
	tx[2] = (xg_u8)(addr7 & 0x7Fu);
	if (len > 0) {
		tx[3] = (xg_u8)(len - 1);
		ntx = 4;
		if (!is_read) {
			for (i = 0; i < len; i++)
				tx[ntx++] = buf[i];
		}
	}
	for (t = 0; t < 24; t++) {
		int n = xgd_aux_xfer(o, tc, tbt_io, tx, ntx, rx,
				     is_read ? (len + 1) : 2);
		if (n >= 1) {
			xg_u8 rep = (xg_u8)(rx[0] >> 4);
			if (rep == 0u) {
				if (len == 0)
					return 0;
				if (!is_read) {
					if (n >= 2) {
						int acked = (int)rx[1];
						return (acked <= len) ? acked : len;
					}
					return len;
				}
				if (n < 2) {
					if (++errs >= 3)
						return -1;
					xgd_i2c_wait_us(o, 500u);
					continue;
				}
				{
					int got = n - 1;
					if (got > len)
						got = len;
					xgd_copy(buf, rx + 1, (unsigned long)got);
					return got;
				}
			}
			if (rep == 2u || rep == 8u) {
				/* AUX_DEFER (2) or I2C_DEFER (8) */
				xgd_i2c_wait_us(o, 1000u);
				continue;
			}
			if (rep == 1u || rep == 4u)
				return -2; /* AUX_NACK (1) or I2C_NACK (4) */
		}
		if (++errs >= 3)
			return -1;
		xgd_i2c_wait_us(o, 500u);
	}
	return -1;
}

static inline int xgd_i2c_aux_xfer(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
				   xg_u32 send_tx, xg_u32 send_addr, xg_u8 send_sub, int has_sub,
				   const xg_u8 *send_buf, xg_u32 send_len,
				   xg_u32 reply_tx, xg_u32 reply_addr,
				   xg_u8 *reply_buf, xg_u32 reply_max,
				   xg_u32 min_delay_us,
				   xg_u32 *send_done, xg_u32 *reply_done)
{
	int rc = 0;
	int need_stop = 0;
	xg_u8 stop_addr7 = 0u;

	if (send_done) *send_done = 0u;
	if (reply_done) *reply_done = 0u;
	if (send_len > XGD_I2C_MAX_BYTES || reply_max > XGD_I2C_MAX_BYTES)
		return -1;
	if (send_tx != XGD_I2C_NONE && send_len > 0u && !send_buf)
		return -1;
	if (reply_tx != XGD_I2C_NONE && reply_max > 0u && !reply_buf)
		return -1;

	if (send_tx != XGD_I2C_NONE) {
		xg_u8 a7 = (xg_u8)((send_addr >> 1) & 0x7Fu);
		int keep_open = (reply_tx != XGD_I2C_NONE && min_delay_us == 0u);
		stop_addr7 = a7;

		if (has_sub) {
			xg_u8 sb = send_sub;
			int mot = (send_len > 0u || keep_open) ? 1 : 0;
			int r = xgd_i2c_aux_msg(o, tc, tbt_io, a7, 0, mot, &sb, 1);
			need_stop = mot;
			if (r < 1) {
				rc = (r == -2) ? -2 : -1;
				goto out_stop;
			}
		}
		if (send_len == 0u && !has_sub) {
			int mot = keep_open ? 1 : 0;
			int r = xgd_i2c_aux_msg(o, tc, tbt_io, a7, 0, mot, 0, 0);
			need_stop = mot;
			if (r < 0) {
				rc = r;
				goto out_stop;
			}
		} else {
			xg_u32 pos = 0u;
			int stuck = 0;
			while (pos < send_len) {
				xg_u32 chunk = send_len - pos;
				xg_u8 tmp[16];
				int mot, r;
				if (chunk > 16u)
					chunk = 16u;
				mot = (pos + chunk < send_len || keep_open) ? 1 : 0;
				xgd_copy(tmp, send_buf + pos, (unsigned long)chunk);
				r = xgd_i2c_aux_msg(o, tc, tbt_io, a7, 0, mot, tmp, (int)chunk);
				need_stop = mot;
				if (r < 0) {
					rc = r;
					goto out_stop;
				}
				if (r == 0) {
					if (++stuck >= 8) {
						rc = -1;
						goto out_stop;
					}
					xgd_i2c_wait_us(o, 1000u);
					continue;
				}
				stuck = 0;
				pos += (xg_u32)r;
				if (send_done)
					*send_done = pos;
				/* Partial ACK before the last byte keeps MOT open */
				if ((xg_u32)r < chunk && pos < send_len)
					need_stop = 1;
			}
		}
		if (!keep_open)
			need_stop = 0;
	}

	if (reply_tx != XGD_I2C_NONE && reply_max > 0u) {
		xg_u8 a7 = (xg_u8)((reply_addr >> 1) & 0x7Fu);
		xg_u32 target = reply_max;
		xg_u32 pos = 0u;
		int stuck = 0;

		if (min_delay_us > 0u) {
			if (min_delay_us > 200000u)
				min_delay_us = 200000u;
			xgd_i2c_wait_us(o, min_delay_us);
		}
		stop_addr7 = a7;

		if (reply_tx == XGD_I2C_DDCCI_REPLY && reply_max >= 2u) {
			int mot = (reply_max > 2u) ? 1 : 0;
			int r = xgd_i2c_aux_msg(o, tc, tbt_io, a7, 1, mot, reply_buf, 2);
			need_stop = mot;
			if (r < 0) {
				rc = r;
				goto out_stop;
			}
			pos = (xg_u32)r;
			if (reply_done)
				*reply_done = pos;
			if (pos >= 2u) {
				xg_u32 plen = (xg_u32)(reply_buf[1] & 0x7Fu) + 3u;
				if (plen < 2u)
					plen = 2u;
				if (plen < target)
					target = plen;
			} else {
				rc = -1;
				goto out_stop;
			}
			if (pos >= target && need_stop) {
				(void)xgd_i2c_aux_msg(o, tc, tbt_io, a7, 0, 0, 0, 0);
				need_stop = 0;
			}
		}

		while (pos < target) {
			xg_u32 chunk = target - pos;
			int mot, r;
			if (chunk > 16u)
				chunk = 16u;
			mot = (pos + chunk < target) ? 1 : 0;
			r = xgd_i2c_aux_msg(o, tc, tbt_io, a7, 1, mot, reply_buf + pos, (int)chunk);
			need_stop = mot;
			if (r < 0) {
				rc = r;
				goto out_stop;
			}
			if (r == 0) {
				if (++stuck >= 8) {
					rc = -1;
					goto out_stop;
				}
				xgd_i2c_wait_us(o, 1000u);
				continue;
			}
			stuck = 0;
			pos += (xg_u32)r;
			if (reply_done)
				*reply_done = pos;
		}
		need_stop = 0;
	}

out_stop:
	if (need_stop)
		(void)xgd_i2c_aux_msg(o, tc, tbt_io, stop_addr7, 0, 0, 0, 0);
	return rc;
}

static inline int xgd_ddc_get_vcp(const struct xg_extdp_ops *o, xg_u32 tc, int tbt_io,
				  xg_u8 vcp, xg_u16 *cur_out, xg_u16 *max_out)
{
	xg_u8 cmd[5], rx[16];
	xg_u32 sd = 0u, rd = 0u;
	int rc;

	cmd[0] = 0x51u;
	cmd[1] = 0x82u;
	cmd[2] = 0x01u;
	cmd[3] = vcp;
	cmd[4] = (xg_u8)(0x6Eu ^ cmd[0] ^ cmd[1] ^ cmd[2] ^ cmd[3]);
	xgd_zero(rx, sizeof(rx));
	rc = xgd_i2c_aux_xfer(o, tc, tbt_io,
			      XGD_I2C_SIMPLE, 0x6Eu, 0u, 0, cmd, 5u,
			      XGD_I2C_DDCCI_REPLY, 0x6Fu, rx, 12u,
			      50000u, &sd, &rd);
	if (rc != 0)
		return rc;
	if (rd < 11u || rx[2] != 0x02u || rx[3] != 0x00u || rx[4] != vcp)
		return -1;
	if (max_out)
		*max_out = (xg_u16)(((xg_u16)rx[6] << 8) | rx[7]);
	if (cur_out)
		*cur_out = (xg_u16)(((xg_u16)rx[8] << 8) | rx[9]);
	return 0;
}

/* ---------- Display 14 HDA ELD & Pipe Audio ---------- */

static inline xg_u32 xgd_build_eld_from_edid(const xg_u8 *edid, xg_u32 edid_len,
					     const char *mon_name,
					     xg_u8 eld[84], xg_u8 *sad_cnt_out,
					     xg_u8 *spk_out, xg_u8 *eld_len_out)
{
	xg_u8 sads[45], sad_cnt = 0u, spk = 0u;
	xg_u32 mn_len = 0u, total = 0u, i;

	xgd_zero(eld, 84u);
	xgd_zero(sads, sizeof(sads));
	if (sad_cnt_out) *sad_cnt_out = 0u;
	if (spk_out) *spk_out = 0u;
	if (eld_len_out) *eld_len_out = 0u;
	if (!edid || edid_len < 256u || edid[128] != 0x02u)
		return 0u;

	{
		const xg_u8 *ext = edid + 128u;
		xg_u32 d = ext[2];
		xg_u32 pos = 4u;
		if (d > 127u)
			d = 127u;
		while (pos < d) {
			xg_u8 hdr = ext[pos];
			xg_u8 tag = (xg_u8)((hdr >> 5) & 0x7u);
			xg_u32 blen = hdr & 0x1Fu;
			if (pos + 1u + blen > d)
				break;
			if (tag == 1u) {
				xg_u32 j;
				for (j = 0u; j + 3u <= blen && sad_cnt < 15u; j += 3u) {
					sads[sad_cnt * 3u + 0u] = ext[pos + 1u + j + 0u];
					sads[sad_cnt * 3u + 1u] = ext[pos + 1u + j + 1u];
					sads[sad_cnt * 3u + 2u] = ext[pos + 1u + j + 2u];
					sad_cnt++;
				}
			} else if (tag == 4u && blen >= 1u) {
				spk = (xg_u8)(ext[pos + 1u] & 0x7Fu);
			}
			pos += 1u + blen;
		}
	}

	if (sad_cnt == 0u)
		return 0u;

	if (mon_name) {
		while (mon_name[mn_len] != '\0' && mn_len < 16u)
			mn_len++;
	}
	if (20u + mn_len + (xg_u32)sad_cnt * 3u > 84u)
		mn_len = 84u - (20u + (xg_u32)sad_cnt * 3u);
	total = (20u + mn_len + (xg_u32)sad_cnt * 3u + 3u) & ~3u;
	if (total > 84u)
		total = 84u;

	eld[0] = (xg_u8)(2u << 3); /* ELD_Ver = 2 */
	eld[2] = (xg_u8)((total - 4u) / 4u);
	eld[4] = (xg_u8)((3u << 5) | (mn_len & 0x1Fu)); /* CEA-861.3 + MNL */
	eld[5] = (xg_u8)(((xg_u32)sad_cnt << 4) | (1u << 2)); /* Conn_Type = 1 (DP) */
	eld[7] = spk;
	eld[16] = edid[8];
	eld[17] = edid[9];
	eld[18] = edid[10];
	eld[19] = edid[11];
	for (i = 0u; i < mn_len; i++)
		eld[20u + i] = (xg_u8)mon_name[i];
	xgd_copy(eld + 20u + mn_len, sads, (unsigned long)sad_cnt * 3u);

	if (sad_cnt_out) *sad_cnt_out = sad_cnt;
	if (spk_out) *spk_out = spk;
	if (eld_len_out) *eld_len_out = (xg_u8)total;
	return total;
}

static inline void xgd_audio_enable(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c)
{
	xg_u32 t = (c->pipe_idx == 2u) ? 2u : 1u;
	xg_u32 n_dw, i;

	if (c->audio_sads == 0u || c->eld_len < 20u)
		return;
	xgd_rmw(o, XGD_AUD_PIN_BUF_CTL, 0u, XGD_AUD_PIN_BUF_ENABLE);
	if (c->cdclk_khz >= 24000u) {
		xg_u32 m = 60u;
		xg_u32 n = (c->cdclk_khz * m) / 24000u;
		xgd_rmw(o, XGD_AUD_TS_CDCLK_M, XGD_AUD_TS_CDCLK_M_EN, 0u);
		xgd_wr(o, XGD_AUD_TS_CDCLK_N, n);
		xgd_wr(o, XGD_AUD_TS_CDCLK_M, m | XGD_AUD_TS_CDCLK_M_EN);
	}
	xgd_rmw(o, XGD_AUD_CONFIG_BE, 0u, XGD_HBLANK_EARLY_EN_TGL(t));
	xgd_rmw(o, XGD_HSW_AUD_PIN_ELD_CP_VLD, 0u, XGD_AUD_OUTPUT_EN(t));
	xgd_i2c_wait_us(o, 20000u);
	xgd_rmw(o, XGD_HSW_AUD_PIN_ELD_CP_VLD, XGD_AUD_ELD_VALID(t), 0u);

	xgd_rmw(o, XGD_HSW_AUD_DIP_ELD_CTRL(t), XGD_ELD_ADDR_MASK, 0u);
	n_dw = ((xg_u32)c->eld_len + 3u) / 4u;
	if (n_dw > 21u)
		n_dw = 21u;
	for (i = 0u; i < n_dw; i++) {
		xg_u32 w = (xg_u32)c->eld[i * 4u + 0u] |
			   ((xg_u32)c->eld[i * 4u + 1u] << 8) |
			   ((xg_u32)c->eld[i * 4u + 2u] << 16) |
			   ((xg_u32)c->eld[i * 4u + 3u] << 24);
		xgd_wr(o, XGD_HSW_AUD_EDID_DATA(t), w);
	}
	for (; i < 21u; i++)
		xgd_wr(o, XGD_HSW_AUD_EDID_DATA(t), 0u);
	xgd_rmw(o, XGD_HSW_AUD_DIP_ELD_CTRL(t), XGD_ELD_ADDR_MASK, 0u);

	xgd_rmw(o, XGD_HSW_AUD_CFG(t),
		XGD_AUD_CFG_N_VALUE_INDEX | XGD_AUD_CFG_HDMI_CLK_MASK |
		XGD_AUD_CFG_N_MASK | XGD_AUD_CFG_N_PROG_ENABLE,
		XGD_AUD_CFG_N_VALUE_INDEX);
	xgd_rmw(o, XGD_HSW_AUD_PIN_ELD_CP_VLD, 0u, XGD_AUD_ELD_VALID(t));

	xgd_rmw(o, XGD_HSW_AUD_CHICKENBIT, XGD_SKL_AUD_CODEC_WAKE, 0u);
	xgd_i2c_wait_us(o, 2000u);
	xgd_rmw(o, XGD_HSW_AUD_CHICKENBIT, 0u, XGD_SKL_AUD_CODEC_WAKE);
	xgd_i2c_wait_us(o, 2000u);

	c->done |= XGD_D_AUDIO;
	c->audio_enabled = 1u;
}

static inline void xgd_audio_disable(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c)
{
	xg_u32 t = (c->pipe_idx == 2u) ? 2u : 1u;

	xgd_rmw(o, XGD_HSW_AUD_CFG(t),
		XGD_AUD_CFG_N_VALUE_INDEX | XGD_AUD_CFG_N_MASK,
		XGD_AUD_CFG_N_PROG_ENABLE | XGD_AUD_CFG_N_VALUE_INDEX);
	xgd_rmw(o, XGD_HSW_AUD_PIN_ELD_CP_VLD, XGD_AUD_ELD_VALID(t), 0u);
	xgd_i2c_wait_us(o, 20000u);
	xgd_rmw(o, XGD_HSW_AUD_PIN_ELD_CP_VLD, XGD_AUD_OUTPUT_EN(t), 0u);
	c->audio_enabled = 0u;
	c->done &= ~(xg_u32)XGD_D_AUDIO;
}

static inline void xgd_audio_wake_override(const struct xg_extdp_ops *o, int enable)
{
	xgd_rmw(o, XGD_AUD_PIN_BUF_CTL, 0u, XGD_AUD_PIN_BUF_ENABLE);
	xgd_rmw(o, XGD_HSW_AUD_CHICKENBIT, XGD_SKL_AUD_CODEC_WAKE, 0u);
	xgd_i2c_wait_us(o, 2000u);
	if (enable) {
		xgd_rmw(o, XGD_HSW_AUD_CHICKENBIT, 0u, XGD_SKL_AUD_CODEC_WAKE);
		xgd_i2c_wait_us(o, 2000u);
	}
}

static inline int xgd_edid_add_dtd(const xg_u8 *d, struct xg_extdp_modes *m, int is_preferred)
{
	struct xg_extdp_timing t;
	xg_u64 tot;
	xg_u32 i;

	if ((d[0] | d[1]) == 0u)
		return 0;
	if (m->count >= XGD_MAX_MODES)
		return 0;
	xgd_zero(&t, sizeof(t));
	t.clock_khz = ((xg_u32)d[1] << 8 | d[0]) * 10u;
	t.hactive = (xg_u16)(d[2] | ((d[4] & 0xF0u) << 4));
	t.hblank  = (xg_u16)(d[3] | ((d[4] & 0x0Fu) << 8));
	t.vactive = (xg_u16)(d[5] | ((d[7] & 0xF0u) << 4));
	t.vblank  = (xg_u16)(d[6] | ((d[7] & 0x0Fu) << 8));
	t.hso = (xg_u16)(d[8] | ((d[11] & 0xC0u) << 2));
	t.hsw = (xg_u16)(d[9] | ((d[11] & 0x30u) << 4));
	t.vso = (xg_u16)(((d[10] >> 4) & 0xFu) | ((d[11] & 0x0Cu) << 2));
	t.vsw = (xg_u16)((d[10] & 0xFu) | ((d[11] & 0x03u) << 4));
	t.hpos = (xg_u8)((d[17] >> 1) & 1u);
	t.vpos = (xg_u8)((d[17] >> 2) & 1u);
	if ((d[17] & 0x80u) || !t.clock_khz || t.hactive < 640u || t.vactive < 480u ||
	    !t.hblank || !t.vblank || !t.hsw || !t.vsw)
		return 0;
	tot = (xg_u64)(t.hactive + t.hblank) * (xg_u64)(t.vactive + t.vblank);
	if (tot == 0u)
		return 0;
	t.refresh_mhz = (xg_u32)(((xg_u64)t.clock_khz * 1000000ull) / tot);
	for (i = 0; i < m->count; i++) {
		if (m->list[i].hactive == t.hactive && m->list[i].vactive == t.vactive &&
		    m->list[i].clock_khz == t.clock_khz)
			return 0;
	}
	if (is_preferred)
		m->preferred_idx = m->count;
	m->list[m->count++] = t;
	return 1;
}

static inline int xgd_parse_edid(const xg_u8 *edid, xg_u32 edid_len, struct xg_extdp_modes *m)
{
	static const xg_u8 hdr[8] = { 0u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0u };
	xg_u32 b, i;

	xgd_zero(m, sizeof(*m));
	if (!edid || edid_len < 128u)
		return -1;
	for (i = 0; i < 8u; i++)
		if (edid[i] != hdr[i])
			return -1;
	for (b = 0; b + 128u <= edid_len && b < 256u; b += 128u) {
		xg_u8 sum = 0;
		for (i = 0; i < 128u; i++)
			sum = (xg_u8)(sum + edid[b + i]);
		if (sum != 0u)
			return -1;
	}
	m->mfg_id = (xg_u16)(((xg_u16)edid[8] << 8) | edid[9]);
	m->prod_code = xgd_le16(edid + 10);
	m->mm_w = (xg_u16)((xg_u16)edid[21] * 10u);
	m->mm_h = (xg_u16)((xg_u16)edid[22] * 10u);
	for (i = 0; i < 4u; i++) {
		const xg_u8 *d = edid + 54u + 18u * i;
		if (d[0] == 0u && d[1] == 0u && d[3] == 0xFCu) {
			xg_u32 k, out = 0;
			for (k = 0; k < 13u; k++) {
				xg_u8 ch = d[5u + k];
				if (ch == '\n' || ch == 0u) break;
				m->name[out++] = (char)ch;
			}
			while (out > 0 && m->name[out - 1] == ' ')
				out--;
			m->name[out] = 0;
		} else {
			(void)xgd_edid_add_dtd(d, m, i == 0u);
		}
	}
	if (edid_len >= 256u && edid[128] == 0x02u && edid[130] >= 4u) {
		xg_u32 o;
		for (o = edid[130]; o + 18u <= 127u; o += 18u)
			(void)xgd_edid_add_dtd(edid + 128u + o, m, 0);
	}
	if (m->count == 0u)
		return -2;
	return 0;
}

/* ---------- Link bandwidth, M/N, and watermark math ---------- */

static inline xg_u32 xgd_required_kbps(xg_u32 clock_khz, xg_u32 bpp)
{
	return (xg_u32)(((xg_u64)clock_khz * bpp + 7ull) / 8ull);
}

static inline int xgd_compute_link_ex(const xg_u8 dpcd[16], xg_u32 max_tc_lanes,
				      xg_u32 cdclk_khz, const struct xg_extdp_timing *t,
				      xg_u32 bpp, xg_u32 force_rate_khz,
				      xg_u32 *rate_out, xg_u8 *lanes_out)
{
	static const xg_u32 rates[4] = { 162000u, 270000u, 540000u, 810000u };
	xg_u32 sink_rate = (xg_u32)dpcd[1] * 27000u;
	xg_u32 sink_lanes = dpcd[2] & 0x1Fu;
	xg_u32 max_lanes = (sink_lanes < max_tc_lanes) ? sink_lanes : max_tc_lanes;
	xg_u32 req = xgd_required_kbps(t->clock_khz, bpp);
	int i;

	if (max_lanes == 0u || sink_rate < 162000u)
		return -1;
	if (cdclk_khz > 0u && t->clock_khz > 2u * cdclk_khz)
		return -1;
	if (force_rate_khz != 0u) {
		int valid = 0;
		xg_u32 l;
		for (i = 0; i < 4; i++)
			if (rates[i] == force_rate_khz)
				valid = 1;
		if (!valid || force_rate_khz > sink_rate)
			return -1;
		for (l = 1u; l <= max_lanes; l <<= 1) {
			if (req <= force_rate_khz * l) {
				*rate_out = force_rate_khz;
				*lanes_out = (xg_u8)l;
				return 0;
			}
		}
		return -1;
	}
	for (i = 0; i < 4; i++) {
		xg_u32 l;
		if (rates[i] > sink_rate)
			break;
		for (l = 1u; l <= max_lanes; l <<= 1) {
			if (req <= rates[i] * l) {
				*rate_out = rates[i];
				*lanes_out = (xg_u8)l;
				return 0;
			}
		}
	}
	return -1;
}

static inline int xgd_compute_link(const xg_u8 dpcd[16], xg_u32 max_tc_lanes,
				   xg_u32 cdclk_khz, const struct xg_extdp_timing *t,
				   xg_u32 *rate_out, xg_u8 *lanes_out)
{
	return xgd_compute_link_ex(dpcd, max_tc_lanes, cdclk_khz, t, 24u, 0u, rate_out, lanes_out);
}

static inline void xgd_reduce_mn(xg_u32 *ret_m, xg_u32 *ret_n, xg_u32 m, xg_u32 n, xg_u32 const_n)
{
	xg_u32 rn = const_n;
	xg_u32 rm = (xg_u32)(((xg_u64)m * rn) / n);
	while (rm > 0xFFFFFFu || rn > 0xFFFFFFu) {
		rm >>= 1;
		rn >>= 1;
	}
	if (rm == 0u)
		rm = 1u;
	*ret_m = rm;
	*ret_n = rn;
}

static inline xg_u64 xgd_div16(xg_u32 val, xg_u32 d)
{
	return (((xg_u64)val << 16) + d - 1u) / d;
}

static inline xg_u32 xgd_fp_up(xg_u64 fp)
{
	return (xg_u32)((fp + 0xFFFFull) >> 16);
}

static inline int xgd_compute_wm(xg_u32 pixel_khz, xg_u32 hactive, xg_u32 htotal,
				 const xg_u16 lat[XGD_WM_LEVELS], xg_u32 ddb_blocks,
				 struct xg_extdp_wm_level out[XGD_WM_LEVELS])
{
	xg_u32 bpl = hactive * 4u;
	xg_u32 interm_pbpl = (bpl + 511u) / 512u + 1u;
	xg_u64 pbpl = (xg_u64)interm_pbpl << 16;
	xg_u32 linetime_us = xgd_fp_up(xgd_div16(htotal * 1000u, pixel_khz));
	int i;

	for (i = 0; i < XGD_WM_LEVELS; i++) {
		xg_u32 l = lat[i];
		xg_u64 m1, m2, sel;
		xg_u32 w, blocks, lines, min_ddb;

		xgd_zero(&out[i], sizeof(out[i]));
		if (l == 0u) {
			out[i].min_ddb = 0xFFFFu;
			continue;
		}
		m1 = xgd_div16(l * pixel_khz * 4u, 1000u * 512u) + 0x10000ull;
		w = (xg_u32)(((xg_u64)l * pixel_khz + (xg_u64)htotal * 1000ull - 1ull) /
			     ((xg_u64)htotal * 1000ull));
		m2 = (xg_u64)w * pbpl;
		if ((4u * htotal / 512u < 1u) && (bpl / 512u < 1u))
			sel = m2;
		else if (l >= linetime_us)
			sel = m2;
		else
			sel = m1;
		blocks = xgd_fp_up(sel) + 1u;
		if (blocks < xgd_fp_up(pbpl))
			blocks = xgd_fp_up(pbpl);
		lines = (xg_u32)((sel + pbpl - 1ull) / pbpl);
		min_ddb = blocks + (blocks + 9u) / 10u + 1u;
		if (lines > 255u || min_ddb > ddb_blocks) {
			out[i].min_ddb = 0xFFFFu;
			continue;
		}
		out[i].enable = 1u;
		out[i].blocks = (xg_u16)blocks;
		out[i].lines = (xg_u16)lines;
		out[i].min_ddb = (xg_u16)min_ddb;
	}
	return out[0].enable ? 0 : -1;
}

static inline xg_u32 xgd_wm_word(const struct xg_extdp_wm_level *w)
{
	return w->enable ? (XGD_BIT(31) | ((xg_u32)w->lines << 14) | w->blocks) : 0u;
}

static inline xg_u32 xgd_linetime_val(xg_u32 pixel_khz, xg_u32 htotal)
{
	xg_u32 v = (xg_u32)(((xg_u64)htotal * 8000ull + pixel_khz - 1ull) / pixel_khz);
	return v < 0x1FFu ? v : 0x1FFu;
}

/* ---------- C20 PHY MsgBus & SRAM helpers (Display 14 TC1..TC4) ---------- */

static inline void xgd_cx0_bus_reset(const struct xg_extdp_ops *o, xg_u32 tc, xg_u32 lane)
{
	xg_u32 m2p = XGD_M2P_CTL(tc, lane);
	xg_u32 p2m = XGD_P2M_STAT(tc, lane);
	xgd_wr(o, m2p, XGD_M2P_RESET);
	(void)xgd_wait_mask(o, m2p, XGD_M2P_RESET, 0u, 1000u);
	xgd_wr(o, p2m, xgd_rd(o, p2m) | XGD_P2M_READY | XGD_P2M_ERROR);
}

static inline int xgd_cx0_read(const struct xg_extdp_ops *o, xg_u32 tc, xg_u32 lane, xg_u16 addr)
{
	xg_u32 m2p = XGD_M2P_CTL(tc, lane);
	xg_u32 p2m = XGD_P2M_STAT(tc, lane);
	int tries;

	for (tries = 0; tries < 3; tries++) {
		xg_u32 st;
		if (xgd_wait_mask(o, m2p, XGD_M2P_PENDING, 0u, 1000u) != 0) {
			xgd_cx0_bus_reset(o, tc, lane);
			continue;
		}
		xgd_wr(o, m2p, XGD_M2P_PENDING | XGD_M2P_RD | (addr & 0xFFFu));
		if (xgd_wait_mask(o, p2m, XGD_P2M_READY, XGD_P2M_READY, 2000u) != 0) {
			xgd_cx0_bus_reset(o, tc, lane);
			continue;
		}
		st = xgd_rd(o, p2m);
		if ((st & XGD_P2M_ERROR) || (((st >> 27) & 0xFu) != XGD_P2M_RD_ACK)) {
			xgd_cx0_bus_reset(o, tc, lane);
			continue;
		}
		xgd_wr(o, p2m, st | XGD_P2M_READY | XGD_P2M_ERROR);
		xgd_cx0_bus_reset(o, tc, lane);
		return (int)((st >> 16) & 0xFFu);
	}
	return -1;
}

static inline int xgd_cx0_write(const struct xg_extdp_ops *o, xg_u32 tc, xg_u32 lane,
				xg_u16 addr, xg_u8 data, int committed)
{
	xg_u32 m2p = XGD_M2P_CTL(tc, lane);
	xg_u32 p2m = XGD_P2M_STAT(tc, lane);
	xg_u32 cmd = committed ? XGD_M2P_WR_COM : XGD_M2P_WR_UNC;
	int tries;

	for (tries = 0; tries < 3; tries++) {
		xg_u32 st;
		if (xgd_wait_mask(o, m2p, XGD_M2P_PENDING, 0u, 1000u) != 0) {
			xgd_cx0_bus_reset(o, tc, lane);
			continue;
		}
		xgd_wr(o, m2p, XGD_M2P_PENDING | cmd | ((xg_u32)data << 16) | (addr & 0xFFFu));
		if (xgd_wait_mask(o, m2p, XGD_M2P_PENDING, 0u, 1000u) != 0) {
			xgd_cx0_bus_reset(o, tc, lane);
			continue;
		}
		if (committed) {
			if (xgd_wait_mask(o, p2m, XGD_P2M_READY, XGD_P2M_READY, 2000u) != 0) {
				xgd_cx0_bus_reset(o, tc, lane);
				continue;
			}
			st = xgd_rd(o, p2m);
			if ((st & XGD_P2M_ERROR) || (((st >> 27) & 0xFu) != XGD_P2M_WR_ACK)) {
				xgd_cx0_bus_reset(o, tc, lane);
				continue;
			}
		} else {
			st = xgd_rd(o, p2m);
			if (st & XGD_P2M_ERROR) {
				xgd_cx0_bus_reset(o, tc, lane);
				continue;
			}
		}
		xgd_wr(o, p2m, st | XGD_P2M_READY | XGD_P2M_ERROR);
		xgd_cx0_bus_reset(o, tc, lane);
		return 0;
	}
	return -1;
}

static inline int xgd_cx0_rmw_m(const struct xg_extdp_ops *o, xg_u32 tc, xg_u8 mask,
				xg_u16 addr, xg_u8 clr, xg_u8 set, int committed)
{
	int rc = 0;
	xg_u32 l;
	for (l = 0; l < 2u; l++) {
		if (mask & (1u << l)) {
			int cur = xgd_cx0_read(o, tc, l, addr);
			xg_u8 next;
			if (cur < 0) {
				rc = -1;
				continue;
			}
			next = (xg_u8)(((xg_u8)cur & (xg_u8)~clr) | set);
			if (xgd_cx0_write(o, tc, l, addr, next, committed) != 0)
				rc = -1;
		}
	}
	return rc;
}

static inline int xgd_c20_sram_write(const struct xg_extdp_ops *o, xg_u32 tc, xg_u32 lane,
				     xg_u16 addr, xg_u16 data)
{
	int r = 0;
	r |= xgd_cx0_write(o, tc, lane, XGD_C20_WR_ADDR_H, (xg_u8)(addr >> 8), 0);
	r |= xgd_cx0_write(o, tc, lane, XGD_C20_WR_ADDR_L, (xg_u8)(addr & 0xFFu), 0);
	r |= xgd_cx0_write(o, tc, lane, XGD_C20_WR_DATA_H, (xg_u8)(data >> 8), 0);
	r |= xgd_cx0_write(o, tc, lane, XGD_C20_WR_DATA_L, (xg_u8)(data & 0xFFu), 1);
	return r;
}

static inline int xgd_c20_sram_read(const struct xg_extdp_ops *o, xg_u32 tc, xg_u32 lane,
				    xg_u16 addr, xg_u16 *out)
{
	int hi, lo;
	if (xgd_cx0_write(o, tc, lane, XGD_C20_RD_ADDR_H, (xg_u8)(addr >> 8), 0) != 0)
		return -1;
	if (xgd_cx0_write(o, tc, lane, XGD_C20_RD_ADDR_L, (xg_u8)(addr & 0xFFu), 1) != 0)
		return -1;
	hi = xgd_cx0_read(o, tc, lane, XGD_C20_RD_DATA_H);
	lo = xgd_cx0_read(o, tc, lane, XGD_C20_RD_DATA_L);
	if (hi < 0 || lo < 0)
		return -1;
	*out = (xg_u16)(((xg_u16)hi << 8) | (xg_u16)lo);
	return 0;
}

static inline int xgd_read_pipe_crc_pipe(const struct xg_extdp_ops *o, xg_u8 pipe_idx,
					 xg_u32 *crc_out, xg_u32 *ctl_rb_out)
{
	xg_u32 p1k = (pipe_idx == 2u) ? 0x1000u : 0u;
	xg_u32 f0, i;
	int ok = 0;

	if (!crc_out || !(xgd_rd(o, XGD_TRANS_CONF_B + p1k) & XGD_TRANS_CONF_STATE))
		return -1;
	f0 = xgd_rd(o, XGD_PIPE_FRMCOUNT_B + p1k);
	xgd_wr(o, XGD_PIPE_CRC_CTL_B + p1k, XGD_BIT(31) | (4u << 28));
	{
		xg_u32 rb = xgd_rd(o, XGD_PIPE_CRC_CTL_B + p1k);
		if (ctl_rb_out)
			*ctl_rb_out = rb;
	}
	for (i = 0; i < 80u; i++) {
		if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
		else if (o->delay_us) o->delay_us(o->ctx, 1000u);
		if (xgd_rd(o, XGD_PIPE_FRMCOUNT_B + p1k) - f0 >= 2u) {
			ok = 1;
			break;
		}
	}
	*crc_out = xgd_rd(o, XGD_PIPE_CRC_RES_1_B + p1k);
	xgd_wr(o, XGD_PIPE_CRC_CTL_B + p1k, 0u);
	(void)xgd_rd(o, XGD_PIPE_CRC_CTL_B + p1k);
	return ok ? 0 : -1;
}

static inline int xgd_read_pipe_crc_b(const struct xg_extdp_ops *o, xg_u32 *crc_out)
{
	return xgd_read_pipe_crc_pipe(o, 1u, crc_out, 0);
}

static inline int xgd_sink_crc_ctrl(const struct xg_extdp_ops *o, xg_u32 tc, int tbt, int enable)
{
	xg_u8 v = 0u;
	if (xgd_dpcd_rd(o, tc, tbt, 0x270u, &v, 1) != 1)
		return -1;
	v = enable ? (xg_u8)(v | 0x01u) : (xg_u8)(v & ~0x01u);
	return (xgd_dpcd_wr1(o, tc, tbt, 0x270u, v) == 1) ? 0 : -1;
}

static inline int xgd_sink_crc_read(const struct xg_extdp_ops *o, xg_u32 tc, int tbt,
				    xg_u16 rgb[3], xg_u8 *misc)
{
	xg_u8 buf[7];
	if (xgd_dpcd_rd(o, tc, tbt, 0x240u, buf, 7) != 7)
		return -1;
	rgb[0] = xgd_le16(buf + 0);
	rgb[1] = xgd_le16(buf + 2);
	rgb[2] = xgd_le16(buf + 4);
	*misc = buf[6];
	return 0;
}

static inline void xgd_cx0_powerdown_change(const struct xg_extdp_ops *o, xg_u32 tc,
					    xg_u8 lane_mask, xg_u8 state)
{
	xg_u32 reg = XGD_PORT_BUF_CTL2(tc);
	xg_u32 clr = 0u, set = 0u, upd_all = 0u, upd = 0u, l;

	for (l = 0; l < 2u; l++) {
		clr |= XGD_PB2_PD_NEW(l, 0xFu);
		upd_all |= XGD_PB2_PD_UPDATE(l);
		if (lane_mask & (1u << l)) {
			set |= XGD_PB2_PD_NEW(l, state);
			upd |= XGD_PB2_PD_UPDATE(l);
		}
	}
	xgd_rmw(o, reg, clr, set);
	for (l = 0; l < 2u; l++) {
		if ((lane_mask & (1u << l)) &&
		    xgd_wait_mask(o, XGD_M2P_CTL(tc, l), XGD_M2P_PENDING, 0u, 1000u) != 0)
			xgd_cx0_bus_reset(o, tc, l);
	}
	xgd_rmw(o, reg, upd_all, upd);
	(void)xgd_wait_mask(o, reg, upd, 0u, 1000u);
}

static inline int xgd_c20_program_pll(const struct xg_extdp_ops *o, const struct xg_extdp_ctx *c)
{
	const struct xg_c20_dp_state *st = xgd_c20_find_rate(c->link_rate_khz);
	xg_u32 tc = c->tc;
	xg_u8 owned = c->owned_lane_mask;
	int cur, to, i, r = 0;
	xg_u32 l, maxpclk_lane = c->lane_reversal ? 1u : 0u;
	xg_u32 clk_ctl, req_mask, ack_mask;
	xg_u32 pipe_reset = 0u, phy_status = 0u;

	if (!st)
		return -1;
	for (l = 0; l < 2u; l++) {
		if (owned & (1u << l))
			xgd_rmw(o, XGD_MSGBUS_TIMER(tc, l), 0xFFFFFFu, XGD_MSGBUS_TIMER_VAL);
	}

	/* 1. PORT_CLOCK_CTL + reversal */
	xgd_rmw(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_PORT_REVERSAL,
		c->lane_reversal ? XGD_PB1_PORT_REVERSAL : 0u);
	clk_ctl = XGD_FWD_CLK_UNGATE | XGD_DDI_CLK_SEL(XGD_DDI_CLK_MAXPCLK) |
		  (c->lane_reversal ? XGD_LANE1_PHY_CLK_SEL : 0u) |
		  (c->ssc_enabled ? XGD_SSC_EN_PLLB : 0u);
	xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc),
		XGD_LANE1_PHY_CLK_SEL | XGD_FWD_CLK_UNGATE | XGD_DDI_CLK_SEL_MASK | 3u,
		clk_ctl);

	/* 2. Lane reset strictly respecting owned_lane_mask (never touch USB-owned lane 1 on pin D!) */
	for (l = 0; l < 2u; l++) {
		if (owned & (1u << l)) {
			pipe_reset |= XGD_PB2_PIPE_RESET(l);
			phy_status |= XGD_PB2_PHY_STATUS(l);
		}
	}
	if (xgd_wait_mask(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_SOC_PHY_READY,
			  XGD_PB1_SOC_PHY_READY, 10000u) != 0)
		return -1;
	xgd_rmw(o, XGD_PORT_BUF_CTL2(tc), pipe_reset, pipe_reset);
	if (xgd_wait_mask(o, XGD_PORT_BUF_CTL2(tc), phy_status, phy_status, 2000u) != 0)
		return -1;

	req_mask = ((owned & 1u) ? XGD_PCLK_REFCLK_REQ(0) : 0u) |
		   ((owned & 2u) ? XGD_PCLK_REFCLK_REQ(1) : 0u);
	ack_mask = ((owned & 1u) ? XGD_PCLK_REFCLK_ACK(0) : 0u) |
		   ((owned & 2u) ? XGD_PCLK_REFCLK_ACK(1) : 0u);
	xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc), req_mask, XGD_PCLK_REFCLK_REQ(maxpclk_lane));
	if (xgd_wait_mask(o, XGD_PORT_CLOCK_CTL(tc), ack_mask,
			  XGD_PCLK_REFCLK_ACK(maxpclk_lane), 2000u) != 0)
		return -1;

	xgd_cx0_powerdown_change(o, tc, owned, XGD_CX0_P2_RESET);
	xgd_rmw(o, XGD_PORT_BUF_CTL2(tc), XGD_PB2_PD_READY_MASK, XGD_PB2_PD_READY(XGD_CX0_P2_READY));
	xgd_rmw(o, XGD_PORT_BUF_CTL3(tc), XGD_PB3_ACTIVE_MASK | XGD_PB3_STAGGER_MASK, XGD_CX0_P0_ACTIVE);
	xgd_rmw(o, XGD_PORT_BUF_CTL2(tc), pipe_reset, 0u);
	if (xgd_wait_mask(o, XGD_PORT_BUF_CTL2(tc), phy_status, 0u, 30000u) != 0)
		return -1;

	/* 3. Power state READY */
	xgd_cx0_powerdown_change(o, tc, owned, XGD_CX0_P2_READY);

	/* 4. C20 SRAM idle-context write + width + DP rate + context toggle */
	cur = xgd_cx0_read(o, tc, 0u, XGD_C20_SERDES_RATE);
	if (cur < 0)
		return -1;
	to = (cur & 1) ? 0 : 1;
	for (i = 0; i < 3; i++)
		r |= xgd_c20_sram_write(o, tc, 0u, (xg_u16)(to ? XGD_C20_B_TX(i) : XGD_C20_A_TX(i)), st->tx[i]);
	for (i = 0; i < 4; i++)
		r |= xgd_c20_sram_write(o, tc, 0u, (xg_u16)(to ? XGD_C20_B_CMN(i) : XGD_C20_A_CMN(i)), st->cmn[i]);
	for (i = 0; i < 11; i++)
		r |= xgd_c20_sram_write(o, tc, 0u, (xg_u16)(to ? XGD_C20_B_MPLLB(i) : XGD_C20_A_MPLLB(i)), st->mpllb[i]);
	r |= xgd_cx0_rmw_m(o, tc, owned, XGD_C20_CUSTOM_WIDTH, 0x03u, 0x00u, 1);
	r |= xgd_cx0_rmw_m(o, tc, owned, XGD_C20_SERDES_RATE, 0x40u | 0x1Eu,
			   (xg_u8)(0x40u | (xgd_c20_dp_rate_code(c->link_rate_khz) << 1)), 1);
	r |= xgd_cx0_rmw_m(o, tc, owned, XGD_C20_SERDES_RATE, 0x01u, (xg_u8)(to ? 1u : 0u), 1);
	if (r != 0)
		return -1;

	/* 5. Program owned PHY lane TX enables (with DP-Alt 1-lane quirk) */
	{
		xg_u8 disables = c->lane_reversal ? (xg_u8)(0xFu >> c->lanes) : (xg_u8)((0xFu << c->lanes) & 0xFu);
		if (c->tc_mode == XGD_MODE_DP_ALT && c->lanes == 1u) {
			disables &= (xg_u8)~0x3u;
			disables |= 0x1u;
		}
		for (i = 0; i < 4; i++) {
			xg_u32 tx = (xg_u32)(i % 2 + 1);
			xg_u8 lmask = (i < 2) ? 1u : 2u;
			if (!(owned & lmask))
				continue;
			if (xgd_cx0_rmw_m(o, tc, lmask, (xg_u16)XGD_CX0_TX_CTL2(tx),
					  XGD_CX0_DISABLE_TX,
					  (disables & (1u << i)) ? XGD_CX0_DISABLE_TX : 0u, 1) != 0)
				return -1;
		}
	}

	/* 6. DDI_CLK_VALFREQ & PCLK PLL request/ack */
	xgd_wr(o, XGD_DDI_CLK_VALFREQ(tc), c->link_rate_khz);
	xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc),
		XGD_PCLK_PLL_REQ(0) | XGD_PCLK_PLL_REQ(1),
		XGD_PCLK_PLL_REQ(maxpclk_lane));
	if (xgd_wait_mask(o, XGD_PORT_CLOCK_CTL(tc),
			  XGD_PCLK_PLL_ACK(0) | XGD_PCLK_PLL_ACK(1),
			  XGD_PCLK_PLL_ACK(maxpclk_lane), 10000u) != 0)
		return -1;
	return 0;
}

static inline int xgd_tbt_program_pll(const struct xg_extdp_ops *o, const struct xg_extdp_ctx *c)
{
	xg_u32 tc = c->tc;
	xg_u32 sel = XGD_DDI_CLK_TBT_162;

	switch (c->link_rate_khz) {
	case 162000u: sel = XGD_DDI_CLK_TBT_162; break;
	case 270000u: sel = XGD_DDI_CLK_TBT_270; break;
	case 540000u: sel = XGD_DDI_CLK_TBT_540; break;
	case 810000u: sel = XGD_DDI_CLK_TBT_810; break;
	default: return -1;
	}
	xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc), XGD_DDI_CLK_SEL_MASK | XGD_FWD_CLK_UNGATE,
		XGD_DDI_CLK_SEL(sel) | XGD_FWD_CLK_UNGATE);
	(void)xgd_rd(o, XGD_PORT_CLOCK_CTL(tc));
	xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc), 0u, XGD_TBT_CLK_REQ);
	if (xgd_wait_mask(o, XGD_PORT_CLOCK_CTL(tc), XGD_TBT_CLK_ACK, XGD_TBT_CLK_ACK, 5000u) != 0)
		return -1;
	xgd_wr(o, XGD_DDI_CLK_VALFREQ(tc), c->link_rate_khz);
	return 0;
}

static inline void xgd_c20_set_signal_levels(const struct xg_extdp_ops *o,
					     const struct xg_extdp_ctx *c,
					     const xg_u8 train[4])
{
	xg_u32 ln;
	if (c->tc_mode == XGD_MODE_TBT_ALT)
		return;
	for (ln = 0; ln < c->lanes; ln++) {
		xg_u32 sw = train[ln] & 3u;
		xg_u32 pe = (train[ln] >> 3) & 3u;
		xg_u32 level, lane = ln / 2u, tx = ln % 2u;
		xg_u8 lmask = (xg_u8)(1u << lane);
		if (!(lmask & c->owned_lane_mask))
			continue;
		if (pe > 3u - sw)
			pe = 3u - sw;
		if (sw == 0u) level = pe;
		else if (sw == 1u) level = 4u + pe;
		else if (sw == 2u) level = 7u + pe;
		else level = 9u;
		(void)xgd_cx0_rmw_m(o, c->tc, lmask, (xg_u16)XGD_C20_VDROVRD(lane, tx, 0), 0x3Fu,
				    (xg_u8)(xgd_c20_trans_dp14[level].pre & 0x3Fu), 1);
		(void)xgd_cx0_rmw_m(o, c->tc, lmask, (xg_u16)XGD_C20_VDROVRD(lane, tx, 1), 0x3Fu,
				    (xg_u8)(xgd_c20_trans_dp14[level].vswing & 0x3Fu), 1);
		(void)xgd_cx0_rmw_m(o, c->tc, lmask, (xg_u16)XGD_C20_VDROVRD(lane, tx, 2), 0x3Fu,
				    (xg_u8)(xgd_c20_trans_dp14[level].post & 0x3Fu), 1);
	}
	(void)xgd_cx0_rmw_m(o, c->tc, c->owned_lane_mask, XGD_C20_OVRD, 0u, 0x05u, 1);
}

static inline void xgd_read_diag_pipe(const struct xg_extdp_ops *o, xg_u32 tc, int tbt,
				      int read_dpcd, xg_u8 pipe_idx, struct xg_extdp_diag *d)
{
	xg_u32 pi = (pipe_idx == 2u) ? 1u : 0u;
	xg_u32 p1k = pi * 0x1000u, p4 = pi * 4u, p10 = pi * 0x10u;
	xg_u32 p100 = pi * 0x100u, p200 = pi * 0x200u, p800 = pi * 0x800u;

	xgd_zero(d, sizeof(*d));
	d->trans_conf = xgd_rd(o, XGD_TRANS_CONF_B + p1k);
	d->trans_ddi_func = xgd_rd(o, XGD_TRANS_DDI_FUNC_CTL_B + p1k);
	d->trans_clk_sel = xgd_rd(o, XGD_TRANS_CLK_SEL_B + p4);
	d->dp_tp_ctl = xgd_rd(o, XGD_DP_TP_CTL_B + p1k);
	d->dp_tp_stat = xgd_rd(o, XGD_DP_TP_STATUS_B + p1k);
	d->dp_comp_ctl_b = xgd_rd(o, XGD_DDI_DP_COMP_CTL_B + p1k);
	if (tc < XGD_MAX_TC_PORTS) {
		d->pclk_ctl = xgd_rd(o, XGD_PORT_CLOCK_CTL(tc));
		d->pb1 = xgd_rd(o, XGD_PORT_BUF_CTL1(tc));
		d->ddi_buf = xgd_rd(o, XGD_DDI_BUF_CTL(tc));
		d->ddi_valfreq = xgd_rd(o, XGD_DDI_CLK_VALFREQ(tc));
	}
	d->data_m1 = xgd_rd(o, XGD_DATA_M1_B + p1k);
	d->data_n1 = xgd_rd(o, XGD_DATA_N1_B + p1k);
	d->link_m1 = xgd_rd(o, XGD_LINK_M1_B + p1k);
	d->link_n1 = xgd_rd(o, XGD_LINK_N1_B + p1k);
	d->htotal = xgd_rd(o, XGD_HTOTAL_B + p1k);
	d->hblank = xgd_rd(o, XGD_HBLANK_B + p1k);
	d->hsync = xgd_rd(o, XGD_HSYNC_B + p1k);
	d->vtotal = xgd_rd(o, XGD_VTOTAL_B + p1k);
	d->vblank = xgd_rd(o, XGD_VBLANK_B + p1k);
	d->vsync = xgd_rd(o, XGD_VSYNC_B + p1k);
	d->pipesrc = xgd_rd(o, XGD_PIPE_SRCSZ_B + p1k);
	d->ctx_lat = xgd_rd(o, XGD_TRANS_SET_CONTEXT_LATENCY_B + p1k);
	d->pipe_misc = xgd_rd(o, XGD_PIPE_MISC_B + p1k);
	d->pipe_misc2 = xgd_rd(o, XGD_PIPE_MISC2_B + p1k);
	d->pipe_chicken = xgd_rd(o, XGD_PIPE_CHICKEN_B + p1k);
	d->dbox_b = xgd_rd(o, XGD_PIPE_MBUS_DBOX_CTL_B + p1k);
	d->plane_ctl = xgd_rd(o, XGD_PLANE_CTL_1_B + p1k);
	d->plane_surflive = xgd_rd(o, XGD_PLANE_SURFLIVE_1_B + p1k);
	d->pipe_dsl = xgd_rd(o, XGD_PIPE_DSL_B + p1k);
	d->pipe_frm = xgd_rd(o, XGD_PIPE_FRMCOUNT_B + p1k);
	d->pipe_iir = xgd_rd(o, XGD_DE_PIPE_IIR_B + p10);
	d->pmdemand0 = xgd_rd(o, XGD_PMDEMAND_REQ0);
	d->pmdemand1 = xgd_rd(o, XGD_PMDEMAND_REQ1);
	d->dc_state = xgd_rd(o, XGD_DC_STATE_EN);
	if (tc < XGD_MAX_TC_PORTS) {
		d->pb2 = xgd_rd(o, XGD_PORT_BUF_CTL2(tc));
		d->pb3 = xgd_rd(o, XGD_PORT_BUF_CTL3(tc));
		d->tcss_now = xgd_rd(o, XGD_TCSS_DDI_STATUS(tc));
	}
	d->dip_ctl = xgd_rd(o, XGD_VIDEO_DIP_CTL_B + p1k);
	d->plane_chicken_b = xgd_rd(o, XGD_PLANE_CHICKEN_1_B + p1k);
	d->msa_misc_b = xgd_rd(o, XGD_TRANS_MSA_MISC_B + p1k);
	d->chicken_trans_b = xgd_rd(o, XGD_MTL_CHICKEN_TRANS_B + p1k);
	d->vrr_ctl_b = xgd_rd(o, XGD_TRANS_VRR_CTL_B + p1k);
	d->dss1_b = xgd_rd(o, XGD_DSS_CTL1_B + p200);
	d->dss2_b = xgd_rd(o, XGD_DSS_CTL2_B + p200);
	d->aud_dp2_b = xgd_rd(o, XGD_AUD_DP2_CTRL_B + p100);
	{
		xg_u32 at = (pipe_idx == 2u) ? 2u : 1u;
		d->aud_pin_buf = xgd_rd(o, XGD_AUD_PIN_BUF_CTL);
		d->aud_freq = xgd_rd(o, XGD_AUD_FREQ_CNTRL);
		d->aud_pin_vld = xgd_rd(o, XGD_HSW_AUD_PIN_ELD_CP_VLD);
		d->aud_cfg = xgd_rd(o, XGD_HSW_AUD_CFG(at));
		d->aud_dip = xgd_rd(o, XGD_HSW_AUD_DIP_ELD_CTRL(at));
		d->aud_be = xgd_rd(o, XGD_AUD_CONFIG_BE);
		d->aud_chk = xgd_rd(o, XGD_HSW_AUD_CHICKENBIT);
		d->aud_ts_m = xgd_rd(o, XGD_AUD_TS_CDCLK_M);
		d->aud_ts_n = xgd_rd(o, XGD_AUD_TS_CDCLK_N);
		d->aud_pipe_conv = xgd_rd(o, XGD_HSW_AUD_PIPE_CONV_CFG);
	}
	d->pipedmc_ctl = xgd_rd(o, XGD_MTL_PIPEDMC_CTL);
	d->clkgate0 = xgd_rd(o, XGD_GEN9_CLKGATE_DIS_0);
	d->disp_arb = xgd_rd(o, XGD_DISP_ARB_CTL);
	d->disp_arb2 = xgd_rd(o, XGD_DISP_ARB_CTL2);
	d->gamma_b = xgd_rd(o, XGD_GAMMA_MODE_B + p800);
	d->csc_b = xgd_rd(o, XGD_PIPE_CSC_MODE_B + p100);
	d->pcol_b = xgd_rd(o, XGD_PLANE_COLOR_CTL_1_B + p1k);
	d->pica_now = xgd_rd(o, XGD_PICA_ISR);
	d->pica_cfg = xgd_rd(o, XGD_PICA_PHY_CFG);
	d->pipe_isr_b = xgd_rd(o, XGD_DE_PIPE_ISR_B + p10);
	d->pipe_imr_b = xgd_rd(o, XGD_DE_PIPE_IMR_B + p10);
	d->pipe_ier_b = xgd_rd(o, XGD_DE_PIPE_IER_B + p10);
	d->pipe_isr_a = xgd_rd(o, XGD_DE_PIPE_ISR_A);
	d->pipe_iir_a = xgd_rd(o, XGD_DE_PIPE_IIR_A);
	d->pipe_ier_a = xgd_rd(o, XGD_DE_PIPE_IER_A);
	d->crc_ctl_a = xgd_rd(o, XGD_PIPE_CRC_CTL_A);
	d->crc_res_a = xgd_rd(o, XGD_PIPE_CRC_RES_1_A);
	d->crc_res2_b = xgd_rd(o, XGD_PIPE_CRC_RES_2_B + p1k);
	d->wm_a0 = xgd_rd(o, XGD_PLANE_WM0_1_A);
	d->wm_a1 = xgd_rd(o, XGD_PLANE_WM0_1_A + 4u);
	d->wm_b0 = xgd_rd(o, XGD_PLANE_WM0_1_B + p1k);
	d->wm_b1 = xgd_rd(o, XGD_PLANE_WM0_1_B + p1k + 4u);
	d->wm_b_sagv = xgd_rd(o, XGD_PLANE_WM_SAGV_1_B + p1k);
	d->pbuf_b = xgd_rd(o, XGD_PLANE_BUF_CFG_1_B + p1k);
	d->ltime_a = xgd_rd(o, XGD_WM_LINETIME_A);
	d->ltime_b = xgd_rd(o, XGD_WM_LINETIME_B + p4);
	d->lat_r0 = xgd_rd(o, XGD_MTL_LAT_LP0_LP1);
	d->lat_r1 = xgd_rd(o, XGD_MTL_LAT_LP2_LP3);
	d->lat_r2 = xgd_rd(o, XGD_MTL_LAT_LP4_LP5);
	d->abox0 = xgd_rd(o, XGD_MBUS_ABOX0_CTL);
	d->abox1 = xgd_rd(o, XGD_MBUS_ABOX1_CTL);
	d->abox2 = xgd_rd(o, XGD_MBUS_ABOX2_CTL);
	d->buddy0 = xgd_rd(o, XGD_BW_BUDDY0_CTL);
	d->buddy1 = xgd_rd(o, XGD_BW_BUDDY1_CTL);
	d->fuse = xgd_rd(o, XGD_FUSE_STATUS);
	d->vrr_vmax_b = xgd_rd(o, XGD_TRANS_VRR_VMAX_B + p1k);
	d->vrr_vmin_b = xgd_rd(o, XGD_TRANS_VRR_VMIN_B + p1k);
	d->vrr_flip_b = xgd_rd(o, XGD_TRANS_VRR_FLIPLINE_B + p1k);
	d->trans_push_b = xgd_rd(o, XGD_TRANS_PUSH_B + p1k);
	if (read_dpcd) {
		int s;
		for (s = 0; s < 16; s++) {
			if (xgd_rd(o, XGD_DE_PIPE_ISR_A) & XGD_BIT(31))
				d->isr_a_burst |= XGD_BIT(s);
			if (xgd_rd(o, XGD_DE_PIPE_ISR_B + p10) & XGD_BIT(31))
				d->isr_b_burst |= XGD_BIT(s);
			if (o->delay_us && s < 15)
				o->delay_us(o->ctx, 500u);
		}
	}
	d->pa_tp_ctl = xgd_rd(o, XGD_DP_TP_CTL_A);
	d->pa_tp_stat = xgd_rd(o, XGD_DP_TP_STATUS_A);
	d->pa_func = xgd_rd(o, XGD_TRANS_DDI_FUNC_CTL_A);
	d->pa_msa = xgd_rd(o, XGD_TRANS_MSA_MISC_A);
	d->pa_misc = xgd_rd(o, XGD_PIPE_MISC_A);
	d->pa_chk = xgd_rd(o, XGD_PIPE_CHICKEN_A);
	d->pa_pchk = xgd_rd(o, XGD_PLANE_CHICKEN_1_A);
	d->pa_htotal = xgd_rd(o, XGD_HTOTAL_A);
	d->pa_hblank = xgd_rd(o, XGD_HBLANK_A);
	d->pa_hsync = xgd_rd(o, XGD_HSYNC_A);
	d->pa_vtotal = xgd_rd(o, XGD_VTOTAL_A);
	d->pa_vblank = xgd_rd(o, XGD_VBLANK_A);
	d->pa_vsync = xgd_rd(o, XGD_VSYNC_A);
	d->pa_srcsz = xgd_rd(o, XGD_PIPE_SRCSZ_A);
	d->pa_ctxlat = xgd_rd(o, XGD_TRANS_SET_CONTEXT_LATENCY_A);
	d->pa_dm1 = xgd_rd(o, XGD_DATA_M1_A);
	d->pa_dn1 = xgd_rd(o, XGD_DATA_N1_A);
	d->pa_lm1 = xgd_rd(o, XGD_LINK_M1_A);
	d->pa_ln1 = xgd_rd(o, XGD_LINK_N1_A);
	d->pa_clksel = xgd_rd(o, XGD_TRANS_CLK_SEL_A);
	d->pa_vrr = xgd_rd(o, XGD_TRANS_VRR_CTL_A);
	d->pa_chkt = xgd_rd(o, XGD_MTL_CHICKEN_TRANS_A);
	d->pa_misc2 = xgd_rd(o, XGD_PIPE_MISC2_A);
	d->pa_dbox = xgd_rd(o, XGD_PIPE_MBUS_DBOX_CTL_A);
	d->pa_pctl = xgd_rd(o, XGD_PLANE_CTL_1_A);
	d->pa_pcol = xgd_rd(o, XGD_PLANE_COLOR_CTL_1_A);
	d->pa_gamma = xgd_rd(o, XGD_GAMMA_MODE_A);
	d->pa_csc = xgd_rd(o, XGD_PIPE_CSC_MODE_A);
	d->pa_ddi = xgd_rd(o, XGD_DDI_BUF_CTL_A);
	d->pa_pb1 = xgd_rd(o, XGD_PORT_BUF_CTL1_A);
	d->pa_pclk = xgd_rd(o, XGD_PORT_CLOCK_CTL_A);
	d->pa_dss1 = xgd_rd(o, XGD_DSS_CTL1_A);
	d->pa_dip = xgd_rd(o, XGD_VIDEO_DIP_CTL_A);
	if (read_dpcd && tc < XGD_MAX_TC_PORTS && !tbt &&
	    (d->pb1 & XGD_PB1_TC_PHY_OWNERSHIP) && (d->dc_state & 3u) == 0u) {
		int v;
		v = xgd_cx0_read(o, tc, 0u, XGD_C20_SERDES_RATE);
		if (v >= 0) {
			xg_u32 cntx = (xg_u32)v & 1u;
			d->c20_serdes = (xg_u8)v;
			v = xgd_cx0_read(o, tc, 0u, XGD_C20_CUSTOM_WIDTH);
			d->c20_cwidth = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, XGD_C20_OVRD);
			d->c20_ovrd = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, (xg_u16)XGD_C20_VDROVRD(0, 0, 0));
			d->c20_vdr[0] = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, (xg_u16)XGD_C20_VDROVRD(0, 0, 1));
			d->c20_vdr[1] = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, (xg_u16)XGD_C20_VDROVRD(0, 0, 2));
			d->c20_vdr[2] = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, (xg_u16)XGD_CX0_TX_CTL2(1));
			d->c20_txctl[0] = (v >= 0) ? (xg_u8)v : 0xFFu;
			v = xgd_cx0_read(o, tc, 0u, (xg_u16)XGD_CX0_TX_CTL2(2));
			d->c20_txctl[1] = (v >= 0) ? (xg_u8)v : 0xFFu;
			if (((d->pb1 >> 1) & 7u) >= 3u) {
				v = xgd_cx0_read(o, tc, 1u, (xg_u16)XGD_CX0_TX_CTL2(1));
				d->c20_txctl[2] = (v >= 0) ? (xg_u8)v : 0xFFu;
				v = xgd_cx0_read(o, tc, 1u, (xg_u16)XGD_CX0_TX_CTL2(2));
				d->c20_txctl[3] = (v >= 0) ? (xg_u8)v : 0xFFu;
			} else {
				d->c20_txctl[2] = 0xFFu;
				d->c20_txctl[3] = 0xFFu;
			}
			(void)xgd_c20_sram_read(o, tc, 0u, (xg_u16)(cntx ? XGD_C20_B_TX(0) : XGD_C20_A_TX(0)), &d->c20_tx0);
			(void)xgd_c20_sram_read(o, tc, 0u, (xg_u16)(cntx ? XGD_C20_B_TX(1) : XGD_C20_A_TX(1)), &d->c20_tx1);
			(void)xgd_c20_sram_read(o, tc, 0u, (xg_u16)(cntx ? XGD_C20_B_CMN(0) : XGD_C20_A_CMN(0)), &d->c20_cmn0);
			(void)xgd_c20_sram_read(o, tc, 0u, (xg_u16)(cntx ? XGD_C20_B_MPLLB(0) : XGD_C20_A_MPLLB(0)), &d->c20_mpllb0);
			(void)xgd_c20_sram_read(o, tc, 0u, (xg_u16)(cntx ? XGD_C20_B_MPLLB(1) : XGD_C20_A_MPLLB(1)), &d->c20_mpllb1);
			d->c20_ok = 1u;
		}
	}
	if (read_dpcd && tc < XGD_MAX_TC_PORTS &&
	    (xgd_rd(o, XGD_AUX_CTL(tc)) & XGD_AUX_POWER_ST)) {
		if (xgd_dpcd_rd(o, tc, tbt, 0x200u, d->dpcd_200, 8) == 8)
			d->dpcd_ok = 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x210u, d->dpcd_210, 8) == 8 &&
		    xgd_dpcd_rd(o, tc, tbt, 0x100u, d->dpcd_100, 9) == 9 &&
		    xgd_dpcd_rd(o, tc, tbt, 0x600u, &d->dpcd_600, 1) == 1)
			d->dpcd_ext_ok = 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0xF0030u, d->lttpr_st, 13) == 13)
			d->lttpr_st_ok = 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x021u, &d->dpcd_021, 1) == 1 &&
		    xgd_dpcd_rd(o, tc, tbt, 0x111u, &d->dpcd_111, 1) == 1 &&
		    xgd_dpcd_rd(o, tc, tbt, 0x10Au, &d->dpcd_10a, 1) == 1)
			d->dpcd_extra_ok |= 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x2002u, d->dpcd_esi, 6) == 6)
			d->dpcd_extra_ok |= 2u;
		if (xgd_dpcd_rd(o, tc, tbt, 0xF0020u, d->lttpr_phy1, 5) == 5)
			d->dpcd_extra_ok |= 4u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x400u, d->sink_oui, 12) == 12)
			d->oui_ok |= 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x500u, d->branch_oui, 12) == 12)
			d->oui_ok |= 2u;
		if (xgd_dpcd_rd(o, tc, tbt, 0xF0010u, d->lttpr_phy_cfg, 5) == 5)
			d->oui_ok |= 4u;
		if (xgd_sink_crc_read(o, tc, tbt, d->sink_crc, &d->sink_crc_misc) == 0)
			d->sink_crc_ok = 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x060u, &d->dpcd_060, 1) == 1) d->dpcd_r5_ok |= 1u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x090u, &d->dpcd_090, 1) == 1) d->dpcd_r5_ok |= 2u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x120u, &d->dpcd_120, 1) == 1) d->dpcd_r5_ok |= 4u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x160u, &d->dpcd_160, 1) == 1) d->dpcd_r5_ok |= 8u;
		if (xgd_dpcd_rd(o, tc, tbt, 0x270u, &d->dpcd_270, 1) == 1) d->dpcd_r5_ok |= 16u;
	}
}

static inline void xgd_read_diag(const struct xg_extdp_ops *o, xg_u32 tc, int tbt,
				 int read_dpcd, struct xg_extdp_diag *d)
{
	xgd_read_diag_pipe(o, tc, tbt, read_dpcd, 1u, d);
}

/* ---------- Teardown (reverse of done bitmask; never touches Pipe A) ---------- */

static inline void xgd_td_snap(const struct xg_extdp_ops *o, xg_u32 tc,
			       struct xg_extdp_td_trace *tr, int idx)
{
	if (tr && tc < XGD_MAX_TC_PORTS) {
		tr->tcss[idx] = xgd_rd(o, XGD_TCSS_DDI_STATUS(tc));
		tr->pica[idx] = xgd_rd(o, XGD_PICA_ISR);
	}
}

static inline void xgd_teardown_traced(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c,
				       struct xg_extdp_td_trace *tr)
{
	xg_u32 tc = c->tc;
	xg_u32 pi = (c->pipe_idx == 2u) ? 1u : 0u;
	xg_u32 p1k = pi * 0x1000u, p4 = pi * 4u;
	int tbt = (c->tc_mode == XGD_MODE_TBT_ALT);
	int i;

	if (tr && tc < XGD_MAX_TC_PORTS) {
		xgd_zero(tr, sizeof(*tr));
		tr->valid = 1u;
		tr->tc = (xg_u8)tc;
	}
	xgd_td_snap(o, tc, tr, 0);

	if (c->done & XGD_D_AUDIO)
		xgd_audio_disable(o, c);

	if (c->done & XGD_D_PIPE) {
		xgd_wr(o, XGD_PLANE_CTL_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_SURF_1_B + p1k, 0u);
	}
	xgd_td_snap(o, tc, tr, 1);
	if (c->done & XGD_D_TRANSCONF) {
		xgd_rmw(o, XGD_TRANS_CONF_B + p1k, XGD_TRANS_CONF_ENABLE, 0u);
		(void)xgd_wait_mask(o, XGD_TRANS_CONF_B + p1k, XGD_TRANS_CONF_STATE, 0u, 50000u);
	}
	xgd_td_snap(o, tc, tr, 2);
	if (c->done & XGD_D_TRANSFUNC) {
		xgd_wr(o, XGD_TRANS_DDI_FUNC_CTL2_B + p1k, 0u);
		xgd_wr(o, XGD_TRANS_DDI_FUNC_CTL_B + p1k, 0u);
		xgd_wr(o, XGD_TRANS_DP2_CTL_B + p1k, 0u);
		xgd_wr(o, XGD_TRANS_SET_CONTEXT_LATENCY_B + p1k, 0u);
	}
	xgd_td_snap(o, tc, tr, 3);
	if (c->done & XGD_D_PIPE) {
		for (i = 0; i < 8; i++)
			xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, 0u);
		xgd_wr(o, XGD_PLANE_WM_SAGV_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_WM_SAGV_TRANS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_WM_TRANS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_MIN_BUF_CFG_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_BUF_CFG_1_B + p1k, 0u);
	}
	if (c->done & XGD_D_DDI_BUF) {
		xg_u32 v = xgd_rd(o, XGD_DDI_BUF_CTL(tc));
		if (v & XGD_DDI_BUF_ENABLE) {
			xgd_wr(o, XGD_DDI_BUF_CTL(tc), v & ~XGD_DDI_BUF_ENABLE);
			(void)xgd_wait_mask(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_PHY_IDLE, XGD_PB1_PHY_IDLE, 2000u);
		}
	}
	xgd_td_snap(o, tc, tr, 4);
	if (c->done & XGD_D_D2D) {
		xgd_rmw(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_D2D_ENABLE, 0u);
		(void)xgd_wait_mask(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_D2D_STATE, 0u, 2000u);
	}
	xgd_td_snap(o, tc, tr, 5);
	if (c->done & XGD_D_DP_TP)
		xgd_rmw(o, XGD_DP_TP_CTL_B + p1k, XGD_DP_TP_ENABLE, 0u);
	xgd_td_snap(o, tc, tr, 6);
	if ((c->done & XGD_D_SINK_PWR) && !c->no_d3_used)
		(void)xgd_dpcd_wr1(o, tc, tbt, 0x600u, 0x02u);
	xgd_td_snap(o, tc, tr, 7);
	if (c->done & XGD_D_TRANSCLK)
		xgd_wr(o, XGD_TRANS_CLK_SEL_B + p4, 0u);
	if (c->done & XGD_D_PLL) {
		if (tbt) {
			xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc), XGD_TBT_CLK_REQ, 0u);
			xgd_wr(o, XGD_DDI_CLK_VALFREQ(tc), 0u);
			(void)xgd_wait_mask(o, XGD_PORT_CLOCK_CTL(tc), XGD_TBT_CLK_ACK, 0u, 5000u);
			xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc), XGD_DDI_CLK_SEL_MASK | XGD_FWD_CLK_UNGATE, 0u);
		} else {
			xgd_cx0_powerdown_change(o, tc, c->owned_lane_mask, XGD_CX0_P4PG_DISABLE);
			xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc),
				XGD_PCLK_PLL_REQ(0) | XGD_PCLK_PLL_REQ(1) |
				XGD_PCLK_REFCLK_REQ(0) | XGD_PCLK_REFCLK_REQ(1), 0u);
			xgd_wr(o, XGD_DDI_CLK_VALFREQ(tc), 0u);
			(void)xgd_wait_mask(o, XGD_PORT_CLOCK_CTL(tc),
					    XGD_PCLK_PLL_ACK(0) | XGD_PCLK_PLL_ACK(1) |
					    XGD_PCLK_REFCLK_ACK(0) | XGD_PCLK_REFCLK_ACK(1), 0u, 5000u);
			xgd_rmw(o, XGD_PORT_CLOCK_CTL(tc),
				XGD_DDI_CLK_SEL_MASK | XGD_FWD_CLK_UNGATE | XGD_LANE1_PHY_CLK_SEL, 0u);
		}
	}
	xgd_td_snap(o, tc, tr, 8);
	if (c->done & XGD_D_AUX)
		(void)xgd_aux_power(o, tc, 0);
	xgd_td_snap(o, tc, tr, 9);
	if (c->done & XGD_D_PWB) {
		xg_u32 pw_req = (c->pipe_idx == 2u) ? XGD_PWC_REQ : XGD_PWB_REQ;
		xg_u32 pw_st = (c->pipe_idx == 2u) ? XGD_PWC_ST : XGD_PWB_ST;
		xgd_rmw(o, XGD_PWR_WELL_CTL2, pw_req, 0u);
		(void)xgd_wait_mask(o, XGD_PWR_WELL_CTL2, pw_st, 0u, 5000u);
	}
	xgd_td_snap(o, tc, tr, 10);
	if (c->done & XGD_D_IO_TBT)
		xgd_rmw(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_IO_SELECT_TBT, 0u);
	if (c->done & XGD_D_OWNERSHIP)
		xgd_rmw(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_TC_PHY_OWNERSHIP, 0u);
	xgd_td_snap(o, tc, tr, 11);
	if (c->done & XGD_D_TCSS_PWR) {
		xgd_rmw(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_TCSS_PWR_REQ, 0u);
		(void)xgd_wait_mask(o, XGD_PORT_BUF_CTL1(tc), XGD_PB1_TCSS_PWR_STATE, 0u, 5000u);
	}
	if (c->done & XGD_D_TCCOLD)
		(void)xgd_pcode_tccold(o, 0);
	if (o->sleep_ms) o->sleep_ms(o->ctx, 5u);
	else if (o->delay_us) o->delay_us(o->ctx, 5000u);
	xgd_td_snap(o, tc, tr, 12);

	c->done = 0u;
	c->active = 0u;
}

static inline void xgd_teardown(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c)
{
	xgd_teardown_traced(o, c, 0);
}

static inline int xgd_fail(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c, int err)
{
	if (!xgd_port_alive(o, c->tc, c->tc_mode) && err != XGD_E_NO_PORT)
		err = XGD_E_UNPLUGGED;
	xgd_teardown(o, c);
	c->last_err = err;
	return err;
}

/* ---------- Mode selection ---------- */

static inline int xgd_pick_mode_ex(const struct xg_extdp_ctx *c, int opt_mode_idx,
				   xg_u32 bpp, xg_u32 force_rate_khz,
				   struct xg_extdp_timing *out, xg_u32 *idx_out,
				   xg_u32 *rate_out, xg_u8 *lanes_out)
{
	static const struct xg_extdp_timing fb_modes[2] = {
		{ 148500u, 1920u, 280u, 88u, 44u, 1080u, 45u, 4u, 5u, 60000u, 1u, 1u, 1u },
		{  74250u, 1280u, 370u, 110u, 40u,  720u, 30u, 5u, 5u, 60000u, 1u, 1u, 1u },
	};
	xg_u32 i;

	if (opt_mode_idx == XGD_MODE_FB_1080P || opt_mode_idx == XGD_MODE_FB_720P) {
		const struct xg_extdp_timing *fb = &fb_modes[(opt_mode_idx == XGD_MODE_FB_720P) ? 1 : 0];
		xg_u32 pitch = ((xg_u32)fb->hactive * 4u + 63u) & ~63u;
		if ((xg_u64)pitch * fb->vactive <= c->buf_capacity &&
		    xgd_compute_link_ex(c->dpcd, c->max_tc_lanes, c->cdclk_khz, fb,
					bpp, force_rate_khz, rate_out, lanes_out) == 0) {
			*out = *fb;
			*idx_out = (xg_u32)opt_mode_idx;
			return 0;
		}
		return -1;
	}
	if (opt_mode_idx >= 0 && (xg_u32)opt_mode_idx < c->modes.count) {
		const struct xg_extdp_timing *t = &c->modes.list[opt_mode_idx];
		xg_u32 pitch = ((xg_u32)t->hactive * 4u + 63u) & ~63u;
		if ((xg_u64)pitch * t->vactive <= c->buf_capacity &&
		    xgd_compute_link_ex(c->dpcd, c->max_tc_lanes, c->cdclk_khz, t,
					bpp, force_rate_khz, rate_out, lanes_out) == 0) {
			*out = *t;
			*idx_out = (xg_u32)opt_mode_idx;
			return 0;
		}
	}
	/* Prefer EDID preferred mode, then scan remaining modes for best fitting */
	if (c->modes.preferred_idx < c->modes.count) {
		const struct xg_extdp_timing *t = &c->modes.list[c->modes.preferred_idx];
		xg_u32 pitch = ((xg_u32)t->hactive * 4u + 63u) & ~63u;
		if ((xg_u64)pitch * t->vactive <= c->buf_capacity &&
		    xgd_compute_link_ex(c->dpcd, c->max_tc_lanes, c->cdclk_khz, t,
					bpp, force_rate_khz, rate_out, lanes_out) == 0) {
			*out = *t;
			*idx_out = c->modes.preferred_idx;
			return 0;
		}
	}
	for (i = 0; i < c->modes.count; i++) {
		const struct xg_extdp_timing *t = &c->modes.list[i];
		xg_u32 pitch = ((xg_u32)t->hactive * 4u + 63u) & ~63u;
		if ((xg_u64)pitch * t->vactive <= c->buf_capacity &&
		    xgd_compute_link_ex(c->dpcd, c->max_tc_lanes, c->cdclk_khz, t,
					bpp, force_rate_khz, rate_out, lanes_out) == 0) {
			*out = *t;
			*idx_out = i;
			return 0;
		}
	}
	/* Safe standard fallbacks */
	for (i = 0; i < 2u; i++) {
		xg_u32 pitch = ((xg_u32)fb_modes[i].hactive * 4u + 63u) & ~63u;
		if ((xg_u64)pitch * fb_modes[i].vactive <= c->buf_capacity &&
		    xgd_compute_link_ex(c->dpcd, c->max_tc_lanes, c->cdclk_khz, &fb_modes[i],
					bpp, force_rate_khz, rate_out, lanes_out) == 0) {
			*out = fb_modes[i];
			*idx_out = 0u;
			return 0;
		}
	}
	return -1;
}

static inline int xgd_pick_mode(const struct xg_extdp_ctx *c, int opt_mode_idx,
				struct xg_extdp_timing *out, xg_u32 *idx_out,
				xg_u32 *rate_out, xg_u8 *lanes_out)
{
	return xgd_pick_mode_ex(c, opt_mode_idx, 24u, 0u, out, idx_out, rate_out, lanes_out);
}

/* ---------- Safe MBUS_JOIN unjoin (only when Pipe A crosses into Slice 2/3) ---------- */

static inline int xgd_prepare_dbuf_and_mbus(const struct xg_extdp_ops *o,
					    struct xg_extdp_ctx *c,
					    const xg_u16 lat[XGD_WM_LEVELS],
					    struct xg_extdp_wm_level pipe_b_wm[XGD_WM_LEVELS])
{
	xg_u32 mbus = xgd_rd(o, XGD_MBUS_CTL);

	/* Enable DBUF slices S2 and S3 for Pipe B ([2048, 4095]) */
	if (!(xgd_rd(o, XGD_DBUF_CTL_S2) & XGD_DBUF_POWER_STATE)) {
		xgd_rmw(o, XGD_DBUF_CTL_S2, 0u, XGD_DBUF_POWER_REQ);
		if (xgd_wait_mask(o, XGD_DBUF_CTL_S2, XGD_DBUF_POWER_STATE, XGD_DBUF_POWER_STATE, 5000u) != 0)
			return -1;
		c->we_enabled_dbuf23 = 1u;
	}
	if (!(xgd_rd(o, XGD_DBUF_CTL_S3) & XGD_DBUF_POWER_STATE)) {
		xgd_rmw(o, XGD_DBUF_CTL_S3, 0u, XGD_DBUF_POWER_REQ);
		if (xgd_wait_mask(o, XGD_DBUF_CTL_S3, XGD_DBUF_POWER_STATE, XGD_DBUF_POWER_STATE, 5000u) != 0)
			return -1;
		c->we_enabled_dbuf23 = 1u;
	}

	/* Compute Pipe B watermarks for [2048, 4095] BEFORE mutating Pipe A or MBUS */
	c->ddb_start = XGD_DBUF_PIPE_B_START;
	c->ddb_end = XGD_DBUF_PIPE_B_END;
	if (xgd_compute_wm(c->active_mode.clock_khz, c->active_mode.hactive,
			   (xg_u32)c->active_mode.hactive + c->active_mode.hblank,
			   lat, c->ddb_end - c->ddb_start, pipe_b_wm) != 0)
		return -1;

	/* If MBUS_JOIN is active, shrink Pipe A cleanly into [0, 2047] and latch before clearing MBUS_JOIN */
	if (mbus & XGD_MBUS_JOIN) {
		xg_u32 a_buf = xgd_rd(o, XGD_PLANE_BUF_CFG_1_A);
		xg_u32 a_end = (a_buf >> 16) & 0xFFFu;
		c->pipe_a_saved_mbus = mbus;
		c->pipe_a_saved_buf_cfg = a_buf;

		if (a_end >= XGD_DBUF_PIPE_A_END) {
			xg_u32 a_sz = xgd_rd(o, XGD_PLANE_SIZE_1_A);
			xg_u32 a_w = (a_sz & 0xFFFFu) + 1u;
			xg_u32 f0, k;
			/* Clamp Pipe A WMs that exceed 2048 blocks */
			for (k = 0; k < 8u; k++) {
				xg_u32 w = xgd_rd(o, XGD_PLANE_WM0_1_A + 4u * k);
				if ((w & XGD_BIT(31)) && (w & 0x1FFFu) >= XGD_DBUF_PIPE_A_END)
					xgd_wr(o, XGD_PLANE_WM0_1_A + 4u * k, 0u);
			}
			(void)a_w;
			xgd_wr(o, XGD_PLANE_BUF_CFG_1_A, ((XGD_DBUF_PIPE_A_END - 1u) << 16) | 0u);
			/* Arm Pipe A plane surface so double-buffered DDB latches on next vblank */
			xgd_wr(o, XGD_PLANE_SURF_1_A, xgd_rd(o, XGD_PLANE_SURF_1_A));
			f0 = xgd_rd(o, XGD_PIPE_FRMCOUNT_A);
			for (k = 0; k < 40u; k++) {
				if (xgd_rd(o, XGD_PIPE_FRMCOUNT_A) != f0)
					break;
				if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
				else if (o->delay_us) o->delay_us(o->ctx, 1000u);
			}
		}
		xgd_rmw(o, XGD_MBUS_CTL, XGD_MBUS_JOIN | XGD_MBUS_HASH_1X4 | XGD_MBUS_JOIN_PIPE_MASK,
			XGD_MBUS_JOIN_PIPE_NONE);
		if (xgd_rd(o, XGD_TRANS_CONF_A) & XGD_TRANS_CONF_ENABLE)
			xgd_wr(o, XGD_PIPE_MBUS_DBOX_CTL_A, XGD_MBUS_DBOX_MTL_SOLO);
	}
	xgd_wr(o, XGD_PIPE_MBUS_DBOX_CTL_B + ((c->pipe_idx == 2u) ? 0x1000u : 0u),
	       c->dbox_pa_used ? xgd_rd(o, XGD_PIPE_MBUS_DBOX_CTL_A) : XGD_MBUS_DBOX_MTL_SOLO);

	/* Update PMDemand: active dbufs=3 (S0+S1+S2/S3 capped to 3), combo phys, voltage, cdclk, ddiclk, plls */
	if (xgd_wait_mask(o, XGD_PMDEMAND_REQ1, XGD_PMDEMAND_REQ_EN, 0u, 10000u) == 0) {
		xg_u32 p0 = xgd_rd(o, XGD_PMDEMAND_REQ0);
		xg_u32 p1 = xgd_rd(o, XGD_PMDEMAND_REQ1) & ~XGD_PMDEMAND_REQ_EN;
		xg_u32 pipes = (xgd_rd(o, XGD_TRANS_CONF_A) & XGD_TRANS_CONF_ENABLE) ? 2u : 1u;
		xg_u32 cur_phys = p0 & XGD_PMDEMAND_PHYS_MASK;
		xg_u32 cur_volt = (p0 >> 12) & 7u;
		xg_u32 want_volt = (c->link_rate_khz > 594000u) ? 1u : 0u;
		xg_u32 cur_cdclk = (p1 >> 20) & 0x7FFu;
		xg_u32 want_cdclk = (c->cdclk_khz + 999u) / 1000u;
		xg_u32 cur_ddiclk = (p1 >> 8) & 0x7FFu;
		xg_u32 want_ddiclk = (c->link_rate_khz + 999u) / 1000u;
		xg_u32 cur_plls = p1 & XGD_PMDEMAND_PLLS_MASK;
		if (cur_phys < 1u) cur_phys = 1u;
		if (want_volt < cur_volt) want_volt = cur_volt;
		if (want_cdclk < cur_cdclk) want_cdclk = cur_cdclk;
		if (want_ddiclk < cur_ddiclk) want_ddiclk = cur_ddiclk;
		if (want_cdclk > 0x7FFu) want_cdclk = 0x7FFu;
		if (want_ddiclk > 0x7FFu) want_ddiclk = 0x7FFu;
		if (cur_plls > pipes) pipes = cur_plls;
		p0 &= ~(XGD_PMDEMAND_PIPES_MASK | XGD_PMDEMAND_DBUFS_MASK |
			XGD_PMDEMAND_PHYS_MASK | XGD_PMDEMAND_VOLT_MASK);
		p0 |= (pipes << 6) | (3u << 4) | (want_volt << 12) | cur_phys;
		p1 &= ~(XGD_PMDEMAND_CDCLK_MASK | XGD_PMDEMAND_DDICLK_MASK | XGD_PMDEMAND_PLLS_MASK);
		p1 |= (want_cdclk << 20) | (want_ddiclk << 8) | pipes;
		xgd_wr(o, XGD_PMDEMAND_REQ0, p0);
		xgd_wr(o, XGD_PMDEMAND_REQ1, p1);
		xgd_wr(o, XGD_PMDEMAND_REQ1, p1 | XGD_PMDEMAND_REQ_EN);
		(void)xgd_wait_mask(o, XGD_PMDEMAND_REQ1, XGD_PMDEMAND_REQ_EN, 0u, 10000u);
	}
	return 0;
}

static inline xg_u8 xgd_lttpr_decode_count(xg_u8 cnt)
{
	switch (cnt) {
	case 0x80u: return 1u;
	case 0x40u: return 2u;
	case 0x20u: return 3u;
	case 0x10u: return 4u;
	case 0x08u: return 5u;
	case 0x04u: return 6u;
	case 0x02u: return 7u;
	case 0x01u: return 8u;
	default: return 0u;
	}
}

static inline int xgd_read_dpcd_caps(const struct xg_extdp_ops *o, xg_u32 tc,
				     int tbt, struct xg_extdp_ctx *c)
{
	if (xgd_dpcd_rd(o, tc, tbt, 0x000u, c->dpcd_raw, 16) != 16 || c->dpcd_raw[1] == 0u)
		return -1;
	xgd_copy(c->dpcd, c->dpcd_raw, 16u);
	c->dpcd_ext_present = 0u;
	xgd_zero(c->dpcd_ext, 16u);
	if (c->dpcd_raw[14] & 0x80u) {
		if (xgd_dpcd_rd(o, tc, tbt, 0x2200u, c->dpcd_ext, 16) == 16 &&
		    c->dpcd_ext[0] >= c->dpcd_raw[0]) {
			c->dpcd_ext_present = 1u;
			xgd_copy(c->dpcd, c->dpcd_ext, 16u);
		}
	}
	return 0;
}

static inline int xgd_train_phy(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c,
				xg_u32 sel_tc, int tbt, xg_u32 dp_tp_base,
				int phy_idx, xg_u8 train[4])
{
	xg_u32 pat_reg, lane_reg, st_reg, adj_off, eq_tp_pat;
	int st_len, i, lane, cr_ok = 0, eq_ok = 0;
	int is_source_link = (!c->lttpr_nt || c->lttpr_count == 0u ||
			      phy_idx == (int)c->lttpr_count - 1);
	xg_u8 eq_dpcd_pat, cfg[5], st[6] = { 0u, 0u, 0u, 0u, 0u, 0u };

	if (phy_idx < 0) {
		pat_reg = 0x102u;
		lane_reg = 0x103u;
		st_reg = 0x202u;
		st_len = 6;
		adj_off = 4u;
	} else {
		xg_u32 base = 0xF0010u + 0x50u * (xg_u32)phy_idx;
		pat_reg = base;
		lane_reg = base + 1u;
		st_reg = base + 0x20u;
		st_len = 5;
		adj_off = 3u;
	}

	xg_u32 p1k = (c->pipe_idx == 2u) ? 0x1000u : 0u;
	train[0] = train[1] = train[2] = train[3] = 0u;
	if (is_source_link)
		xgd_c20_set_signal_levels(o, c, train);

	xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | XGD_DP_TP_PAT1);
	(void)xgd_rd(o, XGD_DP_TP_CTL_B + p1k);

	for (i = 0; i < 10; i++) {
		if (!xgd_port_alive(o, sel_tc, c->tc_mode))
			return XGD_E_UNPLUGGED;
		if (i == 0) {
			cfg[0] = 0x21u;
			xgd_copy(&cfg[1], train, c->lanes);
			(void)xgd_dpcd_wr(o, sel_tc, tbt, pat_reg, cfg, (int)c->lanes + 1);
		} else {
			if (is_source_link)
				xgd_c20_set_signal_levels(o, c, train);
			(void)xgd_dpcd_wr(o, sel_tc, tbt, lane_reg, train, (int)c->lanes);
		}
		if (o->delay_us) o->delay_us(o->ctx, 500u);
		if (xgd_dpcd_rd(o, sel_tc, tbt, st_reg, st, st_len) != st_len)
			continue;
		if (c->lanes == 4u ? ((st[0] & 0x11u) == 0x11u && (st[1] & 0x11u) == 0x11u) :
		    c->lanes == 2u ? ((st[0] & 0x11u) == 0x11u) :
				     ((st[0] & 0x01u) == 0x01u)) {
			cr_ok = 1;
			break;
		}
		for (lane = 0; lane < 4; lane++) {
			xg_u8 adj = (lane < 2) ? (xg_u8)(st[adj_off] >> (4 * lane)) :
						 (xg_u8)(st[adj_off + 1u] >> (4 * (lane - 2)));
			xg_u8 sw = adj & 3u, pe = (adj >> 2) & 3u;
			if (pe > 3u - sw) pe = (xg_u8)(3u - sw);
			train[lane] = (xg_u8)(sw | (sw == 3u ? 4u : 0u) | ((xg_u32)pe << 3) | (pe == 3u ? 32u : 0u));
		}
	}
	if (!cr_ok)
		return XGD_E_TRAIN_CR;

	if (phy_idx >= 0) {
		eq_tp_pat = XGD_DP_TP_PAT4;
		eq_dpcd_pat = 0x07u;
		c->eq_pat_used = 4u;
	} else if (c->eqp_override == 2) {
		eq_tp_pat = XGD_DP_TP_PAT2;
		eq_dpcd_pat = 0x22u;
		c->eq_pat_used = 2u;
	} else if (c->eqp_override == 3) {
		eq_tp_pat = XGD_DP_TP_PAT3;
		eq_dpcd_pat = 0x23u;
		c->eq_pat_used = 3u;
	} else if (c->eqp_override == 4) {
		eq_tp_pat = XGD_DP_TP_PAT4;
		eq_dpcd_pat = 0x07u;
		c->eq_pat_used = 4u;
	} else if (c->dpcd[0] >= 0x14u && (c->dpcd[3] & 0x80u)) {
		eq_tp_pat = XGD_DP_TP_PAT4;
		eq_dpcd_pat = 0x07u;
		c->eq_pat_used = 4u;
	} else if (c->dpcd[0] >= 0x12u && (c->dpcd[2] & 0x40u)) {
		eq_tp_pat = XGD_DP_TP_PAT3;
		eq_dpcd_pat = 0x23u;
		c->eq_pat_used = 3u;
	} else {
		eq_tp_pat = XGD_DP_TP_PAT2;
		eq_dpcd_pat = 0x22u;
		c->eq_pat_used = 2u;
	}
	xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | eq_tp_pat);
	(void)xgd_rd(o, XGD_DP_TP_CTL_B + p1k);
	for (i = 0; i < 6; i++) {
		if (!xgd_port_alive(o, sel_tc, c->tc_mode))
			return XGD_E_UNPLUGGED;
		if (i == 0) {
			cfg[0] = eq_dpcd_pat;
			xgd_copy(&cfg[1], train, c->lanes);
			(void)xgd_dpcd_wr(o, sel_tc, tbt, pat_reg, cfg, (int)c->lanes + 1);
		} else {
			if (is_source_link)
				xgd_c20_set_signal_levels(o, c, train);
			(void)xgd_dpcd_wr(o, sel_tc, tbt, lane_reg, train, (int)c->lanes);
		}
		{
			xg_u32 eq_ms = (phy_idx < 0 && (c->dpcd[14] & 0x7Fu) >= 4u) ? 16u : 10u;
			if (o->sleep_ms) o->sleep_ms(o->ctx, eq_ms);
			else if (o->delay_us) o->delay_us(o->ctx, eq_ms * 1000u);
		}
		if (xgd_dpcd_rd(o, sel_tc, tbt, st_reg, st, st_len) != st_len)
			continue;
		if (c->lanes == 4u ? (st[0] == 0x77u && st[1] == 0x77u && (st[2] & 0x01u)) :
		    c->lanes == 2u ? (st[0] == 0x77u && (st[2] & 0x01u)) :
				     ((st[0] & 0x07u) == 0x07u && (st[2] & 0x01u))) {
			eq_ok = 1;
			break;
		}
		for (lane = 0; lane < 4; lane++) {
			xg_u8 adj = (lane < 2) ? (xg_u8)(st[adj_off] >> (4 * lane)) :
						 (xg_u8)(st[adj_off + 1u] >> (4 * (lane - 2)));
			xg_u8 sw = adj & 3u, pe = (adj >> 2) & 3u;
			if (pe > 3u - sw) pe = (xg_u8)(3u - sw);
			train[lane] = (xg_u8)(sw | (sw == 3u ? 4u : 0u) | ((xg_u32)pe << 3) | (pe == 3u ? 32u : 0u));
		}
	}
	if (!eq_ok)
		return XGD_E_TRAIN_EQ;
	if (phy_idx >= 0)
		(void)xgd_dpcd_wr1(o, sel_tc, tbt, pat_reg, 0x00u);
	return 0;
}

/* ---------- Full Stage 1/2 Bring-up ---------- */

static inline void xgd_stop_train_seq(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c,
				      xg_u32 sel_tc, int tbt, xg_u32 dp_tp_base, int use_idle)
{
	xg_u32 p1k = (c->pipe_idx == 2u) ? 0x1000u : 0u;
	if (use_idle) {
		xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | XGD_DP_TP_IDLE);
		c->idle_done_ok = (xgd_wait_mask(o, XGD_DP_TP_STATUS_B + p1k, XGD_DP_TP_IDLE_DONE,
						 XGD_DP_TP_IDLE_DONE, 2000u) == 0) ? 1u : 0u;
		c->tp_stat_idle = xgd_rd(o, XGD_DP_TP_STATUS_B + p1k);
		(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x102u, 0x00u);
		xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | XGD_DP_TP_NORMAL);
		(void)xgd_rd(o, XGD_DP_TP_CTL_B + p1k);
	} else {
		c->idle_done_ok = 2u;
		c->tp_stat_idle = 0u;
		xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | XGD_DP_TP_NORMAL);
		(void)xgd_rd(o, XGD_DP_TP_CTL_B + p1k);
		(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x102u, 0x00u);
	}
}

static inline int xgd_enable_ex(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c,
				int tc_override, xg_u32 surf_ggtt, xg_u32 buf_capacity,
				int opt_mode_idx, const struct xg_extdp_opts *opt)
{
	struct xg_extdp_opts dopt;
	struct xg_extdp_probe_report rep;
	struct xg_extdp_wm_level wm[XGD_WM_LEVELS];
	xg_u32 tc, sel_tc = XGD_MAX_TC_PORTS;
	xg_u8 sel_mode = XGD_MODE_NONE;
	xg_u8 train[4] = { 0u, 0u, 0u, 0u };
	xg_u8 burst2[2];
	xg_u32 data_m = 0, data_n = 0, link_m = 0, link_n = 0;
	xg_u32 htot, vtot, hss, vss, func_ctl, dp_tp_base, dc, bpc, bpp, enh;
	xg_u32 pi = 0u, p1k = 0u, p4 = 0u, p10 = 0u, p100 = 0u, p200 = 0u, p800 = 0u;
	int i, rc, tbt = 0;

	if (opt) {
		dopt = *opt;
	} else {
		xgd_zero(&dopt, sizeof(dopt));
		dopt.rev_override = -1;
		dopt.lttpr_override = -1;
		dopt.eqp_override = -1;
		dopt.msa_sync = 1;
		dopt.bpc = 8;
	}

	bpc = (dopt.bpc == 10) ? 10u : 8u;
	bpp = bpc * 3u;

	if (c->active)
		return XGD_E_BUSY;
	if (!surf_ggtt || !buf_capacity)
		return XGD_E_ARG;

	xgd_zero(c, sizeof(*c));
	c->surf_ggtt = surf_ggtt & ~0xFFFu;
	c->buf_capacity = buf_capacity;
	c->eqp_override = dopt.eqp_override;
	c->ssc_enabled = dopt.ssc_enable ? 1u : 0u;
	c->pa_parity_used = dopt.pa_parity ? 1u : 0u;
	c->vblank_vactive = (dopt.vblank_vactive || dopt.pa_parity) ? 1u : 0u;
	c->ctx_lat_used = (dopt.ctx_lat || dopt.pa_parity) ? 1u : 0u;
	c->msa_sync_used = (dopt.msa_sync == 0) ? 0u : 1u;
	c->bpc_used = (xg_u8)bpc;
	c->tp_order_used = (dopt.tp_order >= 0 && dopt.tp_order <= 3) ? (xg_u8)dopt.tp_order : 0u;
	c->no_enh_used = dopt.no_enhanced ? 1u : 0u;
	c->ign_msa_used = dopt.ign_msa ? 1u : 0u;
	c->tu_used = (dopt.tu_size >= 32 && dopt.tu_size <= 64) ? (xg_u8)dopt.tu_size : 64u;
	c->no_d3_used = dopt.no_d3_teardown ? 1u : 0u;
	c->pipe_idx = dopt.use_pipe_c ? 2u : 1u;
	c->no_plane_used = dopt.no_plane ? 1u : 0u;
	c->dbox_pa_used = dopt.dbox_pa ? 1u : 0u;
	c->wm0_only_used = (dopt.wm0_only >= 0 && dopt.wm0_only <= 2) ? (xg_u8)dopt.wm0_only : 0u;
	c->plane_pa_used = dopt.plane_pa ? 1u : 0u;
	pi = (c->pipe_idx == 2u) ? 1u : 0u;
	p1k = pi * 0x1000u; p4 = pi * 4u; p10 = pi * 0x10u;
	p100 = pi * 0x100u; p200 = pi * 0x200u; p800 = pi * 0x800u;

	/* 1. Choose TC port (prefer DP-Alt over TBT-Alt when auto-detecting) */
	xgd_probe_ro(o, 0, 0, &rep);
	c->cdclk_khz = rep.cdclk_khz;
	if (tc_override >= 0 && tc_override < (int)XGD_MAX_TC_PORTS) {
		sel_tc = (xg_u32)tc_override;
		sel_mode = rep.tc[sel_tc].mode;
		if (sel_mode == XGD_MODE_NONE)
			sel_mode = XGD_MODE_DP_ALT;
	} else {
		for (tc = 0; tc < XGD_MAX_TC_PORTS; tc++) {
			if (rep.tc[tc].mode == XGD_MODE_DP_ALT || rep.tc[tc].mode == XGD_MODE_LEGACY) {
				sel_tc = tc;
				sel_mode = rep.tc[tc].mode;
				break;
			}
		}
		if (sel_tc == XGD_MAX_TC_PORTS) {
			for (tc = 0; tc < XGD_MAX_TC_PORTS; tc++) {
				if (rep.tc[tc].mode == XGD_MODE_TBT_ALT) {
					sel_tc = tc;
					sel_mode = XGD_MODE_TBT_ALT;
					break;
				}
			}
		}
	}
	if (sel_tc >= XGD_MAX_TC_PORTS) {
		c->last_err = XGD_E_NO_PORT;
		return XGD_E_NO_PORT;
	}
	c->tc = (xg_u8)sel_tc;
	c->tc_mode = sel_mode;
	tbt = (sel_mode == XGD_MODE_TBT_ALT);
	if (dopt.rev_override >= 0)
		c->lane_reversal = dopt.rev_override ? 1u : 0u;
	else
		c->lane_reversal = ((dopt.vbt_rev_mask & (1u << sel_tc)) ||
				    (xgd_rd(o, XGD_DDI_BUF_CTL(sel_tc)) & XGD_DDI_BUF_PORT_REVERSAL)) ? 1u : 0u;

	/* 2. Connect TC PHY (Display 14 uses TCSS_POWER_REQUEST; only poke PCODE 0x26 if TCSS reads 0xFFFFFFFF) */
	if (xgd_rd(o, XGD_TCSS_DDI_STATUS(sel_tc)) == 0xFFFFFFFFu) {
		if (xgd_pcode_tccold(o, 1) != 0)
			return xgd_fail(o, c, XGD_E_TCCOLD);
		c->done |= XGD_D_TCCOLD;
	}

	if (tbt) {
		c->max_tc_lanes = 4u;
		c->owned_lane_mask = 3u;
		xgd_rmw(o, XGD_PORT_BUF_CTL1(sel_tc), 0u, XGD_PB1_IO_SELECT_TBT);
		c->done |= XGD_D_IO_TBT;
	} else {
		xg_u32 fia = sel_tc / 2u, fia_idx = sel_tc % 2u, pa1;
		xgd_rmw(o, XGD_PORT_BUF_CTL1(sel_tc), XGD_PB1_IO_SELECT_TBT, XGD_PB1_TCSS_PWR_REQ);
		c->done |= XGD_D_TCSS_PWR;
		if (xgd_wait_mask(o, XGD_TCSS_DDI_STATUS(sel_tc), XGD_TCSS_READY, XGD_TCSS_READY, 5000u) != 0)
			return xgd_fail(o, c, XGD_E_TCSS_PWR);
		if (xgd_wait_mask(o, XGD_PORT_BUF_CTL1(sel_tc), XGD_PB1_TCSS_PWR_STATE, XGD_PB1_TCSS_PWR_STATE, 5000u) != 0)
			return xgd_fail(o, c, XGD_E_TCSS_PWR);
		xgd_rmw(o, XGD_PORT_BUF_CTL1(sel_tc), 0u, XGD_PB1_TC_PHY_OWNERSHIP);
		c->done |= XGD_D_OWNERSHIP;
		pa1 = xgd_rd(o, XGD_DFLEXPA1(fia));
		c->pin_assign = (pa1 == 0xFFFFFFFFu) ? 0u : (xg_u8)((pa1 >> (4u * fia_idx)) & 0xFu);
		if (c->pin_assign == 0u) {
			xg_u32 tcss = xgd_rd(o, XGD_TCSS_DDI_STATUS(sel_tc));
			if (tcss != 0xFFFFFFFFu)
				c->pin_assign = (xg_u8)((tcss >> 25) & 0xFu);
		}
		c->max_tc_lanes = xgd_pin_to_max_lanes(c->pin_assign);
		if (c->max_tc_lanes == 0u) {
			/* Fallback: legacy or firmware-preassigned DP port */
			if (sel_mode == XGD_MODE_LEGACY)
				c->max_tc_lanes = 4u;
			else
				return xgd_fail(o, c, XGD_E_OWNERSHIP);
		}
		/* Pin Assignment D (2 lanes): display owns ONLY lane 0; lane 1 belongs to USB3! */
		c->owned_lane_mask = (c->max_tc_lanes > 2u) ? 3u : 1u;
		if (!xgd_port_alive(o, sel_tc, c->tc_mode))
			return xgd_fail(o, c, XGD_E_UNPLUGGED);
	}

	/* 3. Power Wells (PW_1, PW_2, PW_B) + AUX */
	if (!(xgd_rd(o, XGD_PWR_WELL_CTL2) & XGD_PW1_ST)) {
		xgd_rmw(o, XGD_PWR_WELL_CTL2, 0u, XGD_PW1_REQ);
		if (xgd_wait_mask(o, XGD_PWR_WELL_CTL2, XGD_PW1_ST, XGD_PW1_ST, 5000u) != 0 ||
		    xgd_wait_mask(o, XGD_FUSE_STATUS, XGD_FUSE_PG1, XGD_FUSE_PG1, 5000u) != 0)
			return xgd_fail(o, c, XGD_E_POWER);
	}
	if (!(xgd_rd(o, XGD_PWR_WELL_CTL2) & XGD_PW2_ST)) {
		xgd_rmw(o, XGD_PWR_WELL_CTL2, 0u, XGD_PW2_REQ);
		if (xgd_wait_mask(o, XGD_PWR_WELL_CTL2, XGD_PW2_ST, XGD_PW2_ST, 5000u) != 0 ||
		    xgd_wait_mask(o, XGD_FUSE_STATUS, XGD_FUSE_PG2, XGD_FUSE_PG2, 5000u) != 0)
			return xgd_fail(o, c, XGD_E_POWER);
	}
	{
		xg_u32 pw_req = (c->pipe_idx == 2u) ? XGD_PWC_REQ : XGD_PWB_REQ;
		xg_u32 pw_st = (c->pipe_idx == 2u) ? XGD_PWC_ST : XGD_PWB_ST;
		xg_u32 fuse_pg = (c->pipe_idx == 2u) ? XGD_FUSE_PGC : XGD_FUSE_PGB;
		if (!(xgd_rd(o, XGD_PWR_WELL_CTL2) & pw_st)) {
			xgd_rmw(o, XGD_PWR_WELL_CTL2, 0u, pw_req);
			c->done |= XGD_D_PWB;
			c->we_enabled_pwb = 1u;
			if (xgd_wait_mask(o, XGD_PWR_WELL_CTL2, pw_st, pw_st, 5000u) != 0 ||
			    xgd_wait_mask(o, XGD_FUSE_STATUS, fuse_pg, fuse_pg, 5000u) != 0)
				return xgd_fail(o, c, XGD_E_POWER);
		}
	}
	if (xgd_aux_power(o, sel_tc, 1) != 0)
		return xgd_fail(o, c, XGD_E_AUX);
	c->done |= XGD_D_AUX;
	c->we_enabled_aux = 1u;

	dc = xgd_rd(o, XGD_DC_STATE_EN);
	if (dc & (XGD_HOLD_PHY_PG1_LATCH | XGD_HOLD_PHY_CLKREQ_PG1_LATCH | 0x3u))
		xgd_wr(o, XGD_DC_STATE_EN,
		       dc & ~(XGD_HOLD_PHY_PG1_LATCH | XGD_HOLD_PHY_CLKREQ_PG1_LATCH | 0x3u));

	/* 4. DP 2.0 LTTPR probe (0xF0000), DPCD caps (base + extended 0x2200), Source OUI, D0 wake, LTTPR init, EDID, mode selection */
	{
		xg_u8 lttpr_probe = 0u;
		(void)xgd_dpcd_rd(o, sel_tc, tbt, 0xF0000u, &lttpr_probe, 1);
	}
	if (xgd_read_dpcd_caps(o, sel_tc, tbt, c) != 0)
		return xgd_fail(o, c, XGD_E_DPCD);
	{
		static const xg_u8 oui[3] = { 0x00u, 0xAAu, 0x01u };
		int pwr_ok = 0;
		(void)xgd_dpcd_wr(o, sel_tc, tbt, 0x300u, oui, 3);
		for (i = 0; i < 3; i++) {
			if (xgd_dpcd_wr1(o, sel_tc, tbt, 0x600u, 0x01u) == 1) {
				pwr_ok = 1;
				break;
			}
			if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
			else if (o->delay_us) o->delay_us(o->ctx, 1000u);
		}
		if (!pwr_ok)
			return xgd_fail(o, c, XGD_E_DPCD);
	}
	c->done |= XGD_D_SINK_PWR;
	{
		xg_u8 mstm = 0u;
		(void)xgd_dpcd_rd(o, sel_tc, tbt, 0x060u, &c->dpcd_dsc_cap, 1);
		(void)xgd_dpcd_rd(o, sel_tc, tbt, 0x090u, &c->dpcd_fec_cap, 1);
		(void)xgd_dpcd_rd(o, sel_tc, tbt, 0x160u, &c->dpcd_dsc_pre, 1);
		(void)xgd_dpcd_rd(o, sel_tc, tbt, 0x120u, &c->dpcd_fec_pre, 1);
		if ((c->dpcd_dsc_cap & 1u) && c->dpcd_dsc_pre != 0u)
			(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x160u, 0x00u);
		if ((c->dpcd_fec_cap & 1u) && c->dpcd_fec_pre != 0u)
			(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x120u, 0x00u);
		if (xgd_dpcd_rd(o, sel_tc, tbt, 0x021u, &mstm, 1) == 1 && (mstm & 1u))
			(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x111u, 0x00u);
	}
	if (xgd_dpcd_rd(o, sel_tc, tbt, 0xF0000u, c->lttpr_caps, 6) == 6 &&
	    c->lttpr_caps[0] >= 0x14u) {
		xg_u8 cnt = xgd_lttpr_decode_count(c->lttpr_caps[2]);
		if (cnt > 0u) {
			(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0xF0003u, 0x55u);
			if (dopt.lttpr_override == 0) {
				c->lttpr_count = 0u;
				c->lttpr_nt = 0u;
				c->lttpr_caps[3] = 0x55u;
			} else if (xgd_dpcd_wr1(o, sel_tc, tbt, 0xF0003u, 0xAAu) == 1) {
				c->lttpr_count = cnt;
				c->lttpr_nt = 1u;
				c->lttpr_caps[3] = 0xAAu;
			} else {
				(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0xF0003u, 0x55u);
				c->lttpr_caps[3] = 0x55u;
			}
			(void)xgd_read_dpcd_caps(o, sel_tc, tbt, c);
			if (c->lttpr_caps[1] != 0u && c->lttpr_caps[1] < c->dpcd[1])
				c->dpcd[1] = c->lttpr_caps[1];
			if ((c->lttpr_caps[4] & 0x1Fu) != 0u &&
			    (c->lttpr_caps[4] & 0x1Fu) < (c->dpcd[2] & 0x1Fu))
				c->dpcd[2] = (xg_u8)((c->dpcd[2] & ~0x1Fu) | (c->lttpr_caps[4] & 0x1Fu));
		}
	}
	if (xgd_edid_read(o, sel_tc, tbt, c->edid, &c->edid_len) != 0)
		return xgd_fail(o, c, XGD_E_EDID);
	if (xgd_parse_edid(c->edid, c->edid_len, &c->modes) != 0)
		return xgd_fail(o, c, XGD_E_EDID);
	if (xgd_pick_mode_ex(c, opt_mode_idx, bpp, (xg_u32)(dopt.rate_khz > 0 ? dopt.rate_khz : 0),
			     &c->active_mode, &c->mode_idx,
			     &c->link_rate_khz, &c->lanes) != 0)
		return xgd_fail(o, c, XGD_E_MODE);
	c->pitch = ((xg_u32)c->active_mode.hactive * 4u + 63u) & ~63u;
	if (!xgd_port_alive(o, sel_tc, c->tc_mode))
		return xgd_fail(o, c, XGD_E_UNPLUGGED);

	/* 5. DBUF Slice 2+3, MBUS unjoin (if needed), Pipe B WM, PMDemand */
	xgd_read_mtl_latencies(o, rep.latency);
	if (xgd_prepare_dbuf_and_mbus(o, c, rep.latency, wm) != 0)
		return xgd_fail(o, c, XGD_E_WM);

	/* 6. PLL enable (C20 for DP-Alt/Legacy, TBT PLL for TBT-Alt) */
	c->done |= XGD_D_PLL;
	if ((tbt ? xgd_tbt_program_pll(o, c) : xgd_c20_program_pll(o, c)) != 0)
		return xgd_fail(o, c, XGD_E_PLL);
	if (!xgd_port_alive(o, sel_tc, c->tc_mode))
		return xgd_fail(o, c, XGD_E_UNPLUGGED);

	/* 7. TRANS_CLK_SEL_B/C (uses PHY = 5 + tc -> (6 + tc) << 28), FUNC_CTL_B/C (uses PORT = 3 + tc -> (4 + tc) << 27), DP_TP, D2D, DDI */
	xgd_wr(o, XGD_TRANS_CLK_SEL_B + p4, (6u + sel_tc) << 28);
	c->done |= XGD_D_TRANSCLK;

	c->port_sel_used = (dopt.port_sel_ovr >= 2 && dopt.port_sel_ovr <= 7) ?
			   (xg_u8)dopt.port_sel_ovr : (xg_u8)(4u + sel_tc);
	enh = (!c->no_enh_used && (c->dpcd[2] & 0x80u)) ? 1u : 0u;
	func_ctl = ((xg_u32)c->port_sel_used << 27) | (2u << 24) |
		   ((bpc == 10u) ? (1u << 20) : 0u) |
		   (c->active_mode.hpos ? XGD_BIT(16) : 0u) |
		   (c->active_mode.vpos ? XGD_BIT(17) : 0u) |
		   (((xg_u32)c->lanes - 1u) << 1);
	xgd_wr(o, XGD_TRANS_DP2_CTL_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_DDI_FUNC_CTL2_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_DDI_FUNC_CTL_B + p1k, func_ctl);
	c->done |= XGD_D_TRANSFUNC;

	dp_tp_base = XGD_DP_TP_ENABLE | (enh ? XGD_DP_TP_ENHANCED : 0u);
	xgd_wr(o, XGD_DP_TP_CTL_B + p1k, dp_tp_base | XGD_DP_TP_PAT1);
	(void)xgd_rd(o, XGD_DP_TP_CTL_B + p1k);
	c->done |= XGD_D_DP_TP;

	xgd_rmw(o, XGD_PORT_BUF_CTL1(sel_tc), 0u, XGD_PB1_D2D_ENABLE);
	c->done |= XGD_D_D2D;
	if (xgd_wait_mask(o, XGD_PORT_BUF_CTL1(sel_tc), XGD_PB1_D2D_STATE, XGD_PB1_D2D_STATE, 2000u) != 0)
		return xgd_fail(o, c, XGD_E_DDI);

	xgd_c20_set_signal_levels(o, c, train);
	xgd_rmw(o, XGD_PORT_BUF_CTL1(sel_tc),
		XGD_PB1_PORT_WIDTH_MASK | XGD_PB1_DATA_WIDTH_MASK | XGD_PB1_PORT_REVERSAL,
		(xgd_mtl_port_width(c->lanes) << 1) | XGD_PB1_DATA_10BIT |
		(c->lane_reversal ? XGD_PB1_PORT_REVERSAL : 0u));

	xgd_wr(o, XGD_DDI_BUF_CTL(sel_tc),
	       XGD_DDI_BUF_ENABLE | (((xg_u32)c->lanes - 1u) << 1) |
	       (c->lane_reversal ? XGD_DDI_BUF_PORT_REVERSAL : 0u));
	(void)xgd_rd(o, XGD_DDI_BUF_CTL(sel_tc));
	c->done |= XGD_D_DDI_BUF;
	if (xgd_wait_mask(o, XGD_PORT_BUF_CTL1(sel_tc), XGD_PB1_PHY_IDLE, 0u, 2000u) != 0)
		return xgd_fail(o, c, XGD_E_DDI);

	/* 8. DP 1.4 Link Training (optional LTTPR PHYs -> DPRX -> Idle -> Normal) */
	burst2[0] = (xg_u8)((c->ssc_enabled ? 0x10u : 0x00u) | (c->ign_msa_used ? 0x80u : 0x00u));
	burst2[1] = 0x01u;
	(void)xgd_dpcd_wr(o, sel_tc, tbt, 0x107u, burst2, 2);
	burst2[0] = (xg_u8)(c->link_rate_khz / 27000u);
	burst2[1] = (xg_u8)(c->lanes | (enh ? 0x80u : 0u));
	(void)xgd_dpcd_wr(o, sel_tc, tbt, 0x100u, burst2, 2);
	{
		xg_u8 coding = 0u;
		if (xgd_dpcd_rd(o, sel_tc, tbt, 0x108u, &coding, 1) != 1 || coding != 0x01u)
			(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x108u, 0x01u);
	}

	if (c->lttpr_nt && c->lttpr_count > 0u) {
		for (i = (int)c->lttpr_count - 1; i >= 0; i--) {
			rc = xgd_train_phy(o, c, sel_tc, tbt, dp_tp_base, i, train);
			if (rc != 0)
				return xgd_fail(o, c, rc);
			if (i == (int)c->lttpr_count - 1)
				xgd_copy(c->lttpr_train_byte, train, 4u);
		}
		{
			xg_u8 coding = 0u;
			if (xgd_dpcd_rd(o, sel_tc, tbt, 0x108u, &coding, 1) != 1 || coding != 0x01u)
				(void)xgd_dpcd_wr1(o, sel_tc, tbt, 0x108u, 0x01u);
		}
	}
	rc = xgd_train_phy(o, c, sel_tc, tbt, dp_tp_base, -1, train);
	if (rc != 0)
		return xgd_fail(o, c, rc);
	c->cr_ok = 1u;
	c->eq_ok = 1u;
	xgd_copy(c->train_byte, train, 4u);

	/* Stop training per tp_order (0=IDLE+N pre-trans, 1=N pre-trans, 2/3=post-trans) */
	if (c->tp_order_used == 0u || c->tp_order_used == 1u)
		xgd_stop_train_seq(o, c, sel_tc, tbt, dp_tp_base, c->tp_order_used == 0u);

	/* 9. Display 14 Transcoder B timing, M/N, Pipe B, enable transcoder BEFORE Plane 1B */
	htot = (xg_u32)c->active_mode.hactive + c->active_mode.hblank;
	vtot = (xg_u32)c->active_mode.vactive + c->active_mode.vblank;
	hss = (xg_u32)c->active_mode.hactive + c->active_mode.hso;
	vss = (xg_u32)c->active_mode.vactive + c->active_mode.vso;
	xgd_reduce_mn(&data_m, &data_n, xgd_required_kbps(c->active_mode.clock_khz, bpp),
		      c->link_rate_khz * c->lanes, 0x8000000u);
	xgd_reduce_mn(&link_m, &link_n, c->active_mode.clock_khz, c->link_rate_khz, 0x80000u);

	c->done |= XGD_D_PIPE;
	xgd_wr(o, XGD_PLANE_CTL_1_B + p1k, 0u);
	xgd_wr(o, XGD_PLANE_SURF_1_B + p1k, 0u);
	xgd_wr(o, XGD_CUR_CTL_B + p1k, 0u);
	xgd_wr(o, XGD_CUR_BUF_CFG_B + p1k, 0u);
	xgd_wr(o, XGD_PS_1B_CTRL + p800, 0u);
	xgd_wr(o, XGD_PS_2B_CTRL + p800, 0u);

	xgd_wr(o, XGD_PIPE_SRCSZ_B + p1k, (((xg_u32)c->active_mode.hactive - 1u) << 16) |
					  ((xg_u32)c->active_mode.vactive - 1u));
	xgd_wr(o, XGD_PIPE_MISC2_B + p1k, c->pa_parity_used ? 0x00008000u : 0u);
	xgd_wr(o, XGD_PIPE_MISC_B + p1k,
	       (c->pa_parity_used ? 0x01000000u : XGD_PIPE_MISC_ROUND_TRUNC) |
	       ((bpc == 10u) ? (1u << 5) : 0u));
	xgd_wr(o, XGD_SKL_BOTTOM_COLOR_B + p1k, c->no_plane_used ? XGD_SKL_BOTTOM_RED : 0u);
	xgd_wr(o, XGD_PIPE_CHICKEN_B + p1k, c->pa_parity_used ? 0x40000000u : XGD_PIPE_CHICKEN_MTL);
	xgd_wr(o, XGD_GAMMA_MODE_B + p800, c->plane_pa_used ? 0x20000000u : 0u);
	xgd_wr(o, XGD_PIPE_CSC_MODE_B + p100, c->plane_pa_used ? 0x20000000u : 0u);

	xgd_wr(o, XGD_DATA_M1_B + p1k, (((xg_u32)c->tu_used - 1u) << 25) | data_m);
	xgd_wr(o, XGD_DATA_N1_B + p1k, data_n);
	xgd_wr(o, XGD_LINK_M1_B + p1k, link_m);
	xgd_wr(o, XGD_LINK_N1_B + p1k, link_n);

	/* Display 13/14: TRANS_SET_CONTEXT_LATENCY configures pipe vblank start; VBLANK_START=1-1=0 */
	xgd_wr(o, XGD_TRANS_SET_CONTEXT_LATENCY_B + p1k, (xg_u32)c->ctx_lat_used);
	xgd_wr(o, XGD_TRANS_VSYNCSHIFT_B + p1k, 0u);
	xgd_wr(o, XGD_HTOTAL_B + p1k, ((htot - 1u) << 16) | ((xg_u32)c->active_mode.hactive - 1u));
	xgd_wr(o, XGD_HBLANK_B + p1k, ((htot - 1u) << 16) | ((xg_u32)c->active_mode.hactive - 1u));
	xgd_wr(o, XGD_HSYNC_B + p1k, ((hss + c->active_mode.hsw - 1u) << 16) | (hss - 1u));
	xgd_wr(o, XGD_VTOTAL_B + p1k, ((vtot - 1u) << 16) | ((xg_u32)c->active_mode.vactive - 1u));
	xgd_wr(o, XGD_VBLANK_B + p1k, ((vtot - 1u) << 16) |
				      (c->vblank_vactive ? ((xg_u32)c->active_mode.vactive - 1u) : 0u));
	xgd_wr(o, XGD_VSYNC_B + p1k, ((vss + c->active_mode.vsw - 1u) << 16) | (vss - 1u));
	c->pre_vrr_vmax = xgd_rd(o, XGD_TRANS_VRR_VMAX_B + p1k);
	c->pre_vrr_vmin = xgd_rd(o, XGD_TRANS_VRR_VMIN_B + p1k);
	c->pre_vrr_flip = xgd_rd(o, XGD_TRANS_VRR_FLIPLINE_B + p1k);
	c->pre_trans_push = xgd_rd(o, XGD_TRANS_PUSH_B + p1k);
	xgd_wr(o, XGD_TRANS_VRR_VMAX_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_VRR_VMIN_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_VRR_FLIPLINE_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_PUSH_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_VRR_CTL_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_MULT_B + p1k, 0u);
	xgd_wr(o, XGD_TRANS_MSA_MISC_B + p1k,
	       (c->msa_sync_used ? 0x01u : 0x00u) | ((bpc == 10u) ? 0x40u : 0x20u));
	xgd_wr(o, XGD_VIDEO_DIP_CTL_B + p1k, 0u);
	xgd_wr(o, XGD_DSS_CTL1_B + p200, 0u);
	xgd_wr(o, XGD_DSS_CTL2_B + p200, 0u);
	xgd_rmw(o, XGD_AUD_DP2_CTRL_B + p100, XGD_AUD_SDP_SPLIT_EN, 0u);
	xgd_wr(o, XGD_WM_LINETIME_B + p4, xgd_linetime_val(c->active_mode.clock_khz, htot));
	if (c->pa_parity_used)
		xgd_rmw(o, XGD_MTL_CHICKEN_TRANS_B + p1k, (3u << 27) | XGD_BIT(15), XGD_BIT(4));
	else
		xgd_rmw(o, XGD_MTL_CHICKEN_TRANS_B + p1k, (3u << 27) | XGD_BIT(4), XGD_BIT(15));
	xgd_wr(o, XGD_TRANS_CONF_B + p1k, 0u);
	(void)xgd_rd(o, XGD_TRANS_CONF_B + p1k);
	/* Clear stale Pipe B/C FIFO underrun sticky bit (W1C) */
	xgd_wr(o, XGD_DE_PIPE_IIR_B + p10, XGD_BIT(31));

	/* Enable Transcoder B/C FIRST before arming Plane 1 */
	xgd_wr(o, XGD_TRANS_DDI_FUNC_CTL_B + p1k, func_ctl | XGD_BIT(31));
	(void)xgd_rd(o, XGD_TRANS_DDI_FUNC_CTL_B + p1k);
	xgd_wr(o, XGD_TRANS_CONF_B + p1k, XGD_TRANS_CONF_ENABLE);
	(void)xgd_rd(o, XGD_TRANS_CONF_B + p1k);
	c->done |= XGD_D_TRANSCONF;
	if (xgd_wait_mask(o, XGD_TRANS_CONF_B + p1k, XGD_TRANS_CONF_STATE, XGD_TRANS_CONF_STATE, 50000u) != 0)
		return xgd_fail(o, c, XGD_E_SCANOUT);
	if (c->tp_order_used == 2u || c->tp_order_used == 3u)
		xgd_stop_train_seq(o, c, sel_tc, tbt, dp_tp_base, c->tp_order_used == 2u);

	if (c->no_plane_used) {
		xgd_wr(o, XGD_PLANE_BUF_CFG_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_MIN_BUF_CFG_1_B + p1k, 0u);
		for (i = 0; i < 8; i++)
			xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, 0u);
		xgd_wr(o, XGD_PLANE_WM_SAGV_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_WM_SAGV_TRANS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_WM_TRANS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_CTL_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_SURF_1_B + p1k, 0u);
	} else {
		/* Now configure watermarks & enable Plane 1B/1C */
		xgd_wr(o, XGD_PLANE_BUF_CFG_1_B + p1k, ((c->ddb_end - 1u) << 16) | c->ddb_start);
		xgd_wr(o, XGD_PLANE_MIN_BUF_CFG_1_B + p1k, 0u);
		if (c->wm0_only_used == 1u) {
			xgd_wr(o, XGD_PLANE_WM0_1_B + p1k, xgd_wm_word(&wm[0]));
			for (i = 1; i < 8; i++)
				xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, 0u);
			xgd_wr(o, XGD_PLANE_WM_SAGV_1_B + p1k, 0u);
		} else if (c->wm0_only_used == 2u) {
			xgd_wr(o, XGD_PLANE_WM0_1_B + p1k, xgd_rd(o, XGD_PLANE_WM0_1_A));
			for (i = 1; i < 8; i++)
				xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, 0u);
			xgd_wr(o, XGD_PLANE_WM_SAGV_1_B + p1k, 0u);
		} else {
			for (i = 0; i < XGD_WM_LEVELS; i++)
				xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, xgd_wm_word(&wm[i]));
			for (i = XGD_WM_LEVELS; i < 8; i++)
				xgd_wr(o, XGD_PLANE_WM0_1_B + p1k + 4u * (xg_u32)i, 0u);
			xgd_wr(o, XGD_PLANE_WM_SAGV_1_B + p1k, xgd_wm_word(&wm[0]));
		}
		xgd_wr(o, XGD_PLANE_WM_SAGV_TRANS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_WM_TRANS_1_B + p1k, 0u);

		xgd_wr(o, XGD_PLANE_STRIDE_1_B + p1k, (c->pitch / 64u) & 0xFFFu);
		xgd_wr(o, XGD_PLANE_POS_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_SIZE_1_B + p1k, (((xg_u32)c->active_mode.vactive - 1u) << 16) |
						    ((xg_u32)c->active_mode.hactive - 1u));
		xgd_wr(o, XGD_PLANE_KEYVAL_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_KEYMSK_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_KEYMAX_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_OFFSET_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_AUX_DIST_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_AUX_OFFSET_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_CUS_CTL_1_B + p1k, 0u);
		xgd_wr(o, XGD_PLANE_COLOR_CTL_1_B + p1k, XGD_BIT(13));
		if (c->plane_pa_used) {
			xgd_rmw(o, XGD_PLANE_CHICKEN_1_B + p1k, XGD_PLANE_CHICKEN_DISABLE_DPT, 0u);
			xgd_wr(o, XGD_PLANE_CTL_1_B + p1k, XGD_BIT(31) | (4u << 24) | 0x8u);
		} else {
			xgd_rmw(o, XGD_PLANE_CHICKEN_1_B + p1k, 0u, XGD_PLANE_CHICKEN_DISABLE_DPT);
			xgd_wr(o, XGD_PLANE_CTL_1_B + p1k, XGD_BIT(31) | (4u << 24));
		}
		xgd_wr(o, XGD_PLANE_SURF_1_B + p1k, c->surf_ggtt);
	}

	c->frm_start = xgd_rd(o, XGD_PIPE_FRMCOUNT_B + p1k);
	c->frm_after = c->frm_start;
	for (i = 0; i < 150; i++) {
		c->frm_after = xgd_rd(o, XGD_PIPE_FRMCOUNT_B + p1k);
		if (c->frm_after - c->frm_start >= 2u)
			break;
		if (o->sleep_ms) o->sleep_ms(o->ctx, 1u);
		else if (o->delay_us) o->delay_us(o->ctx, 1000u);
	}
	if (c->frm_after == c->frm_start)
		return xgd_fail(o, c, XGD_E_SCANOUT);
	if (!c->no_plane_used) {
		(void)xgd_build_eld_from_edid(c->edid, c->edid_len, c->modes.name,
					      c->eld, &c->audio_sads,
					      &c->audio_spk_alloc, &c->eld_len);
		if (c->audio_sads > 0u && c->eld_len >= 20u)
			xgd_audio_enable(o, c);
	}
	xgd_read_diag_pipe(o, sel_tc, tbt, 1, c->pipe_idx, &c->post_diag);

	c->active = 1u;
	c->last_err = XGD_OK;
	return XGD_OK;
}

static inline int xgd_enable(const struct xg_extdp_ops *o, struct xg_extdp_ctx *c,
			     int tc_override, xg_u32 surf_ggtt, xg_u32 buf_capacity,
			     int opt_mode_idx)
{
	return xgd_enable_ex(o, c, tc_override, surf_ggtt, buf_capacity, opt_mode_idx, 0);
}

/* ---------- SMPTE color-bar pattern generator (Stage 1 visual check) ---------- */

static inline void xgd_draw_smpte_bars(xg_u32 *fb, xg_u32 w, xg_u32 h, xg_u32 pitch, xg_u32 tc_port)
{
	static const xg_u32 top[7] = {
		0xFFC0C0C0u, 0xFFC0C000u, 0xFF00C0C0u, 0xFF00C000u,
		0xFFC000C0u, 0xFFC00000u, 0xFF0000C0u
	};
	static const xg_u32 mid[7] = {
		0xFF0000C0u, 0xFF101010u, 0xFFC000C0u, 0xFF101010u,
		0xFF00C0C0u, 0xFF101010u, 0xFFC0C0C0u
	};
	xg_u32 dpr = pitch / 4u;
	xg_u32 y, x, b;

	for (y = 0; y < h; y++) {
		xg_u32 *row = fb + (unsigned long)y * dpr;
		for (x = 0; x < w; x++) {
			if (x < 4u || x >= w - 4u || y < 4u || y >= h - 4u) {
				row[x] = 0xFFFFFFFFu;
			} else if (y < (h * 2u) / 3u) {
				row[x] = top[(x * 7u) / w];
			} else if (y < (h * 3u) / 4u) {
				row[x] = mid[(x * 7u) / w];
			} else {
				xg_u32 g = ((x * 255u) / w) & 0xFFu;
				row[x] = 0xFF000000u | (g << 16) | (g << 8) | g;
			}
		}
	}
	/* Top-left white indicator blocks encoding TC port number (1..4 blocks for TC1..TC4) */
	for (b = 0; b < (tc_port + 1u) && b < 4u; b++) {
		xg_u32 x0 = 24u + b * 36u;
		for (y = 24u; y < 56u && y < h; y++) {
			xg_u32 *row = fb + (unsigned long)y * dpr;
			for (x = x0; x < x0 + 24u && x < w; x++)
				row[x] = 0xFF00FF00u;
		}
	}
}

#ifdef __cplusplus
}
#endif
#endif /* _XG_EXTDP_CORE_H_ */
