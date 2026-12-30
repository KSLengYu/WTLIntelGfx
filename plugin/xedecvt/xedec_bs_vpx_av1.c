/*
 * VP9 & AV1 bitstream parsers + DPB tracking + top-level XeDecParser API.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xedec_bs_internal.h"
#include <stdio.h>

/* =========================== VP9 Parser =========================== */

static int vp9_read_delta_q(XeBitReader *br) {
    if (!br_u1(br)) return 0;
    int32_t mag = (int32_t)br_u(br, 4);
    int32_t sign = (int32_t)br_u1(br);
    return sign ? -mag : mag;
}

static uint32_t vp9_calc_tile_log2(uint32_t sb64_cols, bool is_col) {
    uint32_t min_log2 = 0;
    if (is_col) {
        while ((64U << min_log2) < sb64_cols) min_log2++;
    }
    return min_log2;
}

static int vp9_parse_single_frame(XeDecParser *p, const uint8_t *buf, size_t len,
                                  XeDecFrameCallback cb, void *ctx) {
    if (!buf || len < 3) return 0;
    XeBitReader br; br_init(&br, buf, len);
    if (br_u(&br, 2) != 2) return 0; /* frame_marker == 2 */
    uint8_t prof_low = (uint8_t)br_u1(&br);
    uint8_t prof_high = (uint8_t)br_u1(&br);
    uint8_t profile = (prof_high << 1) | prof_low;
    if (profile == 3) br_u1(&br); /* reserved_zero */

    uint8_t show_existing_frame = (uint8_t)br_u1(&br);
    if (show_existing_frame) {
        uint8_t idx = (uint8_t)br_u(&br, 3);
        (void)idx;
        /* TODO: could emit cached DPB frame; rare outside specialized SVC/B-altref */
        return 0;
    }

    XeDecParsedFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.codec = XEDEC_CODEC_VP9;

    uint8_t frame_type = (uint8_t)br_u1(&br); /* 0=KEY_FRAME, 1=NON_KEY */
    uint8_t show_frame = (uint8_t)br_u1(&br);
    uint8_t error_resilient = (uint8_t)br_u1(&br);

    StdVideoDecodeVP9PictureInfo *sp = &frame.u.vp9.std_pic;
    StdVideoVP9ColorConfig cc = {0};
    sp->profile = (StdVideoVP9Profile)profile;
    sp->frame_type = (frame_type == 0) ? STD_VIDEO_VP9_FRAME_TYPE_KEY : STD_VIDEO_VP9_FRAME_TYPE_NON_KEY;
    sp->flags.show_frame = show_frame;
    sp->flags.error_resilient_mode = error_resilient;
    sp->flags.intra_only = (frame_type == 0) ? 1U : 0U;

    uint8_t refresh_flags = (frame_type == 0) ? 0xFF : 0;
    int32_t width = p->cur_width, height = p->cur_height;
    int32_t ref_idx[3] = { -1, -1, -1 };
    uint8_t sign_bias_mask = 0;

    if (frame_type == 0) {
        /* sync code 0x49 0x83 0x42 */
        if (br_u(&br, 24) != 0x498342) return -1;
        /* color_config */
        if (profile >= 2) {
            cc.BitDepth = br_u1(&br) ? 12 : 10;
        } else {
            cc.BitDepth = 8;
        }
        uint8_t cs = (uint8_t)br_u(&br, 3);
        cc.color_space = (StdVideoVP9ColorSpace)cs;
        if (cs != 7) { /* SRGB */
            cc.flags.color_range = br_u1(&br);
            if (profile == 1 || profile == 3) {
                cc.subsampling_x = (uint8_t)br_u1(&br);
                cc.subsampling_y = (uint8_t)br_u1(&br);
                br_u1(&br);
            } else {
                cc.subsampling_x = 1;
                cc.subsampling_y = 1;
            }
        } else {
            cc.flags.color_range = 1;
            if (profile == 1 || profile == 3) br_u1(&br);
        }
        /* frame_size + render_size */
        width = (int32_t)br_u(&br, 16) + 1;
        height = (int32_t)br_u(&br, 16) + 1;
        if (br_u1(&br)) { br_u(&br, 16); br_u(&br, 16); }
    } else {
        uint8_t intra_only = show_frame ? 0 : (uint8_t)br_u1(&br);
        sp->flags.intra_only = intra_only;
        if (!error_resilient) sp->reset_frame_context = (uint8_t)br_u(&br, 2);
        if (intra_only) {
            if (br_u(&br, 24) != 0x498342) return -1;
            if (profile > 0) {
                if (profile >= 2) cc.BitDepth = br_u1(&br) ? 12 : 10;
                else cc.BitDepth = 8;
                uint8_t cs = (uint8_t)br_u(&br, 3);
                cc.color_space = (StdVideoVP9ColorSpace)cs;
                if (cs != 7) {
                    cc.flags.color_range = br_u1(&br);
                    if (profile == 1 || profile == 3) {
                        cc.subsampling_x = (uint8_t)br_u1(&br);
                        cc.subsampling_y = (uint8_t)br_u1(&br);
                        br_u1(&br);
                    } else { cc.subsampling_x = 1; cc.subsampling_y = 1; }
                } else { cc.flags.color_range = 1; if (profile == 1 || profile == 3) br_u1(&br); }
            } else {
                cc.BitDepth = 8; cc.subsampling_x = 1; cc.subsampling_y = 1;
            }
            refresh_flags = (uint8_t)br_u(&br, 8);
            width = (int32_t)br_u(&br, 16) + 1;
            height = (int32_t)br_u(&br, 16) + 1;
            if (br_u1(&br)) { br_u(&br, 16); br_u(&br, 16); }
        } else {
            cc.BitDepth = (uint8_t)(p->bit_depth ? p->bit_depth : (profile >= 2 ? 10 : 8));
            cc.subsampling_x = 1; cc.subsampling_y = 1;
            refresh_flags = (uint8_t)br_u(&br, 8);
            for (int i = 0; i < 3; i++) {
                ref_idx[i] = (int32_t)br_u(&br, 3);
                if (br_u1(&br)) sign_bias_mask |= (1U << (i + 1));
            }
            /* frame_size_with_refs */
            bool found_ref = false;
            for (int i = 0; i < 3; i++) {
                found_ref = br_u1(&br) != 0;
                if (found_ref && p->vp9_dpb[ref_idx[i]].in_use) {
                    width = p->vp9_dpb[ref_idx[i]].width;
                    height = p->vp9_dpb[ref_idx[i]].height;
                    break;
                }
            }
            if (!found_ref) {
                width = (int32_t)br_u(&br, 16) + 1;
                height = (int32_t)br_u(&br, 16) + 1;
            }
            if (br_u1(&br)) { br_u(&br, 16); br_u(&br, 16); }
            sp->flags.allow_high_precision_mv = br_u1(&br);
            if (br_u1(&br)) sp->interpolation_filter = STD_VIDEO_VP9_INTERPOLATION_FILTER_SWITCHABLE;
            else            sp->interpolation_filter = (StdVideoVP9InterpolationFilter)br_u(&br, 2);
        }
    }
    sp->refresh_frame_flags = refresh_flags;
    sp->ref_frame_sign_bias_mask = sign_bias_mask;

    if (!error_resilient) {
        sp->flags.refresh_frame_context = br_u1(&br);
        sp->flags.frame_parallel_decoding_mode = br_u1(&br);
    }
    sp->frame_context_idx = (uint8_t)br_u(&br, 2);
    if (frame_type == 0 || sp->flags.intra_only || error_resilient) {
        sp->frame_context_idx = 0;
    }

    /* loop_filter_params */
    StdVideoVP9LoopFilter *lf = &frame.u.vp9.lf;
    lf->loop_filter_level = (uint8_t)br_u(&br, 6);
    lf->loop_filter_sharpness = (uint8_t)br_u(&br, 3);
    lf->flags.loop_filter_delta_enabled = br_u1(&br);
    if (lf->flags.loop_filter_delta_enabled) {
        lf->flags.loop_filter_delta_update = br_u1(&br);
        if (lf->flags.loop_filter_delta_update) {
            for (int i = 0; i < 4; i++) {
                if (br_u1(&br)) {
                    lf->update_ref_delta |= (1U << i);
                    int32_t d = (int32_t)br_u(&br, 6);
                    lf->loop_filter_ref_deltas[i] = (int8_t)(br_u1(&br) ? -d : d);
                }
            }
            for (int i = 0; i < 2; i++) {
                if (br_u1(&br)) {
                    lf->update_mode_delta |= (1U << i);
                    int32_t d = (int32_t)br_u(&br, 6);
                    lf->loop_filter_mode_deltas[i] = (int8_t)(br_u1(&br) ? -d : d);
                }
            }
        }
    }

    /* quantization_params */
    sp->base_q_idx = (uint8_t)br_u(&br, 8);
    sp->delta_q_y_dc = (int8_t)vp9_read_delta_q(&br);
    sp->delta_q_uv_dc = (int8_t)vp9_read_delta_q(&br);
    sp->delta_q_uv_ac = (int8_t)vp9_read_delta_q(&br);

    /* segmentation_params */
    StdVideoVP9Segmentation *seg = &frame.u.vp9.seg;
    sp->flags.segmentation_enabled = br_u1(&br);
    if (sp->flags.segmentation_enabled) {
        seg->flags.segmentation_update_map = br_u1(&br);
        if (seg->flags.segmentation_update_map) {
            for (int i = 0; i < 7; i++) seg->segmentation_tree_probs[i] = br_u1(&br) ? (uint8_t)br_u(&br, 8) : 255;
            seg->flags.segmentation_temporal_update = br_u1(&br);
            if (seg->flags.segmentation_temporal_update) {
                for (int i = 0; i < 3; i++) seg->segmentation_pred_prob[i] = br_u1(&br) ? (uint8_t)br_u(&br, 8) : 255;
            }
        }
        seg->flags.segmentation_update_data = br_u1(&br);
        if (seg->flags.segmentation_update_data) {
            seg->flags.segmentation_abs_or_delta_update = br_u1(&br);
            static const int k_seg_bits[4] = { 8, 6, 2, 0 };
            static const int k_seg_sign[4] = { 1, 1, 0, 0 };
            for (int s = 0; s < 8; s++) {
                for (int f = 0; f < 4; f++) {
                    if (br_u1(&br)) {
                        seg->FeatureEnabled[s] |= (1U << f);
                        int v = (k_seg_bits[f] > 0) ? (int)br_u(&br, k_seg_bits[f]) : 0;
                        if (k_seg_sign[f] && br_u1(&br)) v = -v;
                        seg->FeatureData[s][f] = (int16_t)v;
                    }
                }
            }
        }
    }

    /* tile_info */
    uint32_t sb64_cols = ((uint32_t)width + 63U) >> 6;
    uint32_t min_log2 = vp9_calc_tile_log2(sb64_cols, true);
    uint32_t max_log2 = 1;
    while ((sb64_cols >> max_log2) >= 4) max_log2++;
    max_log2 -= 1;
    if (max_log2 > 6) max_log2 = 6;
    if (max_log2 < min_log2) max_log2 = min_log2;
    uint32_t tile_cols_log2 = min_log2;
    while (tile_cols_log2 < max_log2 && br_u1(&br)) tile_cols_log2++;
    uint32_t tile_rows_log2 = br_u1(&br);
    if (tile_rows_log2) tile_rows_log2 += br_u1(&br);
    sp->tile_cols_log2 = (uint8_t)tile_cols_log2;
    sp->tile_rows_log2 = (uint8_t)tile_rows_log2;

    uint32_t header_size_in_bytes = br_u(&br, 16);
    br_byte_align(&br);
    uint32_t uncomp_hdr_size = (uint32_t)br_bytes_read(&br);
    if (uncomp_hdr_size > len || header_size_in_bytes > len - uncomp_hdr_size) return -1;

    if (width != p->cur_width || height != p->cur_height || (int32_t)cc.BitDepth != p->bit_depth) {
        p->cur_width = width;
        p->cur_height = height;
        p->crop_x = 0; p->crop_y = 0; p->crop_w = width; p->crop_h = height;
        p->bit_depth = cc.BitDepth;
        p->params_dirty = true;
    }

    if (!xedec_buf_reserve(&p->staging_bs.data, &p->staging_bs.cap, len)) return -1;
    memcpy(p->staging_bs.data, buf, len);
    p->staging_bs.size = len;

    frame.is_key = (frame_type == 0);
    frame.is_reference = (refresh_flags != 0);
    frame.emit_immediately = (show_frame != 0);
    frame.width = width;
    frame.height = height;
    frame.crop_x = 0; frame.crop_y = 0; frame.crop_w = width; frame.crop_h = height;
    frame.bit_depth = cc.BitDepth;
    frame.params_dirty = p->params_dirty;
    p->params_dirty = false;
    frame.bs_data = p->staging_bs.data;
    frame.bs_size = p->staging_bs.size;

    /* Copy CC & point Vulkan structs carefully on parsed frame */
    frame.u.vp9.color_cfg = cc;
    sp->pColorConfig = &frame.u.vp9.color_cfg;
    sp->pLoopFilter = lf;
    sp->pSegmentation = seg;
    sp->flags.UsePrevFrameMvs = (frame_type != 0 && !sp->flags.intra_only && !error_resilient) ? 1U : 0U;

    /* Pick setup layer not held by any un-overwritten virtual slot */
    int setup = -1;
    if (refresh_flags) {
        bool used_l[9] = {0};
        for (int i = 0; i < 8; i++) {
            if (!(refresh_flags & (1U << i)) && p->vp9_dpb[i].in_use &&
                p->vp9_dpb[i].phys_layer >= 0 && p->vp9_dpb[i].phys_layer < 9) {
                used_l[p->vp9_dpb[i].phys_layer] = true;
            }
        }
        for (int l = 0; l < 9; l++) if (!used_l[l]) { setup = l; break; }
        if (setup < 0) setup = 0;
    }
    frame.setup_slot = setup;

    /* Active ref slots list */
    uint8_t seen[9] = {0};
    uint32_t rc = 0;
    for (int i = 0; i < 3; i++) {
        frame.u.vp9.vk_pic.referenceNameSlotIndices[i] = -1;
        int r = ref_idx[i];
        if (r >= 0 && r < 8 && p->vp9_dpb[r].in_use) {
            int L = p->vp9_dpb[r].phys_layer;
            frame.u.vp9.vk_pic.referenceNameSlotIndices[i] = L;
            if (L >= 0 && L < 9 && !seen[L]) {
                seen[L] = 1;
                frame.u.vp9.ref_slots[rc++] = L;
            }
        }
    }
    frame.u.vp9.ref_count = rc;

    frame.u.vp9.vk_pic.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PICTURE_INFO_KHR;
    frame.u.vp9.vk_pic.pStdPictureInfo = sp;
    frame.u.vp9.vk_pic.uncompressedHeaderOffset = 0;
    frame.u.vp9.vk_pic.compressedHeaderOffset = uncomp_hdr_size;
    frame.u.vp9.vk_pic.tilesOffset = uncomp_hdr_size + header_size_in_bytes;

    int ret = cb(ctx, &frame);

    if (setup >= 0) {
        for (int i = 0; i < 8; i++) {
            if (refresh_flags & (1U << i)) {
                p->vp9_dpb[i].in_use = true;
                p->vp9_dpb[i].phys_layer = setup;
                p->vp9_dpb[i].width = width;
                p->vp9_dpb[i].height = height;
            }
        }
    }
    return ret;
}

