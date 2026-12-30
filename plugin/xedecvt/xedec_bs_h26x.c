/*
 * H.264 & HEVC RBSP/AVCC/HVCC bitstream parsers & DPB state machines.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xedec_bs_internal.h"
#include <stdio.h>

static uint32_t read_be_n(const uint8_t *p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v = (v << 8) | p[i];
    return v;
}

/* =========================== H.264 Parser =========================== */

static const uint8_t k_h264_default_4x4_intra[16] = {
    6,13,13,20,20,20,28,28,28,28,32,32,32,37,37,42
};
static const uint8_t k_h264_default_4x4_inter[16] = {
    10,14,14,20,20,20,24,24,24,24,27,27,27,30,30,34
};
static const uint8_t k_h264_default_8x8_intra[64] = {
    6,10,10,13,11,13,16,16,16,16,18,18,18,18,18,23,
    23,23,23,23,23,25,25,25,25,25,25,25,27,27,27,27,
    27,27,27,27,29,29,29,29,29,29,29,31,31,31,31,31,
    31,33,33,33,33,33,36,36,36,36,38,38,38,40,40,42
};
static const uint8_t k_h264_default_8x8_inter[64] = {
    9,13,13,15,13,15,17,17,17,17,19,19,19,19,19,21,
    21,21,21,21,21,22,22,22,22,22,22,22,24,24,24,24,
    24,24,24,24,25,25,25,25,25,25,25,27,27,27,27,27,
    27,28,28,28,28,28,30,30,30,30,32,32,32,33,33,35
};
static const uint8_t k_zigzag_4x4[16] = {
    0,1,4,8,5,2,3,6,9,12,13,10,7,11,14,15
};
static const uint8_t k_zigzag_8x8[64] = {
    0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,
    12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
    35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,
    58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63
};

static void h264_scaling_list(XeBitReader *br, uint8_t *out, int size, bool *use_default) {
    int last = 8, next = 8;
    const uint8_t *zz = (size == 16) ? k_zigzag_4x4 : k_zigzag_8x8;
    *use_default = false;
    for (int j = 0; j < size; j++) {
        if (next != 0) {
            int32_t d = br_se(br);
            next = (last + d + 256) & 255;
            if (j == 0 && next == 0) {
                *use_default = true;
                return;
            }
        }
        last = (next == 0) ? last : next;
        out[zz[j]] = (uint8_t)last;
    }
}

static void h264_init_default_scaling(StdVideoH264ScalingLists *sl, bool flat) {
    if (flat) {
        memset(sl->ScalingList4x4, 16, sizeof(sl->ScalingList4x4));
        memset(sl->ScalingList8x8, 16, sizeof(sl->ScalingList8x8));
        return;
    }
    for (int i = 0; i < 3; i++) memcpy(sl->ScalingList4x4[i], k_h264_default_4x4_intra, 16);
    for (int i = 3; i < 6; i++) memcpy(sl->ScalingList4x4[i], k_h264_default_4x4_inter, 16);
    for (int i = 0; i < 6; i += 2) {
        memcpy(sl->ScalingList8x8[i], k_h264_default_8x8_intra, 64);
        memcpy(sl->ScalingList8x8[i + 1], k_h264_default_8x8_inter, 64);
    }
}

static void h264_skip_hrd(XeBitReader *br) {
    uint32_t cnt = br_ue(br);
    br_u(br, 4); /* bit_rate_scale */
    br_u(br, 4); /* cpb_size_scale */
    for (uint32_t i = 0; i <= cnt && i < 32; i++) {
        br_ue(br);
        br_ue(br);
        br_u1(br);
    }
    br_u(br, 5);
    br_u(br, 5);
    br_u(br, 5);
    br_u(br, 5);
}

static void h264_parse_sps(XeDecParser *p, const uint8_t *nal, size_t len) {
    if (len < 4) return;
    uint8_t rbsp[2048];
    size_t rlen = xedec_nal_to_rbsp(nal + 1, len - 1, rbsp, sizeof(rbsp));
    XeBitReader br;
    br_init(&br, rbsp, rlen);

    uint8_t profile_idc = (uint8_t)br_u(&br, 8);
    uint8_t c0 = (uint8_t)br_u1(&br);
    uint8_t c1 = (uint8_t)br_u1(&br);
    uint8_t c2 = (uint8_t)br_u1(&br);
    uint8_t c3 = (uint8_t)br_u1(&br);
    uint8_t c4 = (uint8_t)br_u1(&br);
    uint8_t c5 = (uint8_t)br_u1(&br);
    br_u(&br, 2); /* reserved_zero_2bits */
    uint8_t level_idc = (uint8_t)br_u(&br, 8);
    uint32_t sps_id = br_ue(&br);
    if (sps_id >= H264_MAX_SPS) return;

    H264SpsSlot *slot = &p->h264_sps[sps_id];
    memset(slot, 0, sizeof(*slot));
    slot->valid = true;
    StdVideoH264SequenceParameterSet *s = &slot->std;
    s->profile_idc = (StdVideoH264ProfileIdc)profile_idc;
    s->level_idc = (StdVideoH264LevelIdc)level_idc;
    s->seq_parameter_set_id = (uint8_t)sps_id;
    s->flags.constraint_set0_flag = c0;
    s->flags.constraint_set1_flag = c1;
    s->flags.constraint_set2_flag = c2;
    s->flags.constraint_set3_flag = c3;
    s->flags.constraint_set4_flag = c4;
    s->flags.constraint_set5_flag = c5;
    s->chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420;
    h264_init_default_scaling(&slot->scaling, true);

    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 || profile_idc == 244 ||
        profile_idc == 44 || profile_idc == 83 || profile_idc == 86 || profile_idc == 118 ||
        profile_idc == 128 || profile_idc == 138 || profile_idc == 139 || profile_idc == 134 || profile_idc == 135) {
        s->chroma_format_idc = (StdVideoH264ChromaFormatIdc)br_ue(&br);
        if (s->chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_444) {
            s->flags.separate_colour_plane_flag = br_u1(&br);
        }
        s->bit_depth_luma_minus8 = (uint8_t)br_ue(&br);
        s->bit_depth_chroma_minus8 = (uint8_t)br_ue(&br);
        s->flags.qpprime_y_zero_transform_bypass_flag = br_u1(&br);
        s->flags.seq_scaling_matrix_present_flag = br_u1(&br);
        if (s->flags.seq_scaling_matrix_present_flag) {
            h264_init_default_scaling(&slot->scaling, false);
            int cnt = (s->chroma_format_idc != STD_VIDEO_H264_CHROMA_FORMAT_IDC_444) ? 8 : 12;
            for (int i = 0; i < cnt; i++) {
                if (br_u1(&br)) {
                    slot->scaling.scaling_list_present_mask |= (1U << i);
                    bool def = false;
                    if (i < 6) h264_scaling_list(&br, slot->scaling.ScalingList4x4[i], 16, &def);
                    else       h264_scaling_list(&br, slot->scaling.ScalingList8x8[i - 6], 64, &def);
                    if (def) slot->scaling.use_default_scaling_matrix_mask |= (1U << i);
                }
            }
        }
    }

    uint32_t log2_max_fn_m4 = br_ue(&br);
    if (log2_max_fn_m4 > 12) { slot->valid = false; return; }
    s->log2_max_frame_num_minus4 = (uint8_t)log2_max_fn_m4;
    s->pic_order_cnt_type = (StdVideoH264PocType)br_ue(&br);
    if (s->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0) {
        uint32_t log2_max_poc_m4 = br_ue(&br);
        if (log2_max_poc_m4 > 12) { slot->valid = false; return; }
        s->log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)log2_max_poc_m4;
    } else if (s->pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_1) {
        s->flags.delta_pic_order_always_zero_flag = br_u1(&br);
        s->offset_for_non_ref_pic = br_se(&br);
        s->offset_for_top_to_bottom_field = br_se(&br);
        uint32_t n = br_ue(&br);
        s->num_ref_frames_in_pic_order_cnt_cycle = (uint8_t)n;
        for (uint32_t i = 0; i < n && i < 256; i++) {
            slot->offset_for_ref_frame[i] = br_se(&br);
        }
        s->pOffsetForRefFrame = slot->offset_for_ref_frame;
    }

    s->max_num_ref_frames = (uint8_t)br_ue(&br);
    s->flags.gaps_in_frame_num_value_allowed_flag = br_u1(&br);
    s->pic_width_in_mbs_minus1 = br_ue(&br);
    s->pic_height_in_map_units_minus1 = br_ue(&br);
    s->flags.frame_mbs_only_flag = br_u1(&br);
    if (!s->flags.frame_mbs_only_flag) {
        s->flags.mb_adaptive_frame_field_flag = br_u1(&br);
    }
    s->flags.direct_8x8_inference_flag = br_u1(&br);
    s->flags.frame_cropping_flag = br_u1(&br);
    if (s->flags.frame_cropping_flag) {
        s->frame_crop_left_offset = br_ue(&br);
        s->frame_crop_right_offset = br_ue(&br);
        s->frame_crop_top_offset = br_ue(&br);
        s->frame_crop_bottom_offset = br_ue(&br);
    }
    s->flags.vui_parameters_present_flag = br_u1(&br);
    if (s->flags.vui_parameters_present_flag) {
        StdVideoH264SequenceParameterSetVui *v = &slot->vui;
        v->flags.aspect_ratio_info_present_flag = br_u1(&br);
        if (v->flags.aspect_ratio_info_present_flag) {
            v->aspect_ratio_idc = (StdVideoH264AspectRatioIdc)br_u(&br, 8);
            if (v->aspect_ratio_idc == STD_VIDEO_H264_ASPECT_RATIO_IDC_EXTENDED_SAR) {
                v->sar_width = (uint16_t)br_u(&br, 16);
                v->sar_height = (uint16_t)br_u(&br, 16);
            }
        }
        if (br_u1(&br)) { v->flags.overscan_info_present_flag = 1; v->flags.overscan_appropriate_flag = br_u1(&br); }
        v->flags.video_signal_type_present_flag = br_u1(&br);
        if (v->flags.video_signal_type_present_flag) {
            v->video_format = (uint8_t)br_u(&br, 3);
            v->flags.video_full_range_flag = br_u1(&br);
            v->flags.color_description_present_flag = br_u1(&br);
            if (v->flags.color_description_present_flag) {
                v->colour_primaries = (uint8_t)br_u(&br, 8);
                v->transfer_characteristics = (uint8_t)br_u(&br, 8);
                v->matrix_coefficients = (uint8_t)br_u(&br, 8);
            }
        }
        if (br_u1(&br)) {
            v->chroma_sample_loc_type_top_field = (uint8_t)br_ue(&br);
            v->chroma_sample_loc_type_bottom_field = (uint8_t)br_ue(&br);
        }
        v->flags.timing_info_present_flag = br_u1(&br);
        if (v->flags.timing_info_present_flag) {
            v->num_units_in_tick = br_u(&br, 32);
            v->time_scale = br_u(&br, 32);
            v->flags.fixed_frame_rate_flag = br_u1(&br);
        }
        v->flags.nal_hrd_parameters_present_flag = br_u1(&br);
        if (v->flags.nal_hrd_parameters_present_flag) h264_skip_hrd(&br);
        v->flags.vcl_hrd_parameters_present_flag = br_u1(&br);
        if (v->flags.vcl_hrd_parameters_present_flag) h264_skip_hrd(&br);
        if (v->flags.nal_hrd_parameters_present_flag || v->flags.vcl_hrd_parameters_present_flag) br_u1(&br);
        br_u1(&br);
        v->flags.bitstream_restriction_flag = br_u1(&br);
        if (v->flags.bitstream_restriction_flag) {
            br_u1(&br); br_ue(&br); br_ue(&br); br_ue(&br); br_ue(&br);
            v->max_num_reorder_frames = (uint8_t)br_ue(&br);
            v->max_dec_frame_buffering = (uint8_t)br_ue(&br);
        }
        s->pSequenceParameterSetVui = v;
    }
    s->pScalingLists = &slot->scaling;

    uint32_t w = (s->pic_width_in_mbs_minus1 + 1) * 16;
    uint32_t h = (s->pic_height_in_map_units_minus1 + 1) * (s->flags.frame_mbs_only_flag ? 16U : 32U);
    uint32_t sub_w = (s->chroma_format_idc == 1 || s->chroma_format_idc == 2) ? 2U : 1U;
    uint32_t sub_h = (s->chroma_format_idc == 1) ? 2U : 1U;
    uint32_t m = s->flags.frame_mbs_only_flag ? 1U : 2U;
    p->crop_x = (int32_t)(s->frame_crop_left_offset * sub_w);
    p->crop_y = (int32_t)(s->frame_crop_top_offset * sub_h * m);
    p->crop_w = (int32_t)(w - (s->frame_crop_left_offset + s->frame_crop_right_offset) * sub_w);
    p->crop_h = (int32_t)(h - (s->frame_crop_top_offset + s->frame_crop_bottom_offset) * sub_h * m);
    if (p->crop_w <= 0 || p->crop_h <= 0) { p->crop_x = 0; p->crop_y = 0; p->crop_w = (int32_t)w; p->crop_h = (int32_t)h; }
    p->cur_width = (int32_t)w;
    p->cur_height = (int32_t)h;
    p->bit_depth = 8 + s->bit_depth_luma_minus8;
    p->dpb_slots = (s->max_num_ref_frames + 1 > 17) ? 17 : (s->max_num_ref_frames < 1 ? 4 : (int32_t)s->max_num_ref_frames + 1);
    if (p->dpb_slots < 4) p->dpb_slots = 4;
    p->std_profile = (uint32_t)s->profile_idc;
    if (p->std_profile != STD_VIDEO_H264_PROFILE_IDC_BASELINE &&
        p->std_profile != STD_VIDEO_H264_PROFILE_IDC_MAIN &&
        p->std_profile != STD_VIDEO_H264_PROFILE_IDC_HIGH) {
        p->std_profile = STD_VIDEO_H264_PROFILE_IDC_HIGH;
    }
    p->h264_active_sps = (int32_t)sps_id;
    p->params_dirty = true;
}

