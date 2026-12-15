/*
 * Intel Xe Vulkan Video Encode backend header.
 * Directly loads Intel Vulkan ICD (never loads NVIDIA/NVK).
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEENC_VK_H
#define XEENC_VK_H

#include <CoreVideo/CoreVideo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct XeEncVkSession XeEncVkSession;

typedef struct {
    bool     is_hevc;
    bool     is_10bit;
    int32_t  width;
    int32_t  height;
    int32_t  fps;
    int32_t  bitrate;      /* bits/sec; 0 = CQP */
    int32_t  max_bitrate;  /* bits/sec */
    bool     cbr;
    int32_t  qp;           /* 10..51 for CQP fallback */
    int32_t  idr_period;   /* 0 = auto (~2s or 60 frames) */
    int32_t  h264_profile; /* 66=Baseline, 77=Main, 100=High */
    bool     h264_cabac;
    bool     real_time;
    bool     full_range;
    int32_t  colour[3];    /* H.273: primaries, transfer, matrix (0 = unset) */
} XeEncVkConfig;

bool xeenc_vk_global_init(void);

XeEncVkSession *xeenc_vk_session_create(const XeEncVkConfig *cfg,
                                        uint8_t *out_hdr, size_t out_hdr_cap, size_t *out_hdr_sz);

void xeenc_vk_session_destroy(XeEncVkSession *s);

/* Updates bitrate / cbr / qp dynamically if changed mid-stream */
void xeenc_vk_update_rc(XeEncVkSession *s, int32_t bitrate, int32_t max_bitrate, bool cbr, int32_t qp, int32_t fps);

/* Encodes one CVPixelBuffer; returns Annex-B slice pointer owned until next encode call on this session */
bool xeenc_vk_encode_frame(XeEncVkSession *s, CVPixelBufferRef pb, bool force_idr,
                           bool *out_is_idr, const uint8_t **out_data, size_t *out_size);

#endif /* XEENC_VK_H */