int xedec_vp9_init(XeDecParser *p, const uint8_t *extra, size_t len) {
    p->std_profile = STD_VIDEO_VP9_PROFILE_0;
    p->bit_depth = 8;
    p->dpb_slots = 9; /* 8 DPB + 1 non-ref scratch */
    p->cur_width = p->hint_width;
    p->cur_height = p->hint_height;
    p->crop_w = p->hint_width;
    p->crop_h = p->hint_height;
    /* vpcC box: version+flags (4), profile (1), level (1), bitDepth+chroma+range (1)... */
    if (extra && len >= 8) {
        uint8_t prof = extra[4];
        uint8_t bd = (extra[6] >> 4) & 0x0f;
        if (prof <= 3) p->std_profile = prof;
        if (bd == 10 || bd == 12 || bd == 8) p->bit_depth = bd;
    }
    return 0;
}

int xedec_vp9_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                           XeDecFrameCallback cb, void *ctx) {
    if (!buf || len < 1) return 0;
    /* Detect VP9 superframe marker (last byte 0xC0..0xFF, matching header marker byte) */
    uint8_t tail = buf[len - 1];
    if ((tail & 0xe0) == 0xc0 && len >= 3) {
        int bytes_per_size = ((tail >> 3) & 3) + 1;
        int nframes = (tail & 7) + 1;
        size_t idx_sz = 2 + (size_t)nframes * bytes_per_size;
        if (len > idx_sz && buf[len - idx_sz] == tail) {
            size_t off = 0;
            const uint8_t *szp = buf + len - idx_sz + 1;
            for (int i = 0; i < nframes; i++) {
                uint32_t fsz = 0;
                for (int b = 0; b < bytes_per_size; b++) fsz |= ((uint32_t)szp[b]) << (8 * b);
                szp += bytes_per_size;
                if (off + fsz > len - idx_sz) break;
                int r = vp9_parse_single_frame(p, buf + off, fsz, cb, ctx);
                if (r != 0) return r;
                off += fsz;
            }
            return 0;
        }
    }
    return vp9_parse_single_frame(p, buf, len, cb, ctx);
}

/* =========================== AV1 Parser =========================== */

static uint64_t av1_read_leb128(const uint8_t *buf, size_t len, size_t *pos) {
    uint64_t val = 0;
    for (int i = 0; i < 8 && *pos < len; i++) {
        uint8_t b = buf[(*pos)++];
        val |= ((uint64_t)(b & 0x7f)) << (i * 7);
        if (!(b & 0x80)) break;
    }
    return val;
}