static void h264_parse_pps(XeDecParser *p, const uint8_t *nal, size_t len) {
    if (len < 2) return;
    uint8_t rbsp[2048];
    size_t rlen = xedec_nal_to_rbsp(nal + 1, len - 1, rbsp, sizeof(rbsp));
    XeBitReader br;
    br_init(&br, rbsp, rlen);

    uint32_t pps_id = br_ue(&br);
    uint32_t sps_id = br_ue(&br);
    if (pps_id >= H264_MAX_PPS || sps_id >= H264_MAX_SPS) return;

    H264PpsSlot *slot = &p->h264_pps[pps_id];
    memset(slot, 0, sizeof(*slot));
    slot->valid = true;
    StdVideoH264PictureParameterSet *pp = &slot->std;
    pp->pic_parameter_set_id = (uint8_t)pps_id;
    pp->seq_parameter_set_id = (uint8_t)sps_id;
    pp->flags.entropy_coding_mode_flag = br_u1(&br);
    pp->flags.bottom_field_pic_order_in_frame_present_flag = br_u1(&br);
    uint32_t num_slice_groups_minus1 = br_ue(&br);
    if (num_slice_groups_minus1 > 7) { slot->valid = false; return; }
    if (num_slice_groups_minus1 > 0) {
        uint32_t map_type = br_ue(&br);
        if (map_type == 0) {
            for (uint32_t i = 0; i <= num_slice_groups_minus1 && br_bits_left(&br) > 0; i++) br_ue(&br);
        } else if (map_type == 2) {
            for (uint32_t i = 0; i < num_slice_groups_minus1 && br_bits_left(&br) > 0; i++) { br_ue(&br); br_ue(&br); }
        } else if (map_type == 3 || map_type == 4 || map_type == 5) {
            br_u1(&br); br_ue(&br);
        } else if (map_type == 6) {
            uint32_t psg = br_ue(&br);
            int bits = xedec_ceil_log2(num_slice_groups_minus1 + 1);
            size_t left = br_bits_left(&br);
            if (bits <= 0 || psg >= 139264u || (size_t)(psg + 1u) > left / (size_t)bits) {
                slot->valid = false;
                return;
            }
            for (uint32_t i = 0; i <= psg; i++) br_u(&br, bits);
        }
    }
    pp->num_ref_idx_l0_default_active_minus1 = (uint8_t)br_ue(&br);
    pp->num_ref_idx_l1_default_active_minus1 = (uint8_t)br_ue(&br);
    pp->flags.weighted_pred_flag = br_u1(&br);
    pp->weighted_bipred_idc = (StdVideoH264WeightedBipredIdc)br_u(&br, 2);
    pp->pic_init_qp_minus26 = (int8_t)br_se(&br);
    pp->pic_init_qs_minus26 = (int8_t)br_se(&br);
    pp->chroma_qp_index_offset = (int8_t)br_se(&br);
    pp->flags.deblocking_filter_control_present_flag = br_u1(&br);
    pp->flags.constrained_intra_pred_flag = br_u1(&br);
    pp->flags.redundant_pic_cnt_present_flag = br_u1(&br);

    h264_init_default_scaling(&slot->scaling, true);
    /* Check if rbsp_trailing_bits has more data (FMO/transform_8x8 extension) */
    if (br_bits_left(&br) > 8 || (br_bits_left(&br) > 0 && br_bits_left(&br) <= 8 &&
        ((br.buf[br.size_bytes - 1] & ((1U << br_bits_left(&br)) - 1U)) != (1U << (br_bits_left(&br) - 1))))) {
        pp->flags.transform_8x8_mode_flag = br_u1(&br);
        pp->flags.pic_scaling_matrix_present_flag = br_u1(&br);
        if (pp->flags.pic_scaling_matrix_present_flag) {
            const H264SpsSlot *sps = &p->h264_sps[sps_id];
            bool fall444 = sps->valid && sps->std.chroma_format_idc == STD_VIDEO_H264_CHROMA_FORMAT_IDC_444;
            int cnt = 6 + (pp->flags.transform_8x8_mode_flag ? (fall444 ? 6 : 2) : 0);
            h264_init_default_scaling(&slot->scaling, false);
            for (int i = 0; i < cnt; i++) {
                if (br_u1(&br)) {
                    slot->scaling.scaling_list_present_mask |= (1U << i);
                    bool def = false;
                    if (i < 6) h264_scaling_list(&br, slot->scaling.ScalingList4x4[i], 16, &def);
                    else       h264_scaling_list(&br, slot->scaling.ScalingList8x8[i - 6], 64, &def);
                    if (def) slot->scaling.use_default_scaling_matrix_mask |= (1U << i);
                }
            }
        }
        pp->second_chroma_qp_index_offset = (int8_t)br_se(&br);
    } else {
        pp->second_chroma_qp_index_offset = pp->chroma_qp_index_offset;
    }
    pp->pScalingLists = &slot->scaling;
    p->params_dirty = true;
}

