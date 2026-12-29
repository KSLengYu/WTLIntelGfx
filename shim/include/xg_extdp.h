/* Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT */
/*
 * XeGfx external DP C ABI shared between:
 *   - xkpi/src/i915/xg_display_extdp.c  (i915/MMIO/GGTT side)
 *   - shim/src/xnu/xg_extdp_xnu.cpp     (XNU/sysctl/scanout/nub side)
 *   - kexts/XeGfxExtFB/extfb.cpp        (IOFramebuffer side, via callPlatformFunction)
 */
#ifndef _XG_EXTDP_H_
#define _XG_EXTDP_H_

#include "xg_extdp_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XG_EXTDP_NUB_CLASS	"XeGfxExtDisplay"
#define XG_EXTDP_SCANOUT_BYTES	(36u * 1024u * 1024u)	/* fits up to 3840x2160x4 (31.6 MiB) */

/* callPlatformFunction names on XeGfxExtDisplay nub */
#define XG_EXTDP_FN_GET_INFO	"extdpGetInfo"
#define XG_EXTDP_FN_ENABLE	"extdpEnable"
#define XG_EXTDP_FN_DISABLE	"extdpDisable"
#define XG_EXTDP_FN_SET_MODE	"extdpSetMode"
#define XG_EXTDP_FN_POLL_HPD	"extdpPollHpd"
#define XG_EXTDP_FN_TEST_BARS	"extdpTestBars"
#define XG_EXTDP_FN_I2C		"extdpI2c"
#define XG_EXTDP_FN_AUDIO_WAKE	"extdpAudioWake"

/* Boot-arg modes (debug.xegfx_extdp_mode) */
#define XG_EXTDP_BOOT_OFF	0
#define XG_EXTDP_BOOT_PROBE	1
#define XG_EXTDP_BOOT_ARM	2
#define XG_EXTDP_BOOT_DESKTOP	3

struct xg_extdp_info {
	xg_u32 version;		/* 1 */
	xg_u8 active;
	xg_u8 connected;
	xg_u8 tc;
	xg_u8 tc_mode;		/* XGD_MODE_* */
	xg_u8 lanes;
	xg_u8 max_tc_lanes;
	xg_u8 contiguous;
	xg_u8 pipe_idx;		/* 1 = Pipe B, 2 = Pipe C */
	xg_u32 link_rate_khz;
	xg_u32 width;
	xg_u32 height;
	xg_u32 pitch;
	xg_u32 surf_ggtt;
	xg_u64 scanout_phys;	/* valid physical addr if contiguous, else 0 */
	void *scanout_kva;	/* kernel WC virtual addr */
	void *scanout_md;	/* IOBufferMemoryDescriptor * (for non-contiguous subrange) */
	xg_u64 scanout_bytes;
	xg_u32 edid_len;
	xg_u8 edid[256];
	struct xg_extdp_modes modes;
	xg_u32 active_mode_idx;
	struct xg_extdp_timing active_mode;
};

struct xg_extdp_mode_req {
	int tc_override;	/* -1 auto, 0..3 force TC1..TC4 */
	int mode_idx;		/* -1 preferred/best, >=0 index into modes.list */
};

struct xg_extdp_i2c_req {
	xg_u32 send_tx_type;	/* XGD_I2C_* */
	xg_u32 reply_tx_type;	/* XGD_I2C_* */
	xg_u32 send_addr;	/* 8-bit shifted I2C write addr (e.g. 0x6E) */
	xg_u32 reply_addr;	/* 8-bit shifted I2C read addr (e.g. 0x6F) */
	xg_u8 send_sub;
	xg_u8 has_sub;
	xg_u8 pad[2];
	xg_u32 min_delay_us;
	xg_u32 send_len;	/* in: bytes to send, out: bytes sent */
	xg_u32 reply_len;	/* in: max bytes to read, out: bytes read */
	xg_u8 send_buf[XGD_I2C_MAX_BYTES];
	xg_u8 reply_buf[XGD_I2C_MAX_BYTES];
};

/* i915 / MMIO / GGTT side (xkpi/src/i915/xg_display_extdp.c) */
int xg_i915_extdp_probe(const xg_u8 *vbt, xg_u32 vbt_len, struct xg_extdp_probe_report *rep);
int xg_i915_extdp_map_ggtt(const xg_u64 *phys_pages, xg_u32 npages, xg_u32 *ggtt_out);
int xg_i915_extdp_restore_ggtt(const xg_u64 *phys_pages, xg_u32 npages);
void xg_i915_extdp_unmap_ggtt(void);
#define XG_XEFLIP_SLOT_BYTES	0x02800000u	/* 40 MiB per slot (matches XF_SLOT_STRIDE) */
#define XG_XEFLIP_SLOT_COUNT	8u		/* 4 Pipe A + 4 Pipe C */
int xg_i915_xeflip_reserve_ggtt(xg_u32 slot_bytes, xg_u32 count, xg_u32 *bases_out);
void xg_i915_xeflip_restore_ggtt(void);
void xg_i915_xeflip_free_ggtt(void);
void xg_i915_extdp_set_opts(const struct xg_extdp_opts *opt);
int xg_i915_extdp_enable(int tc_override, xg_u32 surf_ggtt, xg_u32 capacity, int opt_mode_idx);
void xg_i915_extdp_disable(void);
int xg_i915_extdp_set_mode(int mode_idx);
int xg_i915_extdp_poll_hpd(void);
int xg_i915_extdp_read_diag(struct xg_extdp_diag *out, int read_dpcd);
int xg_i915_extdp_sink_crc(int enable, xg_u16 rgb[3], xg_u8 *misc);
int xg_i915_extdp_pipe_crc(xg_u32 *crc_out);
int xg_i915_extdp_pipe_crc_ex(xg_u32 *crc_out, xg_u32 *ctl_rb_out);
int xg_i915_extdp_i2c(struct xg_extdp_i2c_req *req);
int xg_i915_extdp_ddc_vcp_get(xg_u8 vcp, xg_u16 *cur_out, xg_u16 *max_out);
int xg_i915_extdp_audio_wake(int enable);
void xg_i915_extdp_get_ptes(xg_u64 *pa_pte0, xg_u64 *pb_pte0);
void xg_i915_extdp_get_td_trace(struct xg_extdp_td_trace *out);
void xg_i915_extdp_get_ctx(struct xg_extdp_ctx *out);
void xg_i915_extdp_suspend(void);

/* XNU side (shim/src/xnu/xg_extdp_xnu.cpp) */
void xg_extdp_init(void);
void xg_extdp_fini(void);
void xg_extdp_on_stage4(void);
void xg_extdp_on_suspend(void);
void xg_extdp_on_resume(void);

#ifdef __cplusplus
}
#endif
#endif /* _XG_EXTDP_H_ */