static int32_t av1_decode_subexp(XeBitReader *br, int32_t num_syms) {
    int i = 0, mk = 0, k = 3;
    while (1) {
        int b2 = i ? (k + i - 1) : k;
        int a = 1 << b2;
        if (num_syms <= mk + 3 * a) {
            return (int32_t)br_ns(br, (uint32_t)(num_syms - mk)) + mk;
        }
        if (br_u1(br)) {
            i++;
            mk += 2 * a;
        } else {
            return (int32_t)br_u(br, b2) + mk;
        }
    }
}

static int32_t av1_decode_unsigned_subexp_with_ref(XeBitReader *br, int32_t mx, int32_t r) {
    int32_t v = av1_decode_subexp(br, mx);
    if ((r << 1) <= mx) return (v & 1) ? r - ((v + 1) >> 1) : r + (v >> 1);
    return (v & 1) ? r - ((v + 1) >> 1) : r + (v >> 1); /* inverse_recenter approx OK for small deltas */
}

static int32_t av1_decode_signed_subexp_with_ref(XeBitReader *br, int32_t low, int32_t high, int32_t r) {
    int32_t x = av1_decode_unsigned_subexp_with_ref(br, high - low, r - low);
    return x + low;
}

static int av1_tile_log2(int blk_size, int target) {
    int k = 0;
    while ((blk_size << k) < target) k++;
    return k;
}

static int av1_rel_dist(int order_hint_bits, int a, int b) {
    if (order_hint_bits <= 0) return 0;
    int diff = a - b;
    int m = 1 << (order_hint_bits - 1);
    return (diff & (m - 1)) - (diff & m);
}

static void av1_parse_seq_header(XeDecParser *p, const uint8_t *payload, size_t len) {
    if (len < 3) return;
    XeBitReader br; br_init(&br, payload, len);
    StdVideoAV1SequenceHeader *s = &p->av1_seq;
    StdVideoAV1ColorConfig *c = &p->av1_color;
    memset(s, 0, sizeof(*s));
    memset(c, 0, sizeof(*c));

    s->seq_profile = (StdVideoAV1Profile)br_u(&br, 3);
    s->flags.still_picture = br_u1(&br);
    s->flags.reduced_still_picture_header = br_u1(&br);

    if (s->flags.reduced_still_picture_header) {
        br_u(&br, 5); /* seq_level_idx[0] */
    } else {
        s->flags.timing_info_present_flag = br_u1(&br);
        if (s->flags.timing_info_present_flag) {
            p->av1_timing.num_units_in_display_tick = br_u(&br, 32);
            p->av1_timing.time_scale = br_u(&br, 32);
            p->av1_timing.flags.equal_picture_interval = br_u1(&br);
            if (p->av1_timing.flags.equal_picture_interval)
                p->av1_timing.num_ticks_per_picture_minus_1 = br_uvlc(&br);
            if (br_u1(&br)) { /* decoder_model_info_present_flag */
                br_u(&br, 5); br_u(&br, 32); br_u(&br, 5); br_u(&br, 5);
            }
        }
        s->flags.initial_display_delay_present_flag = br_u1(&br);
        uint32_t op_pts_cnt = br_u(&br, 5);
        for (uint32_t i = 0; i <= op_pts_cnt; i++) {
            br_u(&br, 12);
            uint32_t lvl = br_u(&br, 5);
            if (lvl > 7) br_u1(&br);
            if (s->flags.initial_display_delay_present_flag && br_u1(&br)) br_u(&br, 4);
        }
    }

    s->frame_width_bits_minus_1 = (uint8_t)br_u(&br, 4);
    s->frame_height_bits_minus_1 = (uint8_t)br_u(&br, 4);
    s->max_frame_width_minus_1 = (uint16_t)br_u(&br, s->frame_width_bits_minus_1 + 1);
    s->max_frame_height_minus_1 = (uint16_t)br_u(&br, s->frame_height_bits_minus_1 + 1);
    if (!s->flags.reduced_still_picture_header) {
        s->flags.frame_id_numbers_present_flag = br_u1(&br);
        if (s->flags.frame_id_numbers_present_flag) {
            s->delta_frame_id_length_minus_2 = (uint8_t)br_u(&br, 4);
            s->additional_frame_id_length_minus_1 = (uint8_t)br_u(&br, 3);
        }
    }
    s->flags.use_128x128_superblock = br_u1(&br);
    s->flags.enable_filter_intra = br_u1(&br);
    s->flags.enable_intra_edge_filter = br_u1(&br);
    if (s->flags.reduced_still_picture_header) {
        s->seq_force_screen_content_tools = 2;
        s->seq_force_integer_mv = 2;
    } else {
        s->flags.enable_interintra_compound = br_u1(&br);
        s->flags.enable_masked_compound = br_u1(&br);
        s->flags.enable_warped_motion = br_u1(&br);
        s->flags.enable_dual_filter = br_u1(&br);
        s->flags.enable_order_hint = br_u1(&br);
        if (s->flags.enable_order_hint) {
            s->flags.enable_jnt_comp = br_u1(&br);
            s->flags.enable_ref_frame_mvs = br_u1(&br);
        }
        if (br_u1(&br)) s->seq_force_screen_content_tools = 2;
        else            s->seq_force_screen_content_tools = (uint8_t)br_u1(&br);
        if (s->seq_force_screen_content_tools > 0) {
            if (br_u1(&br)) s->seq_force_integer_mv = 2;
            else            s->seq_force_integer_mv = (uint8_t)br_u1(&br);
        } else {
            s->seq_force_integer_mv = 2;
        }
        if (s->flags.enable_order_hint) s->order_hint_bits_minus_1 = (uint8_t)br_u(&br, 3);
    }
    s->flags.enable_superres = br_u1(&br);
    s->flags.enable_cdef = br_u1(&br);
    s->flags.enable_restoration = br_u1(&br);

    /* color_config() */
    uint8_t high_bitdepth = (uint8_t)br_u1(&br);
    if (s->seq_profile == 2 && high_bitdepth) {
        c->BitDepth = br_u1(&br) ? 12 : 10;
    } else {
        c->BitDepth = high_bitdepth ? 10 : 8;
    }
    if (s->seq_profile != 1) c->flags.mono_chrome = br_u1(&br);
    if (!c->flags.mono_chrome) {
        c->flags.color_description_present_flag = br_u1(&br);
        if (c->flags.color_description_present_flag) {
            c->color_primaries = (StdVideoAV1ColorPrimaries)br_u(&br, 8);
            c->transfer_characteristics = (StdVideoAV1TransferCharacteristics)br_u(&br, 8);
            c->matrix_coefficients = (StdVideoAV1MatrixCoefficients)br_u(&br, 8);
        } else {
            c->color_primaries = STD_VIDEO_AV1_COLOR_PRIMARIES_UNSPECIFIED;
            c->transfer_characteristics = STD_VIDEO_AV1_TRANSFER_CHARACTERISTICS_UNSPECIFIED;
            c->matrix_coefficients = STD_VIDEO_AV1_MATRIX_COEFFICIENTS_UNSPECIFIED;
        }
        if (c->color_primaries == 1 && c->transfer_characteristics == 13 && c->matrix_coefficients == 0) {
            c->flags.color_range = 1;
        } else {
            c->flags.color_range = br_u1(&br);
            if (s->seq_profile == 0) { c->subsampling_x = 1; c->subsampling_y = 1; }
            else if (s->seq_profile == 1) { c->subsampling_x = 0; c->subsampling_y = 0; }
            else {
                if (c->BitDepth == 12) {
                    c->subsampling_x = (uint8_t)br_u1(&br);
                    c->subsampling_y = c->subsampling_x ? (uint8_t)br_u1(&br) : 0;
                } else { c->subsampling_x = 1; c->subsampling_y = 0; }
            }
            if (c->subsampling_x && c->subsampling_y) c->chroma_sample_position = (StdVideoAV1ChromaSamplePosition)br_u(&br, 2);
        }
        c->flags.separate_uv_delta_q = br_u1(&br);
    } else {
        c->flags.color_range = br_u1(&br);
        c->subsampling_x = 1; c->subsampling_y = 1;
    }
    s->flags.film_grain_params_present = br_u1(&br);
    s->pColorConfig = c;
    s->pTimingInfo = s->flags.timing_info_present_flag ? &p->av1_timing : NULL;

    p->av1_has_seq = true;
    p->cur_width = s->max_frame_width_minus_1 + 1;
    p->cur_height = s->max_frame_height_minus_1 + 1;
    p->crop_x = 0; p->crop_y = 0; p->crop_w = p->cur_width; p->crop_h = p->cur_height;
    p->bit_depth = c->BitDepth;
    p->std_profile = s->seq_profile;
    p->dpb_slots = 9;
    p->params_dirty = true;
}