int xedec_h264_init(XeDecParser *p, const uint8_t *extra, size_t len) {
    p->nal_len_size = 4;
    p->std_profile = STD_VIDEO_H264_PROFILE_IDC_HIGH;
    p->bit_depth = 8;
    p->dpb_slots = 8;
    p->cur_width = p->hint_width;
    p->cur_height = p->hint_height;
    p->crop_w = p->hint_width;
    p->crop_h = p->hint_height;
    p->h264_active_sps = -1;
    if (!extra || len < 7 || extra[0] != 1) return 0;

    p->nal_len_size = (extra[4] & 0x03) + 1;
    size_t pos = 5;
    int num_sps = extra[pos++] & 0x1f;
    for (int i = 0; i < num_sps && pos + 2 <= len; i++) {
        uint16_t nlen = (uint16_t)((extra[pos] << 8) | extra[pos + 1]);
        pos += 2;
        if (pos + nlen <= len && nlen > 0) h264_parse_sps(p, extra + pos, nlen);
        pos += nlen;
    }
    if (pos < len) {
        int num_pps = extra[pos++];
        for (int i = 0; i < num_pps && pos + 2 <= len; i++) {
            uint16_t nlen = (uint16_t)((extra[pos] << 8) | extra[pos + 1]);
            pos += 2;
            if (pos + nlen <= len && nlen > 0) h264_parse_pps(p, extra + pos, nlen);
            pos += nlen;
        }
    }
    return 0;
}

bool xedec_h264_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out,
                              void *scratch, size_t scratch_sz) {
    struct H264ParamScratch {
        StdVideoH264SequenceParameterSet sps[H264_MAX_SPS];
        StdVideoH264PictureParameterSet pps[H264_MAX_PPS];
        VkVideoDecodeH264SessionParametersAddInfoKHR add;
        VkVideoDecodeH264SessionParametersCreateInfoKHR ci;
    };
    if (scratch_sz < sizeof(struct H264ParamScratch)) return false;
    struct H264ParamScratch *sc = (struct H264ParamScratch *)scratch;
    memset(sc, 0, sizeof(*sc));
    uint32_t ns = 0, np = 0;
    for (int i = 0; i < H264_MAX_SPS; i++) {
        if (p->h264_sps[i].valid) sc->sps[ns++] = p->h264_sps[i].std;
    }
    for (int i = 0; i < H264_MAX_PPS; i++) {
        if (p->h264_pps[i].valid) sc->pps[np++] = p->h264_pps[i].std;
    }
    if (ns == 0 || np == 0) return false;
    sc->add.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR;
    sc->add.stdSPSCount = ns;
    sc->add.pStdSPSs = sc->sps;
    sc->add.stdPPSCount = np;
    sc->add.pStdPPSs = sc->pps;

    sc->ci.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR;
    sc->ci.maxStdSPSCount = 32;
    sc->ci.maxStdPPSCount = 256;
    sc->ci.pParametersAddInfo = &sc->add;

    out->pNext = &sc->ci;
    return true;
}

static int h264_alloc_dpb_slot(XeDecParser *p, uint16_t frame_num, int32_t poc, bool is_long_term, int32_t lt_idx) {
    int free_idx = -1, oldest_idx = 0;
    int32_t oldest_poc = 0x7fffffff;
    int max_slots = p->dpb_slots > 16 ? 16 : p->dpb_slots;
    for (int i = 0; i < max_slots; i++) {
        if (!p->h264_dpb[i].in_use) { free_idx = i; break; }
        if (!p->h264_dpb[i].is_long_term && p->h264_dpb[i].poc < oldest_poc) {
            oldest_poc = p->h264_dpb[i].poc;
            oldest_idx = i;
        }
    }
    int slot = (free_idx >= 0) ? free_idx : oldest_idx;
    p->h264_dpb[slot].in_use = true;
    p->h264_dpb[slot].is_long_term = is_long_term;
    p->h264_dpb[slot].frame_num = frame_num;
    p->h264_dpb[slot].long_term_frame_idx = lt_idx;
    p->h264_dpb[slot].poc = poc;
    return slot;
}

int xedec_h264_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                            XeDecFrameCallback cb, void *ctx) {
    if (!buf || len < p->nal_len_size) return 0;

    p->staging_bs.size = 0;
    uint32_t slice_offsets[XEDEC_MAX_SLICES];
    uint32_t slice_count = 0;

    bool have_slice = false;
    bool is_idr = false;
    bool is_ref = false;
    bool is_intra = false;
    uint8_t sps_id = 0, pps_id = 0;
    uint16_t frame_num = 0, idr_pic_id = 0;
    int32_t poc = 0;
    bool mmco_reset = false;
    int32_t max_lt_plus1 = -1;

    /* Iterate AVCC length-prefixed NALUs */
    size_t pos = 0;
    while (pos + p->nal_len_size <= len) {
        uint32_t nlen = read_be_n(buf + pos, p->nal_len_size);
        pos += p->nal_len_size;
        if (nlen == 0 || pos + nlen > len) break;
        const uint8_t *nal = buf + pos;
        pos += nlen;

        uint8_t nal_ref_idc = (nal[0] >> 5) & 3;
        uint8_t nal_type = nal[0] & 0x1f;
        if (nal_type == 7) {
            h264_parse_sps(p, nal, nlen);
            continue;
        } else if (nal_type == 8) {
            h264_parse_pps(p, nal, nlen);
            continue;
        }
        if (nal_type != 1 && nal_type != 5) continue;

        /* Append 3-byte start code 00 00 01 + slice NAL bytes for ANV HEADER_OFFSET=3 */
        size_t start_off = p->staging_bs.size;
        if (!xedec_buf_reserve(&p->staging_bs.data, &p->staging_bs.cap, start_off + 3 + nlen))
            return -1;
        p->staging_bs.data[start_off + 0] = 0x00;
        p->staging_bs.data[start_off + 1] = 0x00;
        p->staging_bs.data[start_off + 2] = 0x01;
        memcpy(p->staging_bs.data + start_off + 3, nal, nlen);
        p->staging_bs.size = start_off + 3 + nlen;
        if (slice_count < XEDEC_MAX_SLICES) slice_offsets[slice_count++] = (uint32_t)start_off;

        if (!have_slice) {
            uint8_t rbsp[256];
            size_t hdr_bytes = nlen > 256 ? 256 : nlen;
            size_t rlen = xedec_nal_to_rbsp(nal + 1, hdr_bytes - 1, rbsp, sizeof(rbsp));
            XeBitReader br;
            br_init(&br, rbsp, rlen);
            br_ue(&br); /* first_mb_in_slice */
            uint32_t slice_type = br_ue(&br) % 5;
            pps_id = (uint8_t)br_ue(&br);
            const H264PpsSlot *pps = (p->h264_pps[pps_id].valid) ? &p->h264_pps[pps_id] : NULL;
            const H264SpsSlot *sps = (pps && pps->std.seq_parameter_set_id < H264_MAX_SPS && p->h264_sps[pps->std.seq_parameter_set_id].valid)
                                     ? &p->h264_sps[pps->std.seq_parameter_set_id]
                                     : (p->h264_active_sps >= 0 ? &p->h264_sps[p->h264_active_sps] : NULL);
            if (!sps || !pps) continue;
            sps_id = sps->std.seq_parameter_set_id;
            if (sps->std.flags.separate_colour_plane_flag) br_u(&br, 2);

            int max_fn_bits = sps->std.log2_max_frame_num_minus4 + 4;
            int max_fn = 1 << max_fn_bits;
            frame_num = (uint16_t)br_u(&br, max_fn_bits);
            uint8_t field_pic = 0, bottom_field = 0;
            if (!sps->std.flags.frame_mbs_only_flag) {
                field_pic = (uint8_t)br_u1(&br);
                if (field_pic) bottom_field = (uint8_t)br_u1(&br);
            }
            is_idr = (nal_type == 5);
            is_ref = (nal_ref_idc != 0);
            is_intra = (slice_type == 2 || slice_type == 4);
            if (is_idr) idr_pic_id = (uint16_t)br_ue(&br);

            int32_t poc_lsb = 0, delta_poc0 = 0;
            if (sps->std.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_0) {
                int poc_bits = sps->std.log2_max_pic_order_cnt_lsb_minus4 + 4;
                int32_t max_poc_lsb = 1 << poc_bits;
                poc_lsb = (int32_t)br_u(&br, poc_bits);
                if (pps->std.flags.bottom_field_pic_order_in_frame_present_flag && !field_pic) {
                    br_se(&br);
                }
                if (is_idr) {
                    p->h264_prev_poc_msb = 0;
                    p->h264_prev_poc_lsb = 0;
                }
                int32_t poc_msb;
                if ((poc_lsb < p->h264_prev_poc_lsb) &&
                    ((p->h264_prev_poc_lsb - poc_lsb) >= (max_poc_lsb / 2))) {
                    poc_msb = p->h264_prev_poc_msb + max_poc_lsb;
                } else if ((poc_lsb > p->h264_prev_poc_lsb) &&
                           ((poc_lsb - p->h264_prev_poc_lsb) > (max_poc_lsb / 2))) {
                    poc_msb = p->h264_prev_poc_msb - max_poc_lsb;
                } else {
                    poc_msb = p->h264_prev_poc_msb;
                }
                poc = poc_msb + poc_lsb;
                if (is_ref) {
                    p->h264_prev_poc_msb = poc_msb;
                    p->h264_prev_poc_lsb = poc_lsb;
                }
            } else if (sps->std.pic_order_cnt_type == STD_VIDEO_H264_POC_TYPE_1) {
                if (!sps->std.flags.delta_pic_order_always_zero_flag) {
                    delta_poc0 = br_se(&br);
                    if (pps->std.flags.bottom_field_pic_order_in_frame_present_flag && !field_pic) br_se(&br);
                }
                int32_t fno = is_idr ? 0 :
                    ((p->h264_prev_frame_num > frame_num) ? p->h264_prev_frame_num_offset + max_fn : p->h264_prev_frame_num_offset);
                int32_t abs_fn = fno + frame_num;
                if (!is_ref && abs_fn > 0) abs_fn--;
                int32_t cyc = sps->std.num_ref_frames_in_pic_order_cnt_cycle;
                int32_t expected_poc = 0;
                if (abs_fn > 0 && cyc > 0) {
                    int32_t poc_cyc = (abs_fn - 1) / cyc;
                    int32_t fn_in_cyc = (abs_fn - 1) % cyc;
                    int32_t expected_delta_cyc = 0;
                    for (int32_t k = 0; k < cyc; k++) expected_delta_cyc += sps->offset_for_ref_frame[k];
                    expected_poc = poc_cyc * expected_delta_cyc;
                    for (int32_t k = 0; k <= fn_in_cyc; k++) expected_poc += sps->offset_for_ref_frame[k];
                }
                if (!is_ref) expected_poc += sps->std.offset_for_non_ref_pic;
                poc = expected_poc + delta_poc0;
                if (is_ref) p->h264_prev_frame_num_offset = fno;
            } else {
                /* poc type 2 */
                int32_t fno = is_idr ? 0 :
                    ((p->h264_prev_frame_num > frame_num) ? p->h264_prev_frame_num_offset + max_fn : p->h264_prev_frame_num_offset);
                int32_t tmp_poc = is_idr ? 0 : (is_ref ? 2 * (fno + frame_num) : (2 * (fno + frame_num) - 1));
                poc = tmp_poc;
                if (is_ref) p->h264_prev_frame_num_offset = fno;
            }
            p->h264_prev_frame_num = frame_num;

            /* Skip redundant_pic_cnt, direct_spatial_mv_pred, num_ref_idx_active_override, ref_pic_list_mod, pred_weight_table to dec_ref_pic_marking?
               To keep it fast and simple: IDR clears DPB (unless no_output_of_prior_pics / long_term, handle IDR directly!) */
            if (is_idr) {
                memset(p->h264_dpb, 0, sizeof(p->h264_dpb));
                p->h264_idr_counter++;
            }
            (void)max_lt_plus1; (void)mmco_reset; (void)bottom_field;
            have_slice = true;
        }
    }

    if (!have_slice || slice_count == 0) return 0;

    XeDecParsedFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.codec = XEDEC_CODEC_H264;
    frame.is_key = is_idr;
    frame.is_reference = is_ref;
    frame.display_poc = (p->h264_idr_counter * 100000) + poc;
    frame.width = p->cur_width;
    frame.height = p->cur_height;
    frame.crop_x = p->crop_x; frame.crop_y = p->crop_y;
    frame.crop_w = p->crop_w; frame.crop_h = p->crop_h;
    frame.bit_depth = p->bit_depth;
    frame.params_dirty = p->params_dirty;
    p->params_dirty = false;
    frame.bs_data = p->staging_bs.data;
    frame.bs_size = p->staging_bs.size;

    uint32_t rc = 0;
    int max_slots = p->dpb_slots > 16 ? 16 : p->dpb_slots;
    for (int i = 0; i < max_slots; i++) {
        if (!p->h264_dpb[i].in_use) continue;
        frame.u.h264.ref_info[rc].FrameNum = p->h264_dpb[i].frame_num;
        frame.u.h264.ref_info[rc].flags.used_for_long_term_reference = p->h264_dpb[i].is_long_term ? 1U : 0U;
        frame.u.h264.ref_info[rc].PicOrderCnt[0] = p->h264_dpb[i].poc;
        frame.u.h264.ref_info[rc].PicOrderCnt[1] = p->h264_dpb[i].poc;
        frame.u.h264.ref_dpb[rc].sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR;
        frame.u.h264.ref_dpb[rc].pStdReferenceInfo = &frame.u.h264.ref_info[rc];
        frame.u.h264.ref_slots[rc] = i;
        rc++;
    }
    frame.u.h264.ref_count = rc;

    if (is_ref) {
        frame.setup_slot = h264_alloc_dpb_slot(p, frame_num, poc, false, 0);
        frame.u.h264.setup_std_ref.FrameNum = frame_num;
        frame.u.h264.setup_std_ref.PicOrderCnt[0] = poc;
        frame.u.h264.setup_std_ref.PicOrderCnt[1] = poc;
        frame.u.h264.setup_dpb.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_DPB_SLOT_INFO_KHR;
        frame.u.h264.setup_dpb.pStdReferenceInfo = &frame.u.h264.setup_std_ref;
    } else {
        frame.setup_slot = -1;
    }

    frame.u.h264.std_pic.flags.is_intra = is_intra ? 1U : 0U;
    frame.u.h264.std_pic.flags.IdrPicFlag = is_idr ? 1U : 0U;
    frame.u.h264.std_pic.flags.is_reference = is_ref ? 1U : 0U;
    frame.u.h264.std_pic.seq_parameter_set_id = sps_id;
    frame.u.h264.std_pic.pic_parameter_set_id = pps_id;
    frame.u.h264.std_pic.frame_num = frame_num;
    frame.u.h264.std_pic.idr_pic_id = idr_pic_id;
    frame.u.h264.std_pic.PicOrderCnt[0] = poc;
    frame.u.h264.std_pic.PicOrderCnt[1] = poc;

    memcpy(frame.u.h264.slice_offsets, slice_offsets, slice_count * sizeof(uint32_t));
    frame.u.h264.vk_pic.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PICTURE_INFO_KHR;
    frame.u.h264.vk_pic.pStdPictureInfo = &frame.u.h264.std_pic;
    frame.u.h264.vk_pic.sliceCount = slice_count;
    frame.u.h264.vk_pic.pSliceOffsets = frame.u.h264.slice_offsets;

    return cb(ctx, &frame);
}

