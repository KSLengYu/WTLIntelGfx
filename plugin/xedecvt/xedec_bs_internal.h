/*
 * Internal shared state for XeDecParser.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEDEC_BS_INTERNAL_H
#define XEDEC_BS_INTERNAL_H

#include "xedec_bs.h"
#include "xedec_bits.h"

#define H264_MAX_SPS 32
#define H264_MAX_PPS 256
#define H265_MAX_VPS 16
#define H265_MAX_SPS 16
#define H265_MAX_PPS 64

typedef struct {
    bool                             valid;
    StdVideoH264SequenceParameterSet std;
    StdVideoH264ScalingLists         scaling;
    StdVideoH264SequenceParameterSetVui vui;
    int32_t                          offset_for_ref_frame[256];
} H264SpsSlot;

typedef struct {
    bool                            valid;
    StdVideoH264PictureParameterSet std;
    StdVideoH264ScalingLists        scaling;
} H264PpsSlot;

typedef struct {
    bool    in_use;
    bool    is_long_term;
    uint16_t frame_num;
    int32_t long_term_frame_idx;
    int32_t poc;
} H264DpbSlot;

typedef struct {
    bool                           valid;
    StdVideoH265VideoParameterSet  std;
    StdVideoH265DecPicBufMgr       dpb_mgr;
    StdVideoH265ProfileTierLevel   ptl;
} H265VpsSlot;

typedef struct {
    bool                             valid;
    StdVideoH265SequenceParameterSet std;
    StdVideoH265ScalingLists         scaling;
    StdVideoH265ShortTermRefPicSet   rps[65];
    StdVideoH265LongTermRefPicsSps   lt_rps;
    StdVideoH265SequenceParameterSetVui vui;
    StdVideoH265DecPicBufMgr         dpb_mgr;
    StdVideoH265ProfileTierLevel     ptl;
} H265SpsSlot;

typedef struct {
    bool                            valid;
    StdVideoH265PictureParameterSet std;
    StdVideoH265ScalingLists        scaling;
} H265PpsSlot;

typedef struct {
    bool    in_use;
    bool    is_long_term;
    int32_t poc;
} H265DpbSlot;

typedef struct {
    bool    in_use;
    int32_t phys_layer;
    int32_t width;
    int32_t height;
} Vp9DpbSlot;

typedef struct {
    bool                           in_use;
    int32_t                        phys_layer;
    uint8_t                        frame_type;
    uint8_t                        order_hint;
    uint8_t                        saved_order_hints[STD_VIDEO_AV1_NUM_REF_FRAMES];
    uint32_t                       frame_id;
    uint32_t                       width;
    uint32_t                       height;
    uint32_t                       upscaled_width;
    uint8_t                        film_grain_params_ref_idx;
    bool                           disable_frame_end_update_cdf;
    bool                           segmentation_enabled;
    StdVideoAV1LoopFilter          lf;
    StdVideoAV1Segmentation        seg;
    StdVideoAV1GlobalMotion        gm;
    StdVideoAV1FilmGrain           fg;
    uint8_t                        base_q_idx;
} Av1DpbSlot;

struct XeDecParser {
    XeDecCodec codec;
    int32_t    hint_width;
    int32_t    hint_height;
    int32_t    cur_width;
    int32_t    cur_height;
    int32_t    crop_x, crop_y, crop_w, crop_h;
    int32_t    bit_depth;
    int32_t    dpb_slots;
    uint32_t   std_profile;
    bool       params_dirty;
    uint8_t    nal_len_size;

    XeDecBuf   staging_bs;

    /* H.264 state */
    H264SpsSlot h264_sps[H264_MAX_SPS];
    H264PpsSlot h264_pps[H264_MAX_PPS];
    H264DpbSlot h264_dpb[16];
    int32_t     h264_active_sps;
    int32_t     h264_prev_poc_msb;
    int32_t     h264_prev_poc_lsb;
    int32_t     h264_prev_frame_num;
    int32_t     h264_prev_frame_num_offset;
    int32_t     h264_idr_counter;

    /* HEVC state */
    H265VpsSlot h265_vps[H265_MAX_VPS];
    H265SpsSlot h265_sps[H265_MAX_SPS];
    H265PpsSlot h265_pps[H265_MAX_PPS];
    H265DpbSlot h265_dpb[16];
    int32_t     h265_active_sps;
    int32_t     h265_prev_poc_lsb;
    int32_t     h265_prev_poc_msb;
    bool        h265_have_prev_tid0;

    /* VP9 state */
    Vp9DpbSlot  vp9_dpb[8];
    int32_t     vp9_profile;

    /* AV1 state */
    bool                         av1_has_seq;
    StdVideoAV1SequenceHeader    av1_seq;
    StdVideoAV1ColorConfig       av1_color;
    StdVideoAV1TimingInfo        av1_timing;
    Av1DpbSlot                   av1_dpb[8];
    uint32_t                     av1_prev_frame_id;
    bool                         av1_seen_frame_hdr;
    /* Remember last frame parameters across OBUs if split */
};

int xedec_h264_init(XeDecParser *p, const uint8_t *extra, size_t len);
int xedec_h264_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len, XeDecFrameCallback cb, void *ctx);
bool xedec_h264_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out, void *scratch, size_t scratch_sz);

int xedec_h265_init(XeDecParser *p, const uint8_t *extra, size_t len);
int xedec_h265_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len, XeDecFrameCallback cb, void *ctx);
bool xedec_h265_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out, void *scratch, size_t scratch_sz);

int xedec_vp9_init(XeDecParser *p, const uint8_t *extra, size_t len);
int xedec_vp9_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len, XeDecFrameCallback cb, void *ctx);

int xedec_av1_init(XeDecParser *p, const uint8_t *extra, size_t len);
int xedec_av1_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len, XeDecFrameCallback cb, void *ctx);
bool xedec_av1_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out, void *scratch, size_t scratch_sz);

#endif /* XEDEC_BS_INTERNAL_H */