int xedec_av1_init(XeDecParser *p, const uint8_t *extra, size_t len) {
    p->std_profile = STD_VIDEO_AV1_PROFILE_MAIN;
    p->bit_depth = 8;
    p->dpb_slots = 9;
    p->cur_width = p->hint_width;
    p->cur_height = p->hint_height;
    p->crop_w = p->hint_width;
    p->crop_h = p->hint_height;
    /* av1C box: version+marker (1), profile+level (1), flags (1), delay (1), configOBUs[...] */
    if (extra && len > 4) {
        size_t pos = 4;
        while (pos < len) {
            uint8_t hdr = extra[pos++];
            uint8_t obu_type = (hdr >> 3) & 0x0f;
            bool ext = (hdr & 0x04) != 0;
            bool has_sz = (hdr & 0x02) != 0;
            if (ext && pos < len) pos++;
            uint64_t sz = has_sz ? av1_read_leb128(extra, len, &pos) : (len - pos);
            if (pos + sz > len) break;
            if (obu_type == 1) av1_parse_seq_header(p, extra + pos, (size_t)sz);
            pos += (size_t)sz;
        }
    }
    return 0;
}

bool xedec_av1_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out,
                             void *scratch, size_t scratch_sz) {
    if (!p->av1_has_seq || scratch_sz < sizeof(VkVideoDecodeAV1SessionParametersCreateInfoKHR)) return false;
    VkVideoDecodeAV1SessionParametersCreateInfoKHR *ci = (VkVideoDecodeAV1SessionParametersCreateInfoKHR *)scratch;
    memset(ci, 0, sizeof(*ci));
    ci->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_SESSION_PARAMETERS_CREATE_INFO_KHR;
    ci->pStdSequenceHeader = &p->av1_seq;
    out->pNext = ci;
    return true;
}