/* =========================== HEVC Parser =========================== */

static void h265_parse_ptl(XeBitReader *br, int max_sub_layers_minus1, StdVideoH265ProfileTierLevel *ptl) {
    br_u(br, 2); /* general_profile_space */
    ptl->flags.general_tier_flag = br_u1(br);
    ptl->general_profile_idc = (StdVideoH265ProfileIdc)br_u(br, 5);
    br_u(br, 32); /* profile_compatibility_flag */
    ptl->flags.general_progressive_source_flag = br_u1(br);
    ptl->flags.general_interlaced_source_flag = br_u1(br);
    ptl->flags.general_non_packed_constraint_flag = br_u1(br);
    ptl->flags.general_frame_only_constraint_flag = br_u1(br);
    br_skip(br, 44);
    ptl->general_level_idc = (StdVideoH265LevelIdc)br_u(br, 8);
    if (max_sub_layers_minus1 > 0) {
        uint8_t sp[8] = {0}, sl[8] = {0};
        for (int i = 0; i < max_sub_layers_minus1; i++) { sp[i] = (uint8_t)br_u1(br); sl[i] = (uint8_t)br_u1(br); }
        for (int i = max_sub_layers_minus1; i < 8; i++) br_u(br, 2);
        for (int i = 0; i < max_sub_layers_minus1; i++) {
            if (sp[i]) br_skip(br, 88);
            if (sl[i]) br_skip(br, 8);
        }
    }
}

static void h265_default_scaling(StdVideoH265ScalingLists *sl) {
    static const uint8_t d8_intra[64] = {
        16,16,16,16,17,18,21,24,16,16,16,16,17,19,22,25,
        16,16,17,18,20,22,25,29,16,16,18,21,24,27,31,36,
        17,17,20,24,30,35,41,47,18,19,22,27,35,44,54,65,
        21,22,25,31,41,54,70,88,24,25,29,36,47,65,88,115
    };
    static const uint8_t d8_inter[64] = {
        16,16,16,16,17,18,20,24,16,16,16,17,18,20,24,25,
        16,16,17,18,20,22,25,28,16,17,18,20,22,25,29,34,
        17,18,20,22,26,30,36,42,18,20,22,25,30,38,46,56,
        20,24,25,29,36,46,59,74,24,25,28,34,42,56,74,97
    };
    memset(sl->ScalingList4x4, 16, sizeof(sl->ScalingList4x4));
    for (int i = 0; i < 6; i++) {
        const uint8_t *src = (i < 3) ? d8_intra : d8_inter;
        memcpy(sl->ScalingList8x8[i], src, 64);
        memcpy(sl->ScalingList16x16[i], src, 64);
        sl->ScalingListDCCoef16x16[i] = 16;
    }
    for (int i = 0; i < 2; i++) {
        memcpy(sl->ScalingList32x32[i], (i == 0) ? d8_intra : d8_inter, 64);
        sl->ScalingListDCCoef32x32[i] = 16;
    }
}

static void h265_parse_scaling_list(XeBitReader *br, StdVideoH265ScalingLists *sl) {
    h265_default_scaling(sl);
    for (int sizeId = 0; sizeId < 4; sizeId++) {
        for (int matrixId = 0; matrixId < (sizeId == 3 ? 2 : 6); matrixId++) {
            uint8_t flag = (uint8_t)br_u1(br);
            if (!flag) {
                uint32_t ref_id = br_ue(br);
                if (ref_id != (uint32_t)matrixId && ref_id < 6) {
                    if (sizeId == 0) memcpy(sl->ScalingList4x4[matrixId], sl->ScalingList4x4[ref_id], 16);
                    else if (sizeId == 1) memcpy(sl->ScalingList8x8[matrixId], sl->ScalingList8x8[ref_id], 64);
                    else if (sizeId == 2) { memcpy(sl->ScalingList16x16[matrixId], sl->ScalingList16x16[ref_id], 64); sl->ScalingListDCCoef16x16[matrixId] = sl->ScalingListDCCoef16x16[ref_id]; }
                    else if (ref_id < 2) { memcpy(sl->ScalingList32x32[matrixId], sl->ScalingList32x32[ref_id], 64); sl->ScalingListDCCoef32x32[matrixId] = sl->ScalingListDCCoef32x32[ref_id]; }
                }
            } else {
                int next = 8;
                int cnt = (sizeId == 0) ? 16 : 64;
                if (sizeId > 1) {
                    int32_t dc = br_se(br) + 8;
                    if (sizeId == 2) sl->ScalingListDCCoef16x16[matrixId] = (uint8_t)dc;
                    else             sl->ScalingListDCCoef32x32[matrixId] = (uint8_t)dc;
                    next = dc;
                }
                for (int i = 0; i < cnt; i++) {
                    int32_t d = br_se(br);
                    next = (next + d + 256) & 255;
                    if (sizeId == 0)      sl->ScalingList4x4[matrixId][i] = (uint8_t)next;
                    else if (sizeId == 1) sl->ScalingList8x8[matrixId][i] = (uint8_t)next;
                    else if (sizeId == 2) sl->ScalingList16x16[matrixId][i] = (uint8_t)next;
                    else                  sl->ScalingList32x32[matrixId][i] = (uint8_t)next;
                }
            }
        }
    }
}

