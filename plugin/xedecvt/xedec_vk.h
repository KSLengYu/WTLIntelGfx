/*
 * Intel Xe Vulkan Video Decode backend.
 * Loads libvulkan_intel.dylib directly via vk_icdGetInstanceProcAddr so NVIDIA dGPU is never touched.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEDEC_VK_H
#define XEDEC_VK_H

#include "xedec_bs.h"
#include <CoreVideo/CoreVideo.h>

typedef struct XeVkSession XeVkSession;

/* Initialize global Intel Xe Vulkan Video runtime (thread-safe, once). */
bool xedec_vk_global_init(void);

/* Create/reconfigure decode session for codec, profile, bit_depth, coded extent, DPB slot count. */
XeVkSession *xedec_vk_session_create(XeDecCodec codec, uint32_t std_profile, int32_t bit_depth,
                                     int32_t coded_w, int32_t coded_h, int32_t dpb_slots);
void xedec_vk_session_destroy(XeVkSession *s);

/* Upload VkVideoSessionParametersKHR (required for H.264/HEVC/AV1). Safe to call when dirty. */
bool xedec_vk_session_set_params(XeVkSession *s, const VkVideoSessionParametersCreateInfoKHR *params_ci);

/* Decode one parsed frame into its target DPB/scratch slot. */
bool xedec_vk_decode_frame(XeVkSession *s, const XeDecParsedFrame *frame, int32_t *out_slot);

/* Read back decoded layer `slot` into `dst_pb` (NV12 or P010), cropping (crop_x, crop_y, crop_w, crop_h). */
bool xedec_vk_copy_to_rb(XeVkSession *s, int rb_idx, int32_t slot);
bool xedec_vk_rb_to_pixelbuffer(XeVkSession *s, int rb_idx, int32_t bit_depth,
                                int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                CVPixelBufferRef dst_pb);
bool xedec_vk_readback_to_pixelbuffer(XeVkSession *s, int32_t slot, int32_t bit_depth,
                                      int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                      CVPixelBufferRef dst_pb);
bool xedec_vk_readback_to_pixelbuffer_idx(XeVkSession *s, int rb_idx, int32_t slot, int32_t bit_depth,
                                          int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                          CVPixelBufferRef dst_pb);

#endif /* XEDEC_VK_H */