static int av1_parse_uncompressed_header(XeDecParser *p, const uint8_t *obu_bytes, size_t obu_len,
                                         XeDecParsedFrame *frame, int32_t ref_frame_idx[7],
                                         uint32_t *hdr_bit_len_out, uint8_t *show_existing_slot) {
    const StdVideoAV1SequenceHeader *s = &p->av1_seq;
    XeBitReader br; br_init(&br, obu_bytes, obu_len);
    StdVideoDecodeAV1PictureInfo *sp = &frame->u.av1.std_pic;
    memset(&frame->u.av1, 0, sizeof(frame->u.av1));
    *show_existing_slot = 0xff;

    for (int i = 0; i < 7; i++) frame->u.av1.vk_pic.referenceNameSlotIndices[i] = -1;
    sp->pTileInfo = &frame->u.av1.tile_info;
    sp->pQuantization = &frame->u.av1.quant;
    sp->pSegmentation = &frame->u.av1.seg;
    sp->pLoopFilter = &frame->u.av1.lf;
    sp->pCDEF = &frame->u.av1.cdef;
    sp->pLoopRestoration = &frame->u.av1.lr;
    sp->pGlobalMotion = &frame->u.av1.gm;
    sp->pFilmGrain = &frame->u.av1.fg;

    uint32_t frame_width = (uint32_t)(s->max_frame_width_minus_1 + 1);
    uint32_t frame_height = (uint32_t)(s->max_frame_height_minus_1 + 1);
    uint8_t show_frame = 1;
    bool frame_is_intra = false;

    if (s->flags.reduced_still_picture_header) {
        sp->frame_type = STD_VIDEO_AV1_FRAME_TYPE_KEY;
        frame_is_intra = true;
        sp->refresh_frame_flags = 0xFF;
    } else {
        uint8_t show_existing = (uint8_t)br_u1(&br);
        if (show_existing) {
            uint8_t fref = (uint8_t)br_u(&br, 3);
            *show_existing_slot = fref;
            frame->skip_decode = true;
            frame->emit_immediately = true;
            frame->setup_slot = p->av1_dpb[fref].in_use ? p->av1_dpb[fref].phys_layer : 0;
            frame->width = p->cur_width;
            frame->height = p->cur_height;
            frame->crop_w = p->crop_w;
            frame->crop_h = p->crop_h;
            frame->bit_depth = p->bit_depth;
            return 0;
        }
        sp->frame_type = (StdVideoAV1FrameType)br_u(&br, 2);
        frame_is_intra = (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY || sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_INTRA_ONLY);
        show_frame = (uint8_t)br_u1(&br);
        uint8_t showable_frame = show_frame ? 1 : (uint8_t)br_u1(&br); (void)showable_frame;
        if (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_SWITCH || (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY && show_frame)) {
            sp->flags.error_resilient_mode = 1;
        } else {
            sp->flags.error_resilient_mode = br_u1(&br);
        }
    }

    sp->flags.disable_cdf_update = br_u1(&br);
    if (s->seq_force_screen_content_tools == 2) sp->flags.allow_screen_content_tools = br_u1(&br);
    else sp->flags.allow_screen_content_tools = s->seq_force_screen_content_tools;
    if (sp->flags.allow_screen_content_tools) {
        if (s->seq_force_integer_mv == 2) sp->flags.force_integer_mv = br_u1(&br);
        else sp->flags.force_integer_mv = s->seq_force_integer_mv;
    } else sp->flags.force_integer_mv = 0;
    if (frame_is_intra) sp->flags.force_integer_mv = 1;

    if (s->flags.frame_id_numbers_present_flag) {
        int idlen = s->additional_frame_id_length_minus_1 + s->delta_frame_id_length_minus_2 + 3;
        sp->current_frame_id = br_u(&br, idlen);
    }
    if (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_SWITCH) sp->flags.frame_size_override_flag = 1;
    else if (!s->flags.reduced_still_picture_header) sp->flags.frame_size_override_flag = br_u1(&br);

    if (s->flags.enable_order_hint) {
        sp->OrderHint = (uint8_t)br_u(&br, s->order_hint_bits_minus_1 + 1);
    }
    if (frame_is_intra || sp->flags.error_resilient_mode) sp->primary_ref_frame = 7; /* PRIMARY_REF_NONE */
    else sp->primary_ref_frame = (uint8_t)br_u(&br, 3);

    if (s->flags.timing_info_present_flag && s->flags.frame_id_numbers_present_flag == 0) {
        /* ignore buffer removal time unless present - handled if decoder_model_info_present_flag */
    }
    if (!s->flags.reduced_still_picture_header) {
        if (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_SWITCH || (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY && show_frame)) {
            sp->refresh_frame_flags = 0xFF;
        } else {
            sp->refresh_frame_flags = (uint8_t)br_u(&br, 8);
        }
    }
    if (!frame_is_intra || sp->refresh_frame_flags != 0xFF) {
        if (sp->flags.error_resilient_mode && s->flags.enable_order_hint) {
            for (int i = 0; i < 8; i++) sp->OrderHints[i] = (uint8_t)br_u(&br, s->order_hint_bits_minus_1 + 1);
        }
    }

    if (frame_is_intra) {
        if (sp->flags.frame_size_override_flag) {
            frame_width = br_u(&br, s->frame_width_bits_minus_1 + 1) + 1;
            frame_height = br_u(&br, s->frame_height_bits_minus_1 + 1) + 1;
        }
        if (s->flags.enable_superres && br_u1(&br)) {
            sp->flags.use_superres = 1;
            sp->coded_denom = (uint8_t)br_u(&br, 3);
        } else sp->coded_denom = 8;
        if (br_u1(&br)) { /* render_and_frame_size_different */
            sp->flags.render_and_frame_size_different = 1;
            br_u(&br, 16); br_u(&br, 16);
        }
        if (sp->flags.allow_screen_content_tools) {
            if (!sp->flags.use_superres) sp->flags.allow_intrabc = br_u1(&br);
        }
    } else {
        if (s->flags.enable_order_hint) {
            sp->flags.frame_refs_short_signaling = br_u1(&br);
        }
        if (sp->flags.frame_refs_short_signaling) {
            br_u(&br, 3); br_u(&br, 3); /* last_frame_idx, gold_frame_idx — use explicit or default */
        }
        for (int i = 0; i < 7; i++) {
            if (!sp->flags.frame_refs_short_signaling) {
                ref_frame_idx[i] = (int32_t)br_u(&br, 3);
            } else {
                ref_frame_idx[i] = 0;
            }
            if (s->flags.frame_id_numbers_present_flag) {
                br_u(&br, s->delta_frame_id_length_minus_2 + 2);
            }
        }
        bool fs_found = false;
        if (sp->flags.frame_size_override_flag && !sp->flags.error_resilient_mode) {
            for (int i = 0; i < 7; i++) {
                if (br_u1(&br)) {
                    int r = ref_frame_idx[i];
                    if (r >= 0 && r < 8 && p->av1_dpb[r].in_use) {
                        frame_width = p->av1_dpb[r].upscaled_width;
                        frame_height = p->av1_dpb[r].height;
                    }
                    fs_found = true; break;
                }
            }
        }
        if (!fs_found && sp->flags.frame_size_override_flag) {
            frame_width = br_u(&br, s->frame_width_bits_minus_1 + 1) + 1;
            frame_height = br_u(&br, s->frame_height_bits_minus_1 + 1) + 1;
        }
        if (s->flags.enable_superres && br_u1(&br)) {
            sp->flags.use_superres = 1;
            sp->coded_denom = (uint8_t)br_u(&br, 3);
        }
        if (br_u1(&br)) {
            sp->flags.render_and_frame_size_different = 1;
            br_u(&br, 16); br_u(&br, 16);
        }
        sp->flags.allow_high_precision_mv = sp->flags.force_integer_mv ? 0 : br_u1(&br);
        if (br_u1(&br)) {
            sp->flags.is_filter_switchable = 1;
            sp->interpolation_filter = STD_VIDEO_AV1_INTERPOLATION_FILTER_SWITCHABLE;
        } else {
            sp->interpolation_filter = (StdVideoAV1InterpolationFilter)br_u(&br, 2);
        }
        sp->flags.is_motion_mode_switchable = br_u1(&br);
        if (!sp->flags.error_resilient_mode && s->flags.enable_ref_frame_mvs) {
            sp->flags.use_ref_frame_mvs = br_u1(&br);
        }
    }

    if (!s->flags.reduced_still_picture_header && !sp->flags.disable_cdf_update) {
        sp->flags.disable_frame_end_update_cdf = br_u1(&br);
    }

    /* tile_info() */
    StdVideoAV1TileInfo *ti = &frame->u.av1.tile_info;
    uint32_t sb_cols = s->flags.use_128x128_superblock ? ((frame_width + 127) >> 7) : ((frame_width + 63) >> 6);
    uint32_t sb_rows = s->flags.use_128x128_superblock ? ((frame_height + 127) >> 7) : ((frame_height + 63) >> 6);
    uint32_t sb_shift = s->flags.use_128x128_superblock ? 5U : 4U;
    uint32_t mi_cols = 2 * ((frame_width + 7) >> 3);
    uint32_t mi_rows = 2 * ((frame_height + 7) >> 3);
    uint32_t sb_size = s->flags.use_128x128_superblock ? 32U : 16U;
    int max_tile_width_sb = 4096 >> (sb_shift + 2);
    int min_log2_tc = av1_tile_log2(max_tile_width_sb, (int)sb_cols);
    int max_log2_tc = av1_tile_log2(1, sb_cols < 64 ? (int)sb_cols : 64);
    int max_log2_ta = min_log2_tc + av1_tile_log2(1, sb_rows < 64 ? (int)sb_rows : 64);
    int min_log2_tiles = (min_log2_tc > (max_log2_ta - 0)) ? min_log2_tc : min_log2_tc; (void)min_log2_tiles;
    ti->flags.uniform_tile_spacing_flag = br_u1(&br);
    uint32_t tc_log2 = (uint32_t)min_log2_tc, tr_log2 = 0;
    if (ti->flags.uniform_tile_spacing_flag) {
        while ((int)tc_log2 < max_log2_tc && br_u1(&br)) tc_log2++;
        int tile_w_sb = ((int)sb_cols + (1 << tc_log2) - 1) >> tc_log2;
        ti->TileCols = 0;
        for (uint32_t s_c = 0; s_c < sb_cols && ti->TileCols < 64; s_c += (uint32_t)tile_w_sb) {
            uint32_t end_c = (s_c + (uint32_t)tile_w_sb < sb_cols) ? (s_c + (uint32_t)tile_w_sb) : sb_cols;
            frame->u.av1.mi_col_starts[ti->TileCols] = (uint16_t)(s_c * sb_size);
            frame->u.av1.wid_in_sbs_minus_1[ti->TileCols] = (uint16_t)(end_c - s_c - 1);
            ti->TileCols++;
        }
        frame->u.av1.mi_col_starts[ti->TileCols] = (uint16_t)mi_cols;
        int min_log2_tr = 0;
        int max_log2_tr = av1_tile_log2(1, sb_rows < 64 ? (int)sb_rows : 64);
        int rem_log2_ta = max_log2_ta - (int)tc_log2;
        if (rem_log2_ta < max_log2_tr) max_log2_tr = rem_log2_ta;
        if (max_log2_tr < 0) max_log2_tr = 0;
        while ((int)tr_log2 < max_log2_tr && br_u1(&br)) tr_log2++;
        (void)min_log2_tr;
        int tile_h_sb = ((int)sb_rows + (1 << tr_log2) - 1) >> tr_log2;
        ti->TileRows = 0;
        for (uint32_t s_r = 0; s_r < sb_rows && ti->TileRows < 64; s_r += (uint32_t)tile_h_sb) {
            uint32_t end_r = (s_r + (uint32_t)tile_h_sb < sb_rows) ? (s_r + (uint32_t)tile_h_sb) : sb_rows;
            frame->u.av1.mi_row_starts[ti->TileRows] = (uint16_t)(s_r * sb_size);
            frame->u.av1.ht_in_sbs_minus_1[ti->TileRows] = (uint16_t)(end_r - s_r - 1);
            ti->TileRows++;
        }
        frame->u.av1.mi_row_starts[ti->TileRows] = (uint16_t)mi_rows;
    } else {
        uint32_t widest = 0, s_c = 0;
        while (s_c < sb_cols && ti->TileCols < 64) {
            uint32_t rem = sb_cols - s_c;
            uint32_t max_w = rem < (uint32_t)max_tile_width_sb ? rem : (uint32_t)max_tile_width_sb;
            uint32_t w_sb = br_ns(&br, max_w) + 1;
            frame->u.av1.mi_col_starts[ti->TileCols] = (uint16_t)(s_c * sb_size);
            frame->u.av1.wid_in_sbs_minus_1[ti->TileCols] = (uint16_t)(w_sb - 1);
            if (w_sb > widest) widest = w_sb;
            s_c += w_sb; ti->TileCols++;
        }
        frame->u.av1.mi_col_starts[ti->TileCols] = (uint16_t)mi_cols;
        uint32_t max_th = (sb_rows * sb_cols) / (widest ? widest : 1);
        if (max_th < 1) max_th = 1;
        uint32_t s_r = 0;
        while (s_r < sb_rows && ti->TileRows < 64) {
            uint32_t rem = sb_rows - s_r;
            uint32_t max_h = rem < max_th ? rem : max_th;
            uint32_t h_sb = br_ns(&br, max_h) + 1;
            frame->u.av1.mi_row_starts[ti->TileRows] = (uint16_t)(s_r * sb_size);
            frame->u.av1.ht_in_sbs_minus_1[ti->TileRows] = (uint16_t)(h_sb - 1);
            s_r += h_sb; ti->TileRows++;
        }
        frame->u.av1.mi_row_starts[ti->TileRows] = (uint16_t)mi_rows;
    }
    if (ti->TileCols * ti->TileRows > 1) {
        int bits = av1_tile_log2(1, ti->TileCols) + av1_tile_log2(1, ti->TileRows);
        ti->context_update_tile_id = (uint16_t)br_u(&br, bits);
        ti->tile_size_bytes_minus_1 = (uint8_t)br_u(&br, 2);
    }
    ti->pMiColStarts = frame->u.av1.mi_col_starts;
    ti->pMiRowStarts = frame->u.av1.mi_row_starts;
    ti->pWidthInSbsMinus1 = frame->u.av1.wid_in_sbs_minus_1;
    ti->pHeightInSbsMinus1 = frame->u.av1.ht_in_sbs_minus_1;

    /* quantization_params */
    StdVideoAV1Quantization *q = &frame->u.av1.quant;
    q->base_q_idx = (uint8_t)br_u(&br, 8);
    q->DeltaQYDc = br_u1(&br) ? (int8_t)br_su(&br, 7) : 0;
    if (!p->av1_color.flags.mono_chrome) {
        q->flags.diff_uv_delta = p->av1_color.flags.separate_uv_delta_q ? (uint32_t)br_u1(&br) : 0;
        q->DeltaQUDc = br_u1(&br) ? (int8_t)br_su(&br, 7) : 0;
        q->DeltaQUAc = br_u1(&br) ? (int8_t)br_su(&br, 7) : 0;
        if (q->flags.diff_uv_delta) {
            q->DeltaQVDc = br_u1(&br) ? (int8_t)br_su(&br, 7) : 0;
            q->DeltaQVAc = br_u1(&br) ? (int8_t)br_su(&br, 7) : 0;
        } else { q->DeltaQVDc = q->DeltaQUDc; q->DeltaQVAc = q->DeltaQUAc; }
    }
    q->flags.using_qmatrix = br_u1(&br);
    if (q->flags.using_qmatrix) {
        q->qm_y = (uint8_t)br_u(&br, 4);
        q->qm_u = (uint8_t)br_u(&br, 4);
        q->qm_v = p->av1_color.flags.separate_uv_delta_q ? (uint8_t)br_u(&br, 4) : q->qm_u;
    }

    /* segmentation_params */
    sp->flags.segmentation_enabled = br_u1(&br);
    if (sp->flags.segmentation_enabled) {
        if (sp->primary_ref_frame == 7) {
            sp->flags.segmentation_update_map = 1;
            sp->flags.segmentation_update_data = 1;
        } else {
            sp->flags.segmentation_update_map = br_u1(&br);
            if (sp->flags.segmentation_update_map) sp->flags.segmentation_temporal_update = br_u1(&br);
            sp->flags.segmentation_update_data = br_u1(&br);
        }
        if (sp->flags.segmentation_update_data) {
            static const int k_av1_seg_bits[8] = { 8, 6, 6, 6, 6, 3, 0, 0 };
            static const int k_av1_seg_sign[8] = { 1, 1, 1, 1, 1, 0, 0, 0 };
            for (int i = 0; i < 8; i++) {
                for (int f = 0; f < 8; f++) {
                    if (br_u1(&br)) {
                        frame->u.av1.seg.FeatureEnabled[i] |= (1U << f);
                        int v = 0;
                        if (k_av1_seg_bits[f] > 0) {
                            v = k_av1_seg_sign[f] ? br_su(&br, k_av1_seg_bits[f] + 1) : (int)br_u(&br, k_av1_seg_bits[f]);
                        }
                        frame->u.av1.seg.FeatureData[i][f] = (int16_t)v;
                    }
                }
            }
        }
    }

    /* delta_q_params + delta_lf_params */
    if (q->base_q_idx > 0) sp->flags.delta_q_present = br_u1(&br);
    if (sp->flags.delta_q_present) {
        sp->delta_q_res = (uint8_t)br_u(&br, 2);
        if (!sp->flags.allow_intrabc) sp->flags.delta_lf_present = br_u1(&br);
        if (sp->flags.delta_lf_present) {
            sp->delta_lf_res = (uint8_t)br_u(&br, 2);
            sp->flags.delta_lf_multi = br_u1(&br);
        }
    }

    /* loop_filter_params */
    StdVideoAV1LoopFilter *lf = &frame->u.av1.lf;
    int pf_slot = (sp->primary_ref_frame < 7) ? ref_frame_idx[sp->primary_ref_frame] : -1;
    if (pf_slot >= 0 && pf_slot < 8 && p->av1_dpb[pf_slot].in_use) {
        memcpy(lf->loop_filter_ref_deltas, p->av1_dpb[pf_slot].lf.loop_filter_ref_deltas, 8);
        memcpy(lf->loop_filter_mode_deltas, p->av1_dpb[pf_slot].lf.loop_filter_mode_deltas, 2);
    } else {
        lf->loop_filter_ref_deltas[0] = 1;
        lf->loop_filter_ref_deltas[4] = -1;
        lf->loop_filter_ref_deltas[5] = 0;
        lf->loop_filter_ref_deltas[6] = -1;
        lf->loop_filter_ref_deltas[7] = -1;
    }
    if (!( (sp->flags.segmentation_enabled && (frame->u.av1.seg.FeatureEnabled[0] & (1<<5))) || sp->flags.allow_intrabc )) {
        lf->loop_filter_level[0] = (uint8_t)br_u(&br, 6);
        lf->loop_filter_level[1] = (uint8_t)br_u(&br, 6);
        if (!p->av1_color.flags.mono_chrome && (lf->loop_filter_level[0] || lf->loop_filter_level[1])) {
            lf->loop_filter_level[2] = (uint8_t)br_u(&br, 6);
            lf->loop_filter_level[3] = (uint8_t)br_u(&br, 6);
        }
        lf->loop_filter_sharpness = (uint8_t)br_u(&br, 3);
        lf->flags.loop_filter_delta_enabled = br_u1(&br);
        if (lf->flags.loop_filter_delta_enabled) {
            lf->flags.loop_filter_delta_update = br_u1(&br);
            if (lf->flags.loop_filter_delta_update) {
                for (int i = 0; i < 8; i++) if (br_u1(&br)) { lf->update_ref_delta |= (1U << i); lf->loop_filter_ref_deltas[i] = (int8_t)br_su(&br, 7); }
                for (int i = 0; i < 2; i++) if (br_u1(&br)) { lf->update_mode_delta |= (1U << i); lf->loop_filter_mode_deltas[i] = (int8_t)br_su(&br, 7); }
            }
        }
    }

    /* cdef_params */
    StdVideoAV1CDEF *cdef = &frame->u.av1.cdef;
    if (s->flags.enable_cdef && !sp->flags.allow_intrabc) {
        cdef->cdef_damping_minus_3 = (uint8_t)br_u(&br, 2);
        cdef->cdef_bits = (uint8_t)br_u(&br, 2);
        int n = 1 << cdef->cdef_bits;
        for (int i = 0; i < n; i++) {
            cdef->cdef_y_pri_strength[i] = (uint8_t)br_u(&br, 4);
            cdef->cdef_y_sec_strength[i] = (uint8_t)br_u(&br, 2);
            if (!p->av1_color.flags.mono_chrome) {
                cdef->cdef_uv_pri_strength[i] = (uint8_t)br_u(&br, 4);
                cdef->cdef_uv_sec_strength[i] = (uint8_t)br_u(&br, 2);
            }
        }
    }

    /* lr_params */
    StdVideoAV1LoopRestoration *lr = &frame->u.av1.lr;
    if (s->flags.enable_restoration && !sp->flags.allow_intrabc) {
        int np = p->av1_color.flags.mono_chrome ? 1 : 3;
        bool use_lr = false, use_clr = false;
        for (int i = 0; i < np; i++) {
            lr->FrameRestorationType[i] = (StdVideoAV1FrameRestorationType)br_u(&br, 2);
            if (lr->FrameRestorationType[i] != 0) {
                use_lr = true;
                if (i > 0) use_clr = true;
            }
        }
        sp->flags.UsesLr = use_lr ? 1 : 0;
        sp->flags.usesChromaLr = use_clr ? 1 : 0;
        if (use_lr) {
            int lsize = s->flags.use_128x128_superblock ? 1 : 0;
            if (br_u1(&br)) { lsize++; if (!s->flags.use_128x128_superblock && br_u1(&br)) lsize++; }
            uint16_t ysize = (uint16_t)(1 + lsize); /* gen125 AVP 2-bit LR unit enum: 1=64, 2=128, 3=256 */
            lr->LoopRestorationSize[0] = ysize;
            if (use_clr) {
                bool sub = (p->av1_color.subsampling_x && p->av1_color.subsampling_y);
                int uvsize = (sub && br_u1(&br)) ? (lsize - 1) : lsize;
                uint16_t csz = (uint16_t)(1 + uvsize);
                lr->LoopRestorationSize[1] = csz;
                lr->LoopRestorationSize[2] = csz;
            }
        }
    }

    /* read_tx_mode */
    bool coded_lossless = (q->base_q_idx == 0 && q->DeltaQYDc == 0 && q->DeltaQUDc == 0 && q->DeltaQUAc == 0 && q->DeltaQVDc == 0 && q->DeltaQVAc == 0);
    if (!coded_lossless) {
        sp->TxMode = br_u1(&br) ? STD_VIDEO_AV1_TX_MODE_SELECT : STD_VIDEO_AV1_TX_MODE_LARGEST;
    } else {
        sp->TxMode = STD_VIDEO_AV1_TX_MODE_ONLY_4X4;
    }

    /* frame_reference_mode */
    if (!frame_is_intra) sp->flags.reference_select = br_u1(&br);

    /* skip_mode_params */
    if (!(frame_is_intra || !sp->flags.reference_select || !s->flags.enable_order_hint)) {
        int oh_bits = s->order_hint_bits_minus_1 + 1;
        int cur_oh = (int)sp->OrderHint;
        int fwd_idx = -1, fwd_oh = 0, bwd_idx = -1, bwd_oh = 0;
        for (int i = 0; i < 7; i++) {
            int rs = ref_frame_idx[i];
            if (rs < 0 || rs >= 8 || !p->av1_dpb[rs].in_use) continue;
            int roh = (int)p->av1_dpb[rs].order_hint;
            int d = av1_rel_dist(oh_bits, roh, cur_oh);
            if (d < 0) {
                if (fwd_idx < 0 || av1_rel_dist(oh_bits, roh, fwd_oh) > 0) { fwd_idx = 1 + i; fwd_oh = roh; }
            } else if (d > 0) {
                if (bwd_idx < 0 || av1_rel_dist(oh_bits, roh, bwd_oh) < 0) { bwd_idx = 1 + i; bwd_oh = roh; }
            }
        }
        int sm0 = 0, sm1 = 0;
        if (fwd_idx >= 0 && bwd_idx >= 0) {
            sm0 = fwd_idx < bwd_idx ? fwd_idx : bwd_idx;
            sm1 = fwd_idx > bwd_idx ? fwd_idx : bwd_idx;
        } else if (fwd_idx >= 0) {
            int snd_idx = -1, snd_oh = 0;
            for (int i = 0; i < 7; i++) {
                int rs = ref_frame_idx[i];
                if (rs < 0 || rs >= 8 || !p->av1_dpb[rs].in_use) continue;
                int roh = (int)p->av1_dpb[rs].order_hint;
                if (av1_rel_dist(oh_bits, roh, fwd_oh) < 0 &&
                    (snd_idx < 0 || av1_rel_dist(oh_bits, roh, snd_oh) > 0)) {
                    snd_idx = 1 + i; snd_oh = roh;
                }
            }
            if (snd_idx >= 0) {
                sm0 = fwd_idx < snd_idx ? fwd_idx : snd_idx;
                sm1 = fwd_idx > snd_idx ? fwd_idx : snd_idx;
            }
        }
        if (sm0 > 0 && sm1 > 0 && br_u1(&br)) {
            sp->flags.skip_mode_present = 1;
            sp->SkipModeFrame[0] = (uint8_t)sm0;
            sp->SkipModeFrame[1] = (uint8_t)sm1;
        }
    }

    /* allow_warped_motion */
    if (!frame_is_intra && !sp->flags.error_resilient_mode && s->flags.enable_warped_motion) {
        sp->flags.allow_warped_motion = br_u1(&br);
    }
    sp->flags.reduced_tx_set = br_u1(&br);

    /* global_motion_params */
    StdVideoAV1GlobalMotion *gm = &frame->u.av1.gm;
    for (int r = 1; r <= 7; r++) gm->gm_params[r][2] = gm->gm_params[r][5] = 1 << 16;
    if (!frame_is_intra) {
        for (int r = 1; r <= 7; r++) {
            uint8_t type = 0;
            if (br_u1(&br)) {
                if (br_u1(&br)) type = 1;
                else if (br_u1(&br)) type = 3;
                else type = 2;
            }
            gm->GmType[r] = type;
            int prec = sp->flags.allow_high_precision_mv ? 15 : 14;
            (void)prec;
            if (type >= 2) {
                gm->gm_params[r][2] = av1_decode_signed_subexp_with_ref(&br, -16384, 16384, 1 << 15) * (1 << 0);
                gm->gm_params[r][3] = av1_decode_signed_subexp_with_ref(&br, -16384, 16384, 0);
                if (type == 2) { gm->gm_params[r][4] = -gm->gm_params[r][3]; gm->gm_params[r][5] = gm->gm_params[r][2]; }
                else {
                    gm->gm_params[r][4] = av1_decode_signed_subexp_with_ref(&br, -16384, 16384, 0);
                    gm->gm_params[r][5] = av1_decode_signed_subexp_with_ref(&br, -16384, 16384, 1 << 15);
                }
            }
            if (type >= 1) {
                int lo = -(1 << 12), hi = (1 << 12);
                int base0 = (type == 1) ? 0 : 0;
                gm->gm_params[r][0] = av1_decode_signed_subexp_with_ref(&br, lo, hi, base0);
                gm->gm_params[r][1] = av1_decode_signed_subexp_with_ref(&br, lo, hi, base0);
            }
        }
    }

    /* film_grain_params */
    if (s->flags.film_grain_params_present && (show_frame || false)) {
        sp->flags.apply_grain = br_u1(&br);
        /* Most streams disable film grain; skip detailed read if apply_grain==0 */
    }

    br_byte_align(&br);
    *hdr_bit_len_out = (uint32_t)br_bytes_read(&br);

    if ((int32_t)frame_width != p->cur_width || (int32_t)frame_height != p->cur_height) {
        p->cur_width = (int32_t)frame_width;
        p->cur_height = (int32_t)frame_height;
        p->crop_x = 0; p->crop_y = 0; p->crop_w = p->cur_width; p->crop_h = p->cur_height;
        p->params_dirty = true;
    }
    frame->width = (int32_t)frame_width;
    frame->height = (int32_t)frame_height;
    frame->crop_x = 0; frame->crop_y = 0;
    frame->crop_w = (int32_t)frame_width; frame->crop_h = (int32_t)frame_height;
    frame->bit_depth = p->bit_depth;
    frame->is_key = (sp->frame_type == STD_VIDEO_AV1_FRAME_TYPE_KEY);
    frame->is_reference = (sp->refresh_frame_flags != 0);
    frame->emit_immediately = (show_frame != 0);
    frame->params_dirty = p->params_dirty;
    p->params_dirty = false;
    return 0;
}