typedef struct {
    int num_pics;
    int num_neg;
    int num_pos;
    int32_t delta_poc[16];
    bool used[16];
} H265StRpsComputed;

static void h265_compute_st_rps(const StdVideoH265ShortTermRefPicSet *sets, int idx, int num_sps,
                                const StdVideoH265ShortTermRefPicSet *slice_rps, H265StRpsComputed *out) {
    /* Maintain full computed table up to idx so inter-RPS prediction resolves cleanly */
    memset(out, 0, sizeof(*out));
    if (idx < 0 || idx > 64 || num_sps < 0 || num_sps > 64) return;
    H265StRpsComputed tbl[65];
    memset(tbl, 0, sizeof(tbl));
    for (int i = 0; i <= idx; i++) {
        const StdVideoH265ShortTermRefPicSet *r = (i == num_sps && slice_rps) ? slice_rps : &sets[i];
        H265StRpsComputed *dst = &tbl[i];
        if (r->flags.inter_ref_pic_set_prediction_flag) {
            if (r->delta_idx_minus1 >= (uint32_t)i) { memset(dst, 0, sizeof(*dst)); continue; }
            int ref_idx = i - 1 - (int)r->delta_idx_minus1;
            const H265StRpsComputed *ref = &tbl[ref_idx];
            int32_t d_rps = (1 - 2 * (int)r->flags.delta_rps_sign) * (int32_t)(r->abs_delta_rps_minus1 + 1);
            int k0 = 0, k1 = 0;
            int32_t dp0[16] = {0}, dp1[16] = {0};
            bool u0[16] = {0}, u1[16] = {0};
            for (int j = ref->num_pos - 1; j >= 0; j--) {
                int rp_idx = ref->num_neg + j;
                int used_bit = (r->used_by_curr_pic_flag >> rp_idx) & 1;
                int use_bit = (r->use_delta_flag >> rp_idx) & 1;
                if (used_bit || use_bit) {
                    int32_t d = ref->delta_poc[rp_idx] + d_rps;
                    if (d < 0 && k0 < 16) { dp0[k0] = d; u0[k0++] = used_bit != 0; }
                    else if (d > 0 && k1 < 16) { dp1[k1] = d; u1[k1++] = used_bit != 0; }
                }
            }
            for (int j = 0; j < ref->num_neg; j++) {
                int used_bit = (r->used_by_curr_pic_flag >> j) & 1;
                int use_bit = (r->use_delta_flag >> j) & 1;
                if (used_bit || use_bit) {
                    int32_t d = ref->delta_poc[j] + d_rps;
                    if (d < 0 && k0 < 16) { dp0[k0] = d; u0[k0++] = used_bit != 0; }
                    else if (d > 0 && k1 < 16) { dp1[k1] = d; u1[k1++] = used_bit != 0; }
                }
            }
            {
                int rp_idx = ref->num_pics;
                int used_bit = (r->used_by_curr_pic_flag >> rp_idx) & 1;
                int use_bit = (r->use_delta_flag >> rp_idx) & 1;
                if ((used_bit || use_bit)) {
                    if (d_rps < 0 && k0 < 16) { dp0[k0] = d_rps; u0[k0++] = used_bit != 0; }
                    else if (d_rps > 0 && k1 < 16) { dp1[k1] = d_rps; u1[k1++] = used_bit != 0; }
                }
            }
            /* Sort negative descending (closest to 0 first) and positive ascending */
            for (int a = 0; a < k0; a++) for (int b = a + 1; b < k0; b++) {
                if (dp0[b] > dp0[a]) { int32_t t = dp0[a]; dp0[a] = dp0[b]; dp0[b] = t; bool tu = u0[a]; u0[a] = u0[b]; u0[b] = tu; }
            }
            for (int a = 0; a < k1; a++) for (int b = a + 1; b < k1; b++) {
                if (dp1[b] < dp1[a]) { int32_t t = dp1[a]; dp1[a] = dp1[b]; dp1[b] = t; bool tu = u1[a]; u1[a] = u1[b]; u1[b] = tu; }
            }
            dst->num_neg = k0; dst->num_pos = k1; dst->num_pics = k0 + k1;
            for (int j = 0; j < k0; j++) { dst->delta_poc[j] = dp0[j]; dst->used[j] = u0[j]; }
            for (int j = 0; j < k1; j++) { dst->delta_poc[k0 + j] = dp1[j]; dst->used[k0 + j] = u1[j]; }
        } else {
            dst->num_neg = r->num_negative_pics > 16 ? 16 : r->num_negative_pics;
            dst->num_pos = r->num_positive_pics > (16 - dst->num_neg) ? (16 - dst->num_neg) : r->num_positive_pics;
            dst->num_pics = dst->num_neg + dst->num_pos;
            int32_t prev = 0;
            for (int j = 0; j < dst->num_neg && j < 16; j++) {
                prev -= (int32_t)(r->delta_poc_s0_minus1[j] + 1);
                dst->delta_poc[j] = prev;
                dst->used[j] = ((r->used_by_curr_pic_s0_flag >> j) & 1U) != 0;
            }
            prev = 0;
            for (int j = 0; j < dst->num_pos && dst->num_neg + j < 16; j++) {
                prev += (int32_t)(r->delta_poc_s1_minus1[j] + 1);
                dst->delta_poc[dst->num_neg + j] = prev;
                dst->used[dst->num_neg + j] = ((r->used_by_curr_pic_s1_flag >> j) & 1U) != 0;
            }
        }
        if (i == idx) *out = *dst;
    }
}

static void h265_parse_st_rps(XeBitReader *br, int idx, int num_st_rps, StdVideoH265ShortTermRefPicSet *sets) {
    if (idx < 0 || idx > 64 || num_st_rps < 0 || num_st_rps > 64) return;
    StdVideoH265ShortTermRefPicSet *r = &sets[idx];
    memset(r, 0, sizeof(*r));
    if (idx != 0) r->flags.inter_ref_pic_set_prediction_flag = br_u1(br);
    if (r->flags.inter_ref_pic_set_prediction_flag) {
        if (idx == num_st_rps) r->delta_idx_minus1 = br_ue(br);
        H265StRpsComputed ref = {0};
        if (r->delta_idx_minus1 < (uint32_t)idx) {
            int ref_idx = idx - 1 - (int)r->delta_idx_minus1;
            h265_compute_st_rps(sets, ref_idx, num_st_rps, NULL, &ref);
        }
        r->flags.delta_rps_sign = br_u1(br);
        r->abs_delta_rps_minus1 = (uint16_t)br_ue(br);
        for (int j = 0; j <= ref.num_pics && j < 16; j++) {
            uint8_t used = (uint8_t)br_u1(br);
            uint8_t use = used ? 1 : (uint8_t)br_u1(br);
            if (used) r->used_by_curr_pic_flag |= (1U << j);
            if (use)  r->use_delta_flag |= (1U << j);
        }
    } else {
        uint32_t nneg = br_ue(br);
        uint32_t npos = br_ue(br);
        if (nneg > 15) nneg = 15;
        if (npos > 15 - nneg) npos = 15 - nneg;
        r->num_negative_pics = (uint8_t)nneg;
        r->num_positive_pics = (uint8_t)npos;
        for (int j = 0; j < r->num_negative_pics && j < 16; j++) {
            r->delta_poc_s0_minus1[j] = (uint16_t)br_ue(br);
            if (br_u1(br)) r->used_by_curr_pic_s0_flag |= (1U << j);
        }
        for (int j = 0; j < r->num_positive_pics && j < 16; j++) {
            r->delta_poc_s1_minus1[j] = (uint16_t)br_ue(br);
            if (br_u1(br)) r->used_by_curr_pic_s1_flag |= (1U << j);
        }
    }
}

static void h265_parse_vps(XeDecParser *p, const uint8_t *nal, size_t len) {
    if (len < 6) return;
    uint8_t rbsp[1024];
    size_t rlen = xedec_nal_to_rbsp(nal + 2, len - 2, rbsp, sizeof(rbsp));
    XeBitReader br; br_init(&br, rbsp, rlen);
    uint8_t id = (uint8_t)br_u(&br, 4);
    if (id >= H265_MAX_VPS) return;
    H265VpsSlot *slot = &p->h265_vps[id];
    memset(slot, 0, sizeof(*slot));
    slot->valid = true;
    slot->std.vps_video_parameter_set_id = id;
    br_u(&br, 2); /* base_layer_internal + available */
    br_u(&br, 6); /* max_layers_minus1 */
    slot->std.vps_max_sub_layers_minus1 = (uint8_t)br_u(&br, 3);
    slot->std.flags.vps_temporal_id_nesting_flag = br_u1(&br);
    br_u(&br, 16);
    h265_parse_ptl(&br, slot->std.vps_max_sub_layers_minus1, &slot->ptl);
    slot->std.flags.vps_sub_layer_ordering_info_present_flag = br_u1(&br);
    int st = slot->std.flags.vps_sub_layer_ordering_info_present_flag ? 0 : slot->std.vps_max_sub_layers_minus1;
    for (int i = st; i <= slot->std.vps_max_sub_layers_minus1 && i < (int)STD_VIDEO_H265_SUBLAYERS_LIST_SIZE; i++) {
        slot->dpb_mgr.max_dec_pic_buffering_minus1[i] = (uint8_t)br_ue(&br);
        slot->dpb_mgr.max_num_reorder_pics[i] = (uint8_t)br_ue(&br);
        slot->dpb_mgr.max_latency_increase_plus1[i] = br_ue(&br);
    }
    slot->std.pDecPicBufMgr = &slot->dpb_mgr;
    slot->std.pProfileTierLevel = &slot->ptl;
    p->params_dirty = true;
}

