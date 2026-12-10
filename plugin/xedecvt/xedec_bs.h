/*
 * Bitstream & DPB state parsers for H.264, HEVC, VP9, AV1 -> Vulkan Video StdVideo structs.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEDEC_BS_H
#define XEDEC_BS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#define XEDEC_MAX_DPB_SLOTS 17
#define XEDEC_MAX_SLICES    64
#define XEDEC_MAX_TILES     256

typedef enum {
    XEDEC_CODEC_NONE = 0,
    XEDEC_CODEC_H264,
    XEDEC_CODEC_H265,
    XEDEC_CODEC_VP9,
    XEDEC_CODEC_AV1,
} XeDecCodec;

/* Bitstream buffer output for Vulkan submit (resized dynamically on caller struct) */
typedef struct {
    uint8_t *data;
    size_t   size;
    size_t   cap;
} XeDecBuf;

static inline void xedec_buf_free(XeDecBuf *b) {
    free(b->data); b->data = NULL; b->size = 0; b->cap = 0;
}

/* Parsed frame ready to submit to Vulkan Video */
typedef struct {
    XeDecCodec codec;
    bool       is_key;
    bool       is_reference;
    bool       emit_immediately; /* VP9/AV1 show_frame / show_existing_frame */
    bool       skip_decode;      /* AV1 show_existing_frame with valid slot */
    int32_t    setup_slot;       /* >=0 writes into DPB slot, <0 non-ref scratch slot */
    int32_t    display_poc;      /* monotonically increasing or POC for B-frame reorder */
    int32_t    width;
    int32_t    height;
    int32_t    crop_x, crop_y, crop_w, crop_h;
    int32_t    bit_depth;        /* 8 or 10 */
    bool       params_dirty;     /* true when SPS/PPS/VPS/SeqHdr changed */

    /* Bitstream staging payload formatted for ANV (copied to VkBuffer) */
    uint8_t   *bs_data;
    size_t     bs_size;
    uint32_t   bs_capacity_hint;

    /* Per-codec Vulkan Video structures */
    union {
        struct {
            StdVideoDecodeH264PictureInfo       std_pic;
            VkVideoDecodeH264PictureInfoKHR     vk_pic;
            uint32_t                            slice_offsets[XEDEC_MAX_SLICES];
            StdVideoDecodeH264ReferenceInfo     ref_info[XEDEC_MAX_DPB_SLOTS];
            VkVideoDecodeH264DpbSlotInfoKHR     ref_dpb[XEDEC_MAX_DPB_SLOTS];
            int32_t                             ref_slots[XEDEC_MAX_DPB_SLOTS];
            uint32_t                            ref_count;
            StdVideoDecodeH264ReferenceInfo     setup_std_ref;
            VkVideoDecodeH264DpbSlotInfoKHR     setup_dpb;
        } h264;
        struct {
            StdVideoDecodeH265PictureInfo       std_pic;
            VkVideoDecodeH265PictureInfoKHR     vk_pic;
            uint32_t                            slice_offsets[XEDEC_MAX_SLICES];
            StdVideoDecodeH265ReferenceInfo     ref_info[XEDEC_MAX_DPB_SLOTS];
            VkVideoDecodeH265DpbSlotInfoKHR     ref_dpb[XEDEC_MAX_DPB_SLOTS];
            int32_t                             ref_slots[XEDEC_MAX_DPB_SLOTS];
            uint32_t                            ref_count;
            StdVideoDecodeH265ReferenceInfo     setup_std_ref;
            VkVideoDecodeH265DpbSlotInfoKHR     setup_dpb;
        } h265;
        struct {
            StdVideoDecodeVP9PictureInfo        std_pic;
            VkVideoDecodeVP9PictureInfoKHR      vk_pic;
            StdVideoVP9ColorConfig              color_cfg;
            StdVideoVP9LoopFilter               lf;
            StdVideoVP9Segmentation             seg;
            uint32_t                            tile_offsets[1]; /* unused; uses compressedHeaderOffset */
            int32_t                             ref_slots[8];
            uint32_t                            ref_count;
        } vp9;
        struct {
            StdVideoDecodeAV1PictureInfo        std_pic;
            VkVideoDecodeAV1PictureInfoKHR      vk_pic;
            StdVideoAV1TileInfo                 tile_info;
            StdVideoAV1Quantization             quant;
            StdVideoAV1Segmentation             seg;
            StdVideoAV1LoopFilter               lf;
            StdVideoAV1CDEF                     cdef;
            StdVideoAV1LoopRestoration          lr;
            StdVideoAV1GlobalMotion             gm;
            StdVideoAV1FilmGrain                fg;
            uint16_t                            mi_col_starts[65];
            uint16_t                            mi_row_starts[65];
            uint16_t                            wid_in_sbs_minus_1[64];
            uint16_t                            ht_in_sbs_minus_1[64];
            uint32_t                            tile_offsets[XEDEC_MAX_TILES];
            uint32_t                            tile_sizes[XEDEC_MAX_TILES];
            StdVideoDecodeAV1ReferenceInfo      ref_info[8];
            VkVideoDecodeAV1DpbSlotInfoKHR      ref_dpb[8];
            int32_t                             ref_slots[8];
            uint32_t                            ref_count;
            StdVideoDecodeAV1ReferenceInfo      setup_std_ref;
            VkVideoDecodeAV1DpbSlotInfoKHR      setup_dpb;
        } av1;
    } u;
} XeDecParsedFrame;

/* Opaque parser state holding SPS/PPS/VPS/SeqHdr tables and DPB slot tracking */
typedef struct XeDecParser XeDecParser;

XeDecParser *xedec_parser_create(XeDecCodec codec, const uint8_t *extradata, size_t extradata_len,
                                 int32_t hint_width, int32_t hint_height);
void xedec_parser_destroy(XeDecParser *p);

/* Feed one CMSampleBuffer payload (AVCC/HVCC length-prefixed for 264/265, raw/superframe for VP9, OBU temporal unit for AV1).
   VP9 superframes or multi-frame packets may emit >1 frame; callback receives each parsed frame before returning. */
typedef int (*XeDecFrameCallback)(void *ctx, XeDecParsedFrame *frame);

int xedec_parser_parse_sample(XeDecParser *p, const uint8_t *buf, size_t len,
                              XeDecFrameCallback cb, void *ctx);

/* Query current Vulkan Video session parameter sets for VkVideoSessionParametersCreateInfoKHR */
bool xedec_parser_get_vk_params(XeDecParser *p, VkVideoSessionParametersCreateInfoKHR *out_info,
                                void *scratch_mem, size_t scratch_size);

/* Notify parser when an H.264/HEVC DPB slot becomes free after output consumption (no-op for fixed-ref slots) */
void xedec_parser_get_profile(XeDecParser *p, int32_t *width, int32_t *height,
                              int32_t *bit_depth, int32_t *dpb_slots, uint32_t *std_profile);

#endif /* XEDEC_BS_H */