static int av1_parse_tile_group(const uint8_t *tg_bytes, size_t tg_len, uint32_t base_off,
                                XeDecParsedFrame *frame) {
    uint32_t num_tiles = frame->u.av1.tile_info.TileCols * frame->u.av1.tile_info.TileRows;
    if (num_tiles == 0) num_tiles = 1;
    XeBitReader br; br_init(&br, tg_bytes, tg_len);
    uint32_t tg_start = 0, tg_end = num_tiles - 1;
    if (num_tiles > 1) {
        uint8_t tile_start_end_present = (uint8_t)br_u1(&br);
        if (tile_start_end_present) {
            int bits = av1_tile_log2(1, frame->u.av1.tile_info.TileCols) +
                       av1_tile_log2(1, frame->u.av1.tile_info.TileRows);
            tg_start = br_u(&br, bits);
            tg_end = br_u(&br, bits);
        }
        br_byte_align(&br);
    }
    size_t pos = br_bytes_read(&br);
    if (pos >= tg_len || tg_start > tg_end || tg_end >= num_tiles) return -1;
    uint32_t tsb = frame->u.av1.tile_info.tile_size_bytes_minus_1 + 1;
    for (uint32_t t = tg_start; t <= tg_end && t < XEDEC_MAX_TILES; t++) {
        uint32_t tsize = 0;
        if (t == tg_end) {
            tsize = (uint32_t)(tg_len - pos);
        } else {
            if (pos + tsb > tg_len) break;
            for (uint32_t b = 0; b < tsb; b++) tsize |= ((uint32_t)tg_bytes[pos + b]) << (8 * b);
            pos += tsb;
            tsize += 1;
        }
        if (pos + tsize > tg_len) tsize = (uint32_t)(tg_len - pos);
        frame->u.av1.tile_offsets[t] = base_off + (uint32_t)pos;
        frame->u.av1.tile_sizes[t] = tsize;
        if (t + 1 > frame->u.av1.vk_pic.tileCount) frame->u.av1.vk_pic.tileCount = t + 1;
        pos += tsize;
    }
    return 0;
}