static void h265_parse_sps(XeDecParser *p, const uint8_t *nal, size_t len) {
    if (len < 6) return;
    uint8_t rbsp[2048];
    size_t rlen = xedec_nal_to_rbsp(nal + 2, len - 2, rbsp, sizeof(rbsp));
    XeBitReader br; br_init(&br, rbsp, rlen);

    uint8_t vps_id = (uint8_t)br_u(&br, 4);
    uint8_t max_sub = (uint8_t)br_u(&br, 3);
    if (max_sub >= (uint8_t)STD_VIDEO_H265_SUBLAYERS_LIST_SIZE) return;
    uint8_t nesting = (uint8_t)br_u1(&br);
    StdVideoH265ProfileTierLevel ptl = {0};
    h265_parse_ptl(&br, max_sub, &ptl);

    uint32_t sps_id = br_ue(&br);
    if (sps_id >= H265_MAX_SPS) return;
    H265SpsSlot *slot = &p->h265_sps[sps_id];
    memset(slot, 0, sizeof(*slot));
    slot->valid = true;
    slot->ptl = ptl;
    StdVideoH265SequenceParameterSet *s = &slot->std;
    s->sps_video_parameter_set_id = vps_id;
    s->sps_max_sub_layers_minus1 = max_sub;
    s->flags.sps_temporal_id_nesting_flag = nesting;
    s->sps_seq_parameter_set_id = (uint8_t)sps_id;
    s->chroma_format_idc = (StdVideoH265ChromaFormatIdc)br_ue(&br);
    if (s->chroma_format_idc == STD_VIDEO_H265_CHROMA_FORMAT_IDC_444)
        s->flags.separate_colour_plane_flag = br_u1(&br);
    s->pic_width_in_luma_samples = br_ue(&br);
    s->pic_height_in_luma_samples = br_ue(&br);
    s->flags.conformance_window_flag = br_u1(&br);
    if (s->flags.conformance_window_flag) {
        s->conf_win_left_offset = br_ue(&br);
        s->conf_win_right_offset = br_ue(&br);
        s->conf_win_top_offset = br_ue(&br);
        s->conf_win_bottom_offset = br_ue(&br);
    }
    s->bit_depth_luma_minus8 = (uint8_t)br_ue(&br);
    s->bit_depth_chroma_minus8 = (uint8_t)br_ue(&br);
    uint32_t log2_max_poc_m4 = br_ue(&br);
    if (log2_max_poc_m4 > 12) { slot->valid = false; return; }
    s->log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)log2_max_poc_m4;
    s->flags.sps_sub_layer_ordering_info_present_flag = br_u1(&br);
    int st = s->flags.sps_sub_layer_ordering_info_present_flag ? 0 : max_sub;
    for (int i = st; i <= max_sub && i < (int)STD_VIDEO_H265_SUBLAYERS_LIST_SIZE; i++) {
        slot->dpb_mgr.max_dec_pic_buffering_minus1[i] = (uint8_t)br_ue(&br);
        slot->dpb_mgr.max_num_reorder_pics[i] = (uint8_t)br_ue(&br);
        slot->dpb_mgr.max_latency_increase_plus1[i] = br_ue(&br);
    }
    s->log2_min_luma_coding_block_size_minus3 = (uint8_t)br_ue(&br);
    s->log2_diff_max_min_luma_coding_block_size = (uint8_t)br_ue(&br);
    s->log2_min_luma_transform_block_size_minus2 = (uint8_t)br_ue(&br);
    s->log2_diff_max_min_luma_transform_block_size = (uint8_t)br_ue(&br);
    s->max_transform_hierarchy_depth_inter = (uint8_t)br_ue(&br);
    s->max_transform_hierarchy_depth_intra = (uint8_t)br_ue(&br);
    s->flags.scaling_list_enabled_flag = br_u1(&br);
    h265_default_scaling(&slot->scaling);
    if (s->flags.scaling_list_enabled_flag) {
        s->flags.sps_scaling_list_data_present_flag = br_u1(&br);
        if (s->flags.sps_scaling_list_data_present_flag) h265_parse_scaling_list(&br, &slot->scaling);
    }
    s->flags.amp_enabled_flag = br_u1(&br);
    s->flags.sample_adaptive_offset_enabled_flag = br_u1(&br);
    s->flags.pcm_enabled_flag = br_u1(&br);
    if (s->flags.pcm_enabled_flag) {
        s->pcm_sample_bit_depth_luma_minus1 = (uint8_t)br_u(&br, 4);
        s->pcm_sample_bit_depth_chroma_minus1 = (uint8_t)br_u(&br, 4);
        s->log2_min_pcm_luma_coding_block_size_minus3 = (uint8_t)br_ue(&br);
        s->log2_diff_max_min_pcm_luma_coding_block_size = (uint8_t)br_ue(&br);
        s->flags.pcm_loop_filter_disabled_flag = br_u1(&br);
    }
    uint32_t num_st_rps = br_ue(&br);
    if (num_st_rps > 64) { slot->valid = false; return; }
    s->num_short_term_ref_pic_sets = (uint8_t)num_st_rps;
    for (int i = 0; i < (int)num_st_rps; i++) {
        h265_parse_st_rps(&br, i, (int)num_st_rps, slot->rps);
    }
    s->flags.long_term_ref_pics_present_flag = br_u1(&br);
    if (s->flags.long_term_ref_pics_present_flag) {
        s->num_long_term_ref_pics_sps = (uint8_t)br_ue(&br);
        int poc_bits = s->log2_max_pic_order_cnt_lsb_minus4 + 4;
        for (int i = 0; i < s->num_long_term_ref_pics_sps && i < 32; i++) {
            slot->lt_rps.lt_ref_pic_poc_lsb_sps[i] = br_u(&br, poc_bits);
            if (br_u1(&br)) slot->lt_rps.used_by_curr_pic_lt_sps_flag |= (1U << i);
        }
    }
    s->flags.sps_temporal_mvp_enabled_flag = br_u1(&br);
    s->flags.strong_intra_smoothing_enabled_flag = br_u1(&br);
    s->pProfileTierLevel = &slot->ptl;
    s->pDecPicBufMgr = &slot->dpb_mgr;
    s->pScalingLists = &slot->scaling;
    s->pShortTermRefPicSet = slot->rps;
    s->pLongTermRefPicsSps = &slot->lt_rps;

    uint32_t sub_w = (s->chroma_format_idc == 1 || s->chroma_format_idc == 2) ? 2U : 1U;
    uint32_t sub_h = (s->chroma_format_idc == 1) ? 2U : 1U;
    p->cur_width = (int32_t)s->pic_width_in_luma_samples;
    p->cur_height = (int32_t)s->pic_height_in_luma_samples;
    p->crop_x = (int32_t)(s->conf_win_left_offset * sub_w);
    p->crop_y = (int32_t)(s->conf_win_top_offset * sub_h);
    p->crop_w = p->cur_width - (int32_t)((s->conf_win_left_offset + s->conf_win_right_offset) * sub_w);
    p->crop_h = p->cur_height - (int32_t)((s->conf_win_top_offset + s->conf_win_bottom_offset) * sub_h);
    if (p->crop_w <= 0 || p->crop_h <= 0) { p->crop_x = 0; p->crop_y = 0; p->crop_w = p->cur_width; p->crop_h = p->cur_height; }
    p->bit_depth = 8 + s->bit_depth_luma_minus8;
    int max_dpb = slot->dpb_mgr.max_dec_pic_buffering_minus1[max_sub] + 2;
    if (max_dpb < 5) max_dpb = 5;
    if (max_dpb > 16) max_dpb = 16;
    p->dpb_slots = max_dpb;
    p->std_profile = (p->bit_depth > 8) ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN;
    if (ptl.general_profile_idc == STD_VIDEO_H265_PROFILE_IDC_MAIN ||
        ptl.general_profile_idc == STD_VIDEO_H265_PROFILE_IDC_MAIN_10) {
        p->std_profile = ptl.general_profile_idc;
    }
    p->h265_active_sps = (int32_t)sps_id;
    p->params_dirty = true;
}

static void h265_parse_pps(XeDecParser *p, const uint8_t *nal, size_t len) {
    if (len < 3) return;
    uint8_t rbsp[2048];
    size_t rlen = xedec_nal_to_rbsp(nal + 2, len - 2, rbsp, sizeof(rbsp));
    XeBitReader br; br_init(&br, rbsp, rlen);

    uint32_t pps_id = br_ue(&br);
    uint32_t sps_id = br_ue(&br);
    if (pps_id >= H265_MAX_PPS || sps_id >= H265_MAX_SPS) return;
    H265PpsSlot *slot = &p->h265_pps[pps_id];
    memset(slot, 0, sizeof(*slot));
    slot->valid = true;
    StdVideoH265PictureParameterSet *pp = &slot->std;
    pp->pps_pic_parameter_set_id = (uint8_t)pps_id;
    pp->pps_seq_parameter_set_id = (uint8_t)sps_id;
    pp->sps_video_parameter_set_id = p->h265_sps[sps_id].valid ? p->h265_sps[sps_id].std.sps_video_parameter_set_id : 0;

    pp->flags.dependent_slice_segments_enabled_flag = br_u1(&br);
    pp->flags.output_flag_present_flag = br_u1(&br);
    pp->num_extra_slice_header_bits = (uint8_t)br_u(&br, 3);
    pp->flags.sign_data_hiding_enabled_flag = br_u1(&br);
    pp->flags.cabac_init_present_flag = br_u1(&br);
    pp->num_ref_idx_l0_default_active_minus1 = (uint8_t)br_ue(&br);
    pp->num_ref_idx_l1_default_active_minus1 = (uint8_t)br_ue(&br);
    pp->init_qp_minus26 = (int8_t)br_se(&br);
    pp->flags.constrained_intra_pred_flag = br_u1(&br);
    pp->flags.transform_skip_enabled_flag = br_u1(&br);
    pp->flags.cu_qp_delta_enabled_flag = br_u1(&br);
    if (pp->flags.cu_qp_delta_enabled_flag) pp->diff_cu_qp_delta_depth = (uint8_t)br_ue(&br);
    pp->pps_cb_qp_offset = (int8_t)br_se(&br);
    pp->pps_cr_qp_offset = (int8_t)br_se(&br);
    pp->flags.pps_slice_chroma_qp_offsets_present_flag = br_u1(&br);
    pp->flags.weighted_pred_flag = br_u1(&br);
    pp->flags.weighted_bipred_flag = br_u1(&br);
    pp->flags.transquant_bypass_enabled_flag = br_u1(&br);
    pp->flags.tiles_enabled_flag = br_u1(&br);
    pp->flags.entropy_coding_sync_enabled_flag = br_u1(&br);
    if (pp->flags.tiles_enabled_flag) {
        pp->num_tile_columns_minus1 = (uint8_t)br_ue(&br);
        pp->num_tile_rows_minus1 = (uint8_t)br_ue(&br);
        pp->flags.uniform_spacing_flag = br_u1(&br);
        if (!pp->flags.uniform_spacing_flag) {
            for (int i = 0; i < pp->num_tile_columns_minus1 && i < 19; i++) pp->column_width_minus1[i] = (uint16_t)br_ue(&br);
            for (int i = 0; i < pp->num_tile_rows_minus1 && i < 21; i++) pp->row_height_minus1[i] = (uint16_t)br_ue(&br);
        }
        pp->flags.loop_filter_across_tiles_enabled_flag = br_u1(&br);
    } else {
        pp->flags.loop_filter_across_tiles_enabled_flag = 1;
    }
    pp->flags.pps_loop_filter_across_slices_enabled_flag = br_u1(&br);
    pp->flags.deblocking_filter_control_present_flag = br_u1(&br);
    if (pp->flags.deblocking_filter_control_present_flag) {
        pp->flags.deblocking_filter_override_enabled_flag = br_u1(&br);
        pp->flags.pps_deblocking_filter_disabled_flag = br_u1(&br);
        if (!pp->flags.pps_deblocking_filter_disabled_flag) {
            pp->pps_beta_offset_div2 = (int8_t)br_se(&br);
            pp->pps_tc_offset_div2 = (int8_t)br_se(&br);
        }
    }
    h265_default_scaling(&slot->scaling);
    pp->flags.pps_scaling_list_data_present_flag = br_u1(&br);
    if (pp->flags.pps_scaling_list_data_present_flag) h265_parse_scaling_list(&br, &slot->scaling);
    pp->flags.lists_modification_present_flag = br_u1(&br);
    pp->log2_parallel_merge_level_minus2 = (uint8_t)br_ue(&br);
    pp->flags.slice_segment_header_extension_present_flag = br_u1(&br);
    pp->pScalingLists = &slot->scaling;
    p->params_dirty = true;
}

int xedec_h265_init(XeDecParser *p, const uint8_t *extra, size_t len) {
    p->nal_len_size = 4;
    p->std_profile = STD_VIDEO_H265_PROFILE_IDC_MAIN;
    p->bit_depth = 8;
    p->dpb_slots = 8;
    p->cur_width = p->hint_width;
    p->cur_height = p->hint_height;
    p->crop_w = p->hint_width;
    p->crop_h = p->hint_height;
    p->h265_active_sps = -1;
    if (!extra || len < 23) return 0;

    p->nal_len_size = (extra[21] & 0x03) + 1;
    int num_arrays = extra[22];
    size_t pos = 23;
    for (int a = 0; a < num_arrays && pos + 3 <= len; a++) {
        uint8_t ntype = extra[pos] & 0x3f;
        uint16_t cnt = (uint16_t)((extra[pos + 1] << 8) | extra[pos + 2]);
        pos += 3;
        for (int i = 0; i < cnt && pos + 2 <= len; i++) {
            uint16_t nlen = (uint16_t)((extra[pos] << 8) | extra[pos + 1]);
            pos += 2;
            if (pos + nlen <= len && nlen > 0) {
                if (ntype == 32) h265_parse_vps(p, extra + pos, nlen);
                else if (ntype == 33) h265_parse_sps(p, extra + pos, nlen);
                else if (ntype == 34) h265_parse_pps(p, extra + pos, nlen);
            }
            pos += nlen;
        }
    }
    return 0;
}

bool xedec_h265_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out,
                              void *scratch, size_t scratch_sz) {
    struct H265ParamScratch {
        StdVideoH265VideoParameterSet vps[H265_MAX_VPS];
        StdVideoH265SequenceParameterSet sps[H265_MAX_SPS];
        StdVideoH265PictureParameterSet pps[H265_MAX_PPS];
        VkVideoDecodeH265SessionParametersAddInfoKHR add;
        VkVideoDecodeH265SessionParametersCreateInfoKHR ci;
    };
    if (scratch_sz < sizeof(struct H265ParamScratch)) return false;
    struct H265ParamScratch *sc = (struct H265ParamScratch *)scratch;
    memset(sc, 0, sizeof(*sc));
    uint32_t nv = 0, ns = 0, np = 0;
    for (int i = 0; i < H265_MAX_VPS; i++) if (p->h265_vps[i].valid) sc->vps[nv++] = p->h265_vps[i].std;
    for (int i = 0; i < H265_MAX_SPS; i++) if (p->h265_sps[i].valid) sc->sps[ns++] = p->h265_sps[i].std;
    for (int i = 0; i < H265_MAX_PPS; i++) if (p->h265_pps[i].valid) sc->pps[np++] = p->h265_pps[i].std;
    if (ns == 0 || np == 0) return false;
    sc->add.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
    sc->add.stdVPSCount = nv; sc->add.pStdVPSs = nv ? sc->vps : NULL;
    sc->add.stdSPSCount = ns; sc->add.pStdSPSs = sc->sps;
    sc->add.stdPPSCount = np; sc->add.pStdPPSs = sc->pps;
    sc->ci.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR;
    sc->ci.maxStdVPSCount = 16; sc->ci.maxStdSPSCount = 16; sc->ci.maxStdPPSCount = 64;
    sc->ci.pParametersAddInfo = &sc->add;
    out->pNext = &sc->ci;
    return true;
}

static int h265_find_dpb_by_poc(const XeDecParser *p, int32_t poc) {
    int max_slots = p->dpb_slots > 16 ? 16 : p->dpb_slots;
    for (int i = 0; i < max_slots; i++) {
        if (p->h265_dpb[i].in_use && p->h265_dpb[i].poc == poc) return i;
    }
    return -1;
}

static int h265_alloc_dpb_slot(XeDecParser *p, int32_t poc, const uint8_t keep_mask[16]) {
    int free_idx = -1, evict_idx = 0;
    int max_slots = p->dpb_slots > 16 ? 16 : p->dpb_slots;
    for (int i = 0; i < max_slots; i++) {
        if (!p->h265_dpb[i].in_use) { free_idx = i; break; }
        if (!keep_mask[i]) evict_idx = i;
    }
    int slot = (free_idx >= 0) ? free_idx : evict_idx;
    p->h265_dpb[slot].in_use = true;
    p->h265_dpb[slot].is_long_term = false;
    p->h265_dpb[slot].poc = poc;
    return slot;
}