int xedec_av1_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                           XeDecFrameCallback cb, void *ctx) {
    if (!buf || len < 2) return 0;
    p->staging_bs.size = 0;

    XeDecParsedFrame frame;
    memset(&frame, 0, sizeof(frame));
    frame.codec = XEDEC_CODEC_AV1;
    bool have_frame = false;
    int32_t ref_idx[7] = {0};

    size_t pos = 0;
    while (pos < len) {
        size_t obu_start = pos;
        uint8_t hdr = buf[pos++];
        uint8_t obu_type = (hdr >> 3) & 0x0f;
        bool ext = (hdr & 0x04) != 0;
        bool has_sz = (hdr & 0x02) != 0;
        if (ext && pos < len) pos++;
        uint64_t payload_sz = has_sz ? av1_read_leb128(buf, len, &pos) : (len - pos);
        if (pos + payload_sz > len) break;
        const uint8_t *payload = buf + pos;
        pos += (size_t)payload_sz;

        if (obu_type == 1) { /* SEQUENCE_HEADER */
            av1_parse_seq_header(p, payload, (size_t)payload_sz);
        } else if (obu_type == 3 || obu_type == 6) { /* FRAME_HEADER or FRAME */
            if (!p->av1_has_seq) continue;
            uint32_t hdr_bytes = 0;
            uint8_t show_slot = 0xff;
            if (av1_parse_uncompressed_header(p, payload, (size_t)payload_sz, &frame, ref_idx, &hdr_bytes, &show_slot) == 0) {
                have_frame = true;
                if (frame.skip_decode) {
                    int r = cb(ctx, &frame);
                    if (r != 0) return r;
                    frame.skip_decode = false;
                    have_frame = false;
                    p->staging_bs.size = 0;
                    continue;
                }
                if (obu_type == 6 && hdr_bytes < payload_sz) {
                    uint32_t base_off = (uint32_t)p->staging_bs.size;
                    if (!xedec_buf_reserve(&p->staging_bs.data, &p->staging_bs.cap, base_off + (size_t)payload_sz))
                        return -1;
                    memcpy(p->staging_bs.data + base_off, payload, (size_t)payload_sz);
                    p->staging_bs.size += (size_t)payload_sz;
                    av1_parse_tile_group(payload + hdr_bytes, (size_t)payload_sz - hdr_bytes, base_off + hdr_bytes, &frame);
                    frame.bs_data = p->staging_bs.data;
                    frame.bs_size = p->staging_bs.size;
                }
            }
        } else if (obu_type == 4 && have_frame) { /* TILE_GROUP */
            uint32_t base_off = (uint32_t)p->staging_bs.size;
            if (!xedec_buf_reserve(&p->staging_bs.data, &p->staging_bs.cap, base_off + (size_t)payload_sz))
                return -1;
            memcpy(p->staging_bs.data + base_off, payload, (size_t)payload_sz);
            p->staging_bs.size += (size_t)payload_sz;
            av1_parse_tile_group(payload, (size_t)payload_sz, base_off, &frame);
            frame.bs_data = p->staging_bs.data;
            frame.bs_size = p->staging_bs.size;
        }
        (void)obu_start;

        if (getenv("XEDEC_DEBUG") && (obu_type == 3 || obu_type == 6 || obu_type == 4)) {
            fprintf(stderr, "  AV1 OBU type=%u sz=%llu have=%d skip=%d tiles=%u/%u\n",
                    obu_type, (unsigned long long)payload_sz, have_frame, frame.skip_decode,
                    frame.u.av1.vk_pic.tileCount, (uint32_t)(frame.u.av1.tile_info.TileCols * frame.u.av1.tile_info.TileRows));
        }

        if (have_frame && frame.u.av1.vk_pic.tileCount >= (uint32_t)(frame.u.av1.tile_info.TileCols * frame.u.av1.tile_info.TileRows)) {
            uint8_t rf = frame.u.av1.std_pic.refresh_frame_flags;
            int setup = -1;
            if (rf) {
                bool used_l[9] = {0};
                for (int i = 0; i < 8; i++) {
                    if (!(rf & (1U << i)) && p->av1_dpb[i].in_use &&
                        p->av1_dpb[i].phys_layer >= 0 && p->av1_dpb[i].phys_layer < 9) {
                        used_l[p->av1_dpb[i].phys_layer] = true;
                    }
                }
                for (int l = 0; l < 9; l++) if (!used_l[l]) { setup = l; break; }
                if (setup < 0) setup = 0;
            }
            frame.setup_slot = setup;

            uint32_t rc = 0;
            uint8_t seen[9] = {0};
            for (int i = 0; i < 7; i++) {
                int r = ref_idx[i];
                if (frame.u.av1.std_pic.frame_type != STD_VIDEO_AV1_FRAME_TYPE_KEY &&
                    frame.u.av1.std_pic.frame_type != STD_VIDEO_AV1_FRAME_TYPE_INTRA_ONLY &&
                    r >= 0 && r < 8 && p->av1_dpb[r].in_use) {
                    int L = p->av1_dpb[r].phys_layer;
                    frame.u.av1.vk_pic.referenceNameSlotIndices[i] = L;
                    if (L >= 0 && L < 9 && !seen[L]) {
                        seen[L] = 1;
                        frame.u.av1.ref_info[rc].frame_type = p->av1_dpb[r].frame_type;
                        frame.u.av1.ref_info[rc].OrderHint = p->av1_dpb[r].order_hint;
                        frame.u.av1.ref_info[rc].flags.disable_frame_end_update_cdf =
                            p->av1_dpb[r].disable_frame_end_update_cdf ? 1U : 0U;
                        memcpy(frame.u.av1.ref_info[rc].SavedOrderHints, p->av1_dpb[r].saved_order_hints, 8);
                        frame.u.av1.ref_dpb[rc].sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR;
                        frame.u.av1.ref_dpb[rc].pStdReferenceInfo = &frame.u.av1.ref_info[rc];
                        frame.u.av1.ref_slots[rc] = L;
                        rc++;
                    }
                }
            }
            frame.u.av1.ref_count = rc;
            frame.u.av1.setup_std_ref.frame_type = (uint8_t)frame.u.av1.std_pic.frame_type;
            frame.u.av1.setup_std_ref.OrderHint = frame.u.av1.std_pic.OrderHint;
            frame.u.av1.setup_std_ref.flags.disable_frame_end_update_cdf =
                frame.u.av1.std_pic.flags.disable_frame_end_update_cdf;
            frame.u.av1.setup_std_ref.SavedOrderHints[0] = frame.u.av1.std_pic.OrderHint;
            for (int k = 0; k < 7; k++) {
                int r = ref_idx[k];
                if (frame.u.av1.std_pic.frame_type != STD_VIDEO_AV1_FRAME_TYPE_KEY &&
                    frame.u.av1.std_pic.frame_type != STD_VIDEO_AV1_FRAME_TYPE_INTRA_ONLY &&
                    r >= 0 && r < 8 && p->av1_dpb[r].in_use) {
                    frame.u.av1.setup_std_ref.SavedOrderHints[1 + k] = p->av1_dpb[r].order_hint;
                }
            }
            frame.u.av1.setup_dpb.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_DPB_SLOT_INFO_KHR;
            frame.u.av1.setup_dpb.pStdReferenceInfo = &frame.u.av1.setup_std_ref;
            frame.u.av1.vk_pic.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PICTURE_INFO_KHR;
            frame.u.av1.vk_pic.pStdPictureInfo = &frame.u.av1.std_pic;
            frame.u.av1.vk_pic.pTileOffsets = frame.u.av1.tile_offsets;
            frame.u.av1.vk_pic.pTileSizes = frame.u.av1.tile_sizes;

            int ret = cb(ctx, &frame);
            if (setup >= 0) {
                for (int i = 0; i < 8; i++) {
                    if (rf & (1U << i)) {
                        p->av1_dpb[i].in_use = true;
                        p->av1_dpb[i].phys_layer = setup;
                        p->av1_dpb[i].frame_type = (uint8_t)frame.u.av1.std_pic.frame_type;
                        p->av1_dpb[i].order_hint = frame.u.av1.std_pic.OrderHint;
                        memcpy(p->av1_dpb[i].saved_order_hints, frame.u.av1.setup_std_ref.SavedOrderHints, 8);
                        p->av1_dpb[i].disable_frame_end_update_cdf =
                            frame.u.av1.std_pic.flags.disable_frame_end_update_cdf != 0;
                        p->av1_dpb[i].lf = frame.u.av1.lf;
                        p->av1_dpb[i].upscaled_width = (uint32_t)frame.width;
                        p->av1_dpb[i].width = (uint32_t)frame.width;
                        p->av1_dpb[i].height = (uint32_t)frame.height;
                    }
                }
            }
            have_frame = false;
            p->staging_bs.size = 0;
            if (ret != 0) return ret;
        }
    }
    return 0;
}