int xedec_h265_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                            XeDecFrameCallback cb, void *ctx) {
    if (!buf || len < p->nal_len_size) return 0;
    p->staging_bs.size = 0;
    uint32_t slice_offsets[XEDEC_MAX_SLICES];
    uint32_t slice_count = 0;

    bool have_slice = false;
    bool irap = false, idr = false, is_ref = true, st_rps_sps_flag = false;
    uint8_t vps_id = 0, sps_id = 0, pps_id = 0;
    int32_t poc_val = 0;
    uint16_t num_bits_st_rps = 0;
    uint8_t num_delta_pocs_of_ref = 0;
    uint8_t st_curr_before[8], st_curr_after[8], lt_curr[8];
    uint8_t keep_mask[16] = {0};
    memset(st_curr_before, 0xff, sizeof(st_curr_before));
    memset(st_curr_after,  0xff, sizeof(st_curr_after));
    memset(lt_curr,        0xff, sizeof(lt_curr));

    size_t pos = 0;
    while (pos + p->nal_len_size <= len) {
        uint32_t nlen = read_be_n(buf + pos, p->nal_len_size);
        pos += p->nal_len_size;
        if (nlen < 2 || pos + nlen > len) break;
        const uint8_t *nal = buf + pos;
        pos += nlen;

        uint8_t ntype = (nal[0] >> 1) & 0x3f;
        uint8_t tid = nal[1] & 0x07;
        uint8_t temporal_id = (tid > 0) ? (tid - 1) : 0;

        if (ntype == 32) { h265_parse_vps(p, nal, nlen); continue; }
        if (ntype == 33) { h265_parse_sps(p, nal, nlen); continue; }
        if (ntype == 34) { h265_parse_pps(p, nal, nlen); continue; }
        if (ntype > 21) continue; /* SEI, AUD, EOS, etc. */

        size_t start_off = p->staging_bs.size;
        if (!xedec_buf_reserve(&p->staging_bs.data, &p->staging_bs.cap, start_off + 3 + nlen))
            return -1;
        p->staging_bs.data[start_off + 0] = 0x00;
        p->staging_bs.data[start_off + 1] = 0x00;
        p->staging_bs.data[start_off + 2] = 0x01;
        memcpy(p->staging_bs.data + start_off + 3, nal, nlen);
        p->staging_bs.size = start_off + 3 + nlen;
        if (slice_count < XEDEC_MAX_SLICES) slice_offsets[slice_count++] = (uint32_t)start_off;

        if (!have_slice && nlen >= 3) {
            uint8_t rbsp[512];
            size_t rlen = xedec_nal_to_rbsp(nal + 2, (nlen - 2 > 512 ? 512 : nlen - 2), rbsp, sizeof(rbsp));
            XeBitReader br; br_init(&br, rbsp, rlen);
            uint8_t first_slice = (uint8_t)br_u1(&br);
            if (!first_slice) continue;
            irap = (ntype >= 16 && ntype <= 23);
            idr = (ntype == 19 || ntype == 20);
            if (irap) br_u1(&br); /* no_output_of_prior_pics_flag */
            pps_id = (uint8_t)br_ue(&br);
            const H265PpsSlot *pps = (pps_id < H265_MAX_PPS && p->h265_pps[pps_id].valid) ? &p->h265_pps[pps_id] : NULL;
            const H265SpsSlot *sps = (pps && pps->std.pps_seq_parameter_set_id < H265_MAX_SPS && p->h265_sps[pps->std.pps_seq_parameter_set_id].valid)
                                     ? &p->h265_sps[pps->std.pps_seq_parameter_set_id]
                                     : (p->h265_active_sps >= 0 ? &p->h265_sps[p->h265_active_sps] : NULL);
            if (!sps || !pps) continue;
            sps_id = sps->std.sps_seq_parameter_set_id;
            vps_id = sps->std.sps_video_parameter_set_id;

            /* RASL_R/N(8,9), RADL_R/N(6,7), TRAIL_N(0), TSA_N(2), STSA_N(4) - N=even<16 means non-ref! */
            if (ntype < 16 && (ntype & 1) == 0) is_ref = false;
            else is_ref = true;

            /* dependent_slice_segment_flag only if !first_slice (already skipped above) */
            if (pps->std.num_extra_slice_header_bits) br_u(&br, pps->std.num_extra_slice_header_bits);
            uint32_t stype = br_ue(&br); (void)stype;
            if (pps->std.flags.output_flag_present_flag) br_u1(&br);
            if (sps->std.flags.separate_colour_plane_flag) br_u(&br, 2);

            if (idr) {
                poc_val = 0;
                p->h265_prev_poc_lsb = 0;
                p->h265_prev_poc_msb = 0;
                p->h265_have_prev_tid0 = true;
                memset(p->h265_dpb, 0, sizeof(p->h265_dpb));
            } else {
                int poc_bits = sps->std.log2_max_pic_order_cnt_lsb_minus4 + 4;
                int32_t max_poc_lsb = 1 << poc_bits;
                int32_t poc_lsb = (int32_t)br_u(&br, poc_bits);
                int32_t poc_msb = p->h265_prev_poc_msb;
                if (p->h265_have_prev_tid0) {
                    if ((poc_lsb < p->h265_prev_poc_lsb) &&
                        ((p->h265_prev_poc_lsb - poc_lsb) >= (max_poc_lsb / 2))) {
                        poc_msb += max_poc_lsb;
                    } else if ((poc_lsb > p->h265_prev_poc_lsb) &&
                               ((poc_lsb - p->h265_prev_poc_lsb) > (max_poc_lsb / 2))) {
                        poc_msb -= max_poc_lsb;
                    }
                }
                if (irap && (ntype == 16 || ntype == 17 || ntype == 18 || ntype == 21)) {
                    /* CRA/BLA: keep simple MSB=0 on BLA(16..18) */
                    if (ntype <= 18) poc_msb = 0;
                }
                poc_val = poc_msb + poc_lsb;
                if (temporal_id == 0 && (ntype != 6 && ntype != 7 && ntype != 8 && ntype != 9 && !(ntype < 16 && (ntype & 1) == 0))) {
                    p->h265_prev_poc_lsb = poc_lsb;
                    p->h265_prev_poc_msb = poc_msb;
                    p->h265_have_prev_tid0 = true;
                }

                st_rps_sps_flag = br_u1(&br) != 0;
                int rps_idx = 0;
                StdVideoH265ShortTermRefPicSet slice_rps = {0};
                if (!st_rps_sps_flag) {
                    size_t rps_start_bit = br.bit_pos;
                    rps_idx = sps->std.num_short_term_ref_pic_sets;
                    if (rps_idx > 64) continue;
                    H265SpsSlot *mut_sps = &p->h265_sps[sps_id];
                    h265_parse_st_rps(&br, rps_idx, rps_idx, mut_sps->rps);
                    slice_rps = mut_sps->rps[rps_idx];
                    num_bits_st_rps = (uint16_t)(br.bit_pos - rps_start_bit);
                } else {
                    if (sps->std.num_short_term_ref_pic_sets > 1) {
                        int bits = xedec_ceil_log2(sps->std.num_short_term_ref_pic_sets);
                        rps_idx = (int)br_u(&br, bits);
                    }
                    if (rps_idx < 0 || rps_idx >= sps->std.num_short_term_ref_pic_sets || rps_idx > 64) continue;
                    num_bits_st_rps = 0;
                }

                H265StRpsComputed rps;
                h265_compute_st_rps(sps->rps, rps_idx, sps->std.num_short_term_ref_pic_sets,
                                    st_rps_sps_flag ? NULL : &slice_rps, &rps);
                num_delta_pocs_of_ref = (uint8_t)rps.num_pics;
                int bi = 0, ai = 0;
                for (int j = 0; j < rps.num_neg; j++) {
                    int32_t rp = poc_val + rps.delta_poc[j];
                    int ds = h265_find_dpb_by_poc(p, rp);
                    if (ds >= 0) {
                        keep_mask[ds] = 1;
                        if (rps.used[j] && bi < 8) st_curr_before[bi++] = (uint8_t)ds;
                    }
                }
                for (int j = 0; j < rps.num_pos; j++) {
                    int32_t rp = poc_val + rps.delta_poc[rps.num_neg + j];
                    int ds = h265_find_dpb_by_poc(p, rp);
                    if (ds >= 0) {
                        keep_mask[ds] = 1;
                        if (rps.used[rps.num_neg + j] && ai < 8) st_curr_after[ai++] = (uint8_t)ds;
                    }
                }
            }
            have_slice = true;
        }
    }

    if (!have_slice || slice_count == 0) return 0;

    XeDecParsedFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.codec = XEDEC_CODEC_H265;
    frame.is_key = irap;
    frame.is_reference = is_ref;
    frame.display_poc = poc_val;
    frame.width = p->cur_width;
    frame.height = p->cur_height;
    frame.crop_x = p->crop_x; frame.crop_y = p->crop_y;
    frame.crop_w = p->crop_w; frame.crop_h = p->crop_h;
    frame.bit_depth = p->bit_depth;
    frame.params_dirty = p->params_dirty;
    p->params_dirty = false;
    frame.bs_data = p->staging_bs.data;
    frame.bs_size = p->staging_bs.size;

    uint32_t rc = 0;
    int max_slots = p->dpb_slots > 16 ? 16 : p->dpb_slots;
    for (int i = 0; i < max_slots; i++) {
        if (!p->h265_dpb[i].in_use) continue;
        if (!keep_mask[i]) { p->h265_dpb[i].in_use = false; continue; }
        frame.u.h265.ref_info[rc].PicOrderCntVal = p->h265_dpb[i].poc;
        frame.u.h265.ref_info[rc].flags.used_for_long_term_reference = p->h265_dpb[i].is_long_term ? 1U : 0U;
        frame.u.h265.ref_dpb[rc].sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR;
        frame.u.h265.ref_dpb[rc].pStdReferenceInfo = &frame.u.h265.ref_info[rc];
        frame.u.h265.ref_slots[rc] = i;
        rc++;
    }
    frame.u.h265.ref_count = rc;

    if (is_ref) {
        frame.setup_slot = h265_alloc_dpb_slot(p, poc_val, keep_mask);
        frame.u.h265.setup_std_ref.PicOrderCntVal = poc_val;
        frame.u.h265.setup_dpb.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_DPB_SLOT_INFO_KHR;
        frame.u.h265.setup_dpb.pStdReferenceInfo = &frame.u.h265.setup_std_ref;
    } else {
        frame.setup_slot = -1;
    }

    frame.u.h265.std_pic.flags.IrapPicFlag = irap ? 1U : 0U;
    frame.u.h265.std_pic.flags.IdrPicFlag = idr ? 1U : 0U;
    frame.u.h265.std_pic.flags.IsReference = is_ref ? 1U : 0U;
    frame.u.h265.std_pic.flags.short_term_ref_pic_set_sps_flag = st_rps_sps_flag ? 1U : 0U;
    frame.u.h265.std_pic.sps_video_parameter_set_id = vps_id;
    frame.u.h265.std_pic.pps_seq_parameter_set_id = sps_id;
    frame.u.h265.std_pic.pps_pic_parameter_set_id = pps_id;
    frame.u.h265.std_pic.PicOrderCntVal = poc_val;
    frame.u.h265.std_pic.NumDeltaPocsOfRefRpsIdx = num_delta_pocs_of_ref;
    frame.u.h265.std_pic.NumBitsForSTRefPicSetInSlice = num_bits_st_rps;
    memcpy(frame.u.h265.std_pic.RefPicSetStCurrBefore, st_curr_before, 8);
    memcpy(frame.u.h265.std_pic.RefPicSetStCurrAfter, st_curr_after, 8);
    memcpy(frame.u.h265.std_pic.RefPicSetLtCurr, lt_curr, 8);

    memcpy(frame.u.h265.slice_offsets, slice_offsets, slice_count * sizeof(uint32_t));
    frame.u.h265.vk_pic.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PICTURE_INFO_KHR;
    frame.u.h265.vk_pic.pStdPictureInfo = &frame.u.h265.std_pic;
    frame.u.h265.vk_pic.sliceSegmentCount = slice_count;
    frame.u.h265.vk_pic.pSliceSegmentOffsets = frame.u.h265.slice_offsets;

    return cb(ctx, &frame);
}