/* =========================== Public Parser API =========================== */

XeDecParser *xedec_parser_create(XeDecCodec codec, const uint8_t *extradata, size_t extradata_len,
                                 int32_t hint_width, int32_t hint_height) {
    XeDecParser *p = (XeDecParser *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->codec = codec;
    p->hint_width = hint_width > 0 ? hint_width : 1920;
    p->hint_height = hint_height > 0 ? hint_height : 1080;
    p->bit_depth = 8;
    if (codec == XEDEC_CODEC_H264) xedec_h264_init(p, extradata, extradata_len);
    else if (codec == XEDEC_CODEC_H265) xedec_h265_init(p, extradata, extradata_len);
    else if (codec == XEDEC_CODEC_VP9) xedec_vp9_init(p, extradata, extradata_len);
    else if (codec == XEDEC_CODEC_AV1) xedec_av1_init(p, extradata, extradata_len);
    return p;
}

void xedec_parser_destroy(XeDecParser *p) {
    if (!p) return;
    xedec_buf_free(&p->staging_bs);
    free(p);
}

int xedec_parser_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                              XeDecFrameCallback cb, void *ctx) {
    if (!p || !cb) return -1;
    switch (p->codec) {
        case XEDEC_CODEC_H264: return xedec_h264_parse_sample(p, buf, len, cb, ctx);
        case XEDEC_CODEC_H265: return xedec_h265_parse_sample(p, buf, len, cb, ctx);
        case XEDEC_CODEC_VP9:  return xedec_vp9_parse_sample(p, buf, len, cb, ctx);
        case XEDEC_CODEC_AV1:  return xedec_av1_parse_sample(p, buf, len, cb, ctx);
        default: return -1;
    }
}

bool xedec_parser_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out_info,
                                void *scratch_mem, size_t scratch_size) {
    if (!p || !out_info) return false;
    switch (p->codec) {
        case XEDEC_CODEC_H264: return xedec_h264_get_vk_params(p, out_info, scratch_mem, scratch_size);
        case XEDEC_CODEC_H265: return xedec_h265_get_vk_params(p, out_info, scratch_mem, scratch_size);
        case XEDEC_CODEC_VP9:  out_info->pNext = NULL; return true; /* VP9 needs no VkVideoSessionParameters! */
        case XEDEC_CODEC_AV1:  return xedec_av1_get_vk_params(p, out_info, scratch_mem, scratch_size);
        default: return false;
    }
}

void xedec_parser_get_profile(XeDecParser *p, int32_t *width, int32_t *height,
                              int32_t *bit_depth, int32_t *dpb_slots, uint32_t *std_profile) {
    if (!p) return;
    if (width) *width = p->cur_width;
    if (height) *height = p->cur_height;
    if (bit_depth) *bit_depth = p->bit_depth;
    if (dpb_slots) *dpb_slots = p->dpb_slots;
    if (std_profile) *std_profile = p->std_profile;
}
