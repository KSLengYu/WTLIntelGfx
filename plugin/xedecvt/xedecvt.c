/*
 * Intel Xe VideoToolbox Hardware Decoder Plugin.
 * Exposes XeDecVT_CreateInstance & XeDecVT_Register for H.264, HEVC, VP9, AV1.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "cm_vt_spi.h"
#include "xedec_bs.h"
#include "xedec_vk.h"

#include <dlfcn.h>
#include <IOKit/IOKitLib.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XEDEC_CODEC_AVC1 0x61766331U /* 'avc1' */
#define XEDEC_CODEC_AVC3 0x61766333U /* 'avc3' */
#define XEDEC_CODEC_HVC1 0x68766331U /* 'hvc1' */
#define XEDEC_CODEC_HEV1 0x68657631U /* 'hev1' */
#define XEDEC_CODEC_VP09 0x76703039U /* 'vp09' */
#define XEDEC_CODEC_AV01 0x61763031U /* 'av01' */

static XeVTSPI g_spi;
static pthread_once_t g_spi_once = PTHREAD_ONCE_INIT;
static bool g_spi_ok = false;

static void init_spi_once(void) {
    g_spi_ok = xedec_load_vt_spi(&g_spi);
}

bool xedec_load_vt_spi(XeVTSPI *spi) {
    memset(spi, 0, sizeof(*spi));
    spi->VTVideoDecoderGetClassID = dlsym(RTLD_DEFAULT, "VTVideoDecoderGetClassID");
    spi->CMDerivedObjectCreate = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
    spi->CMBaseObjectGetDerivedStorage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
    spi->VTDecoderSessionGetPixelBufferPool = dlsym(RTLD_DEFAULT, "VTDecoderSessionGetPixelBufferPool");
    spi->VTDecoderSessionSetPixelBufferAttributes = dlsym(RTLD_DEFAULT, "VTDecoderSessionSetPixelBufferAttributes");
    spi->VTDecoderSessionGetDestinationPixelBufferAttributes = dlsym(RTLD_DEFAULT, "VTDecoderSessionGetDestinationPixelBufferAttributes");
    spi->VTDecoderSessionEmitDecodedFrame = dlsym(RTLD_DEFAULT, "VTDecoderSessionEmitDecodedFrame");
    spi->VTRegisterVideoDecoderWithInfo = dlsym(RTLD_DEFAULT, "VTRegisterVideoDecoderWithInfo");
    spi->VTRegisterSupplementalVideoDecoderIfAvailable = dlsym(RTLD_DEFAULT, "VTRegisterSupplementalVideoDecoderIfAvailable");
    return spi->VTVideoDecoderGetClassID && spi->CMDerivedObjectCreate &&
           spi->CMBaseObjectGetDerivedStorage && spi->VTDecoderSessionGetPixelBufferPool &&
           spi->VTDecoderSessionSetPixelBufferAttributes && spi->VTDecoderSessionEmitDecodedFrame;
}

#define XEDEC_RB_SLOTS 2

typedef struct {
    VTVideoDecoderFrame frame_ref;
    CVPixelBufferRef    pb;
    int32_t             slot;
    int32_t             bit_depth;
    int32_t             crop_x, crop_y, crop_w, crop_h;
    int                 rb_idx;
    OSStatus            status;
    VTDecodeInfoFlags   emit_flags;
    bool                do_readback;
} XeOutJob;

typedef struct {
    VTVideoDecoderSession session;
    XeDecCodec            codec;
    XeDecParser          *parser;
    XeVkSession          *vk;
    int32_t               sess_w;
    int32_t               sess_h;
    int32_t               sess_bd;
    int32_t               sess_dpb;
    uint32_t              sess_prof;
    bool                  pb_attrs_set;
    pthread_mutex_t       lock;
    pthread_mutex_t       out_lock;
    pthread_cond_t        out_cv;
    pthread_t             out_thr;
    bool                  out_thr_on;
    bool                  out_stop;
    XeOutJob              out_q[XEDEC_RB_SLOTS];
    int                   out_qh, out_qt, out_q_count;
    int                   rb_inflight[XEDEC_RB_SLOTS];
    int                   next_rb_idx;
    bool                  cur_async;
    bool                  cur_queued_async;
} XeDecInstance;

static void *xe_out_thread(void *arg) {
    XeDecInstance *inst = (XeDecInstance *)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_mutex_lock(&inst->out_lock);
    for (;;) {
        while (inst->out_q_count == 0 && !inst->out_stop) {
            pthread_cond_wait(&inst->out_cv, &inst->out_lock);
        }
        if (inst->out_q_count == 0) break;
        XeOutJob j = inst->out_q[inst->out_qh];
        pthread_mutex_unlock(&inst->out_lock);

        bool ok = true;
        if (j.do_readback) {
            ok = xedec_vk_rb_to_pixelbuffer(inst->vk, j.rb_idx, j.bit_depth,
                                            j.crop_x, j.crop_y, j.crop_w, j.crop_h, j.pb);
            pthread_mutex_lock(&inst->out_lock);
            if (j.rb_idx >= 0 && j.rb_idx < XEDEC_RB_SLOTS && inst->rb_inflight[j.rb_idx] > 0) {
                inst->rb_inflight[j.rb_idx]--;
            }
            pthread_cond_broadcast(&inst->out_cv);
            pthread_mutex_unlock(&inst->out_lock);
        }

        OSStatus est = ok ? j.status : kVTVideoDecoderMalfunctionErr;
        VTDecodeInfoFlags efl = ok ? j.emit_flags : kVTDecodeInfo_FrameDropped;
        g_spi.VTDecoderSessionEmitDecodedFrame(inst->session, j.frame_ref, est, efl, ok ? j.pb : NULL);
        if (j.pb) CVPixelBufferRelease(j.pb);

        pthread_mutex_lock(&inst->out_lock);
        inst->out_qh = (inst->out_qh + 1) % XEDEC_RB_SLOTS;
        inst->out_q_count--;
        pthread_cond_broadcast(&inst->out_cv);
    }
    pthread_mutex_unlock(&inst->out_lock);
    return NULL;
}

static void xe_out_wait_rb(XeDecInstance *inst, int rb_idx) {
    if (rb_idx < 0 || rb_idx >= XEDEC_RB_SLOTS) return;
    pthread_mutex_lock(&inst->out_lock);
    while (inst->rb_inflight[rb_idx] > 0) {
        pthread_cond_wait(&inst->out_cv, &inst->out_lock);
    }
    pthread_mutex_unlock(&inst->out_lock);
}

static void xe_out_drain(XeDecInstance *inst) {
    pthread_mutex_lock(&inst->out_lock);
    while (inst->out_q_count > 0) {
        pthread_cond_wait(&inst->out_cv, &inst->out_lock);
    }
    pthread_mutex_unlock(&inst->out_lock);
}

static void xe_out_stop_join(XeDecInstance *inst) {
    pthread_mutex_lock(&inst->out_lock);
    while (inst->out_q_count > 0) {
        pthread_cond_wait(&inst->out_cv, &inst->out_lock);
    }
    bool join_it = inst->out_thr_on;
    inst->out_stop = true;
    pthread_cond_broadcast(&inst->out_cv);
    pthread_mutex_unlock(&inst->out_lock);
    if (join_it) {
        pthread_join(inst->out_thr, NULL);
        inst->out_thr_on = false;
    }
    inst->out_stop = false;
}

static bool xe_out_push(XeDecInstance *inst, XeOutJob j) {
    pthread_mutex_lock(&inst->out_lock);
    if (!inst->out_thr_on) {
        inst->out_stop = false;
        if (pthread_create(&inst->out_thr, NULL, xe_out_thread, inst) != 0) {
            pthread_mutex_unlock(&inst->out_lock);
            return false;
        }
        inst->out_thr_on = true;
    }
    while (inst->out_q_count >= XEDEC_RB_SLOTS) {
        pthread_cond_wait(&inst->out_cv, &inst->out_lock);
    }
    if (j.do_readback) {
        if (j.rb_idx < 0 || j.rb_idx >= XEDEC_RB_SLOTS) j.rb_idx = 0;
        inst->rb_inflight[j.rb_idx]++;
    }
    inst->out_q[inst->out_qt] = j;
    inst->out_qt = (inst->out_qt + 1) % XEDEC_RB_SLOTS;
    inst->out_q_count++;
    pthread_cond_broadcast(&inst->out_cv);
    pthread_mutex_unlock(&inst->out_lock);
    return true;
}

static XeDecCodec map_fourcc(FourCharCode fcc) {
    switch (fcc) {
        case XEDEC_CODEC_AVC1:
        case XEDEC_CODEC_AVC3: return XEDEC_CODEC_H264;
        case XEDEC_CODEC_HVC1:
        case XEDEC_CODEC_HEV1: return XEDEC_CODEC_H265;
        case XEDEC_CODEC_VP09: return XEDEC_CODEC_VP9;
        case XEDEC_CODEC_AV01: return XEDEC_CODEC_AV1;
        default: return XEDEC_CODEC_NONE;
    }
}

static bool extract_extradata(CMVideoFormatDescriptionRef desc, XeDecCodec codec,
                              const uint8_t **out_ptr, size_t *out_len) {
    *out_ptr = NULL;
    *out_len = 0;
    if (!desc) return false;
    CFDictionaryRef exts = CMFormatDescriptionGetExtensions(desc);
    if (!exts) return false;
    CFDictionaryRef atoms = (CFDictionaryRef)CFDictionaryGetValue(exts, CFSTR("SampleDescriptionExtensionAtoms"));
    if (!atoms || CFGetTypeID(atoms) != CFDictionaryGetTypeID()) return false;
    CFStringRef key = NULL;
    if (codec == XEDEC_CODEC_H264) key = CFSTR("avcC");
    else if (codec == XEDEC_CODEC_H265) key = CFSTR("hvcC");
    else if (codec == XEDEC_CODEC_VP9)  key = CFSTR("vpcC");
    else if (codec == XEDEC_CODEC_AV1)  key = CFSTR("av1C");
    if (!key) return false;
    CFDataRef data = (CFDataRef)CFDictionaryGetValue(atoms, key);
    if (!data || CFGetTypeID(data) != CFDataGetTypeID()) return false;
    *out_ptr = CFDataGetBytePtr(data);
    *out_len = (size_t)CFDataGetLength(data);
    return true;
}

static void update_pb_attrs(XeDecInstance *inst, int32_t w, int32_t h, int32_t bd) {
    if (w <= 0 || h <= 0) return;
    uint32_t fmt_video = (bd > 8) ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
                                  : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    uint32_t fmt_full  = (bd > 8) ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                                  : kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    int fmts[2] = { (int)fmt_video, (int)fmt_full };
    CFNumberRef fn[2];
    fn[0] = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmts[0]);
    fn[1] = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &fmts[1]);
    CFArrayRef fmt_arr = CFArrayCreate(kCFAllocatorDefault, (const void **)fn, 2, &kCFTypeArrayCallBacks);

    CFNumberRef wn = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &w);
    CFNumberRef hn = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &h);
    CFDictionaryRef empty_ios = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
                                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);

    const void *keys[5] = {
        kCVPixelBufferPixelFormatTypeKey,
        kCVPixelBufferWidthKey,
        kCVPixelBufferHeightKey,
        kCVPixelBufferIOSurfacePropertiesKey,
        kCVPixelBufferMetalCompatibilityKey,
    };
    const void *vals[5] = { fmt_arr, wn, hn, empty_ios, kCFBooleanTrue };
    CFDictionaryRef attrs = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, 5,
                                               &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    g_spi.VTDecoderSessionSetPixelBufferAttributes(inst->session, attrs);

    CFRelease(attrs);
    CFRelease(empty_ios);
    CFRelease(wn);
    CFRelease(hn);
    CFRelease(fmt_arr);
    CFRelease(fn[0]);
    CFRelease(fn[1]);
    inst->pb_attrs_set = true;
}

static bool ensure_vk_session(XeDecInstance *inst, const XeDecParsedFrame *frame) {
    int32_t cw = (frame->width + 15) & ~15;
    int32_t ch = (frame->height + 15) & ~15;
    int32_t w = 0, h = 0, bd = 8, dpb = 8;
    uint32_t prof = 0;
    xedec_parser_get_profile(inst->parser, &w, &h, &bd, &dpb, &prof);
    if (frame->bit_depth > 0) bd = frame->bit_depth;

    bool recreate = (!inst->vk || cw > inst->sess_w || ch > inst->sess_h || bd != inst->sess_bd);
    if (recreate) {
        xe_out_drain(inst);
        if (inst->vk) { xedec_vk_session_destroy(inst->vk); inst->vk = NULL; }
        inst->vk = xedec_vk_session_create(inst->codec, prof, bd, cw, ch, dpb);
        if (!inst->vk) return false;
        int32_t eff_dpb = dpb;
        if (eff_dpb < 2) eff_dpb = 4;
        if (eff_dpb > XEDEC_MAX_DPB_SLOTS) eff_dpb = XEDEC_MAX_DPB_SLOTS;
        inst->sess_w = cw;
        inst->sess_h = ch;
        inst->sess_bd = bd;
        inst->sess_dpb = eff_dpb;
        inst->sess_prof = prof;
    }

    if (recreate || frame->params_dirty) {
        uint8_t scratch[32768];
        VkVideoSessionParametersCreateInfoKHR pci = { .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR };
        if (xedec_parser_get_vk_params(inst->parser, &pci, scratch, sizeof(scratch))) {
            if (!xedec_vk_session_set_params(inst->vk, &pci)) return false;
        }
    }

    int32_t out_w = frame->crop_w > 0 ? frame->crop_w : frame->width;
    int32_t out_h = frame->crop_h > 0 ? frame->crop_h : frame->height;
    if (!inst->pb_attrs_set || recreate) {
        update_pb_attrs(inst, out_w, out_h, bd);
    }
    return true;
}

typedef struct {
    XeDecInstance      *inst;
    VTVideoDecoderFrame frame_ref;
    VTDecodeFrameFlags  flags;
    bool                emitted;
    OSStatus            status;
} XeFrameEmitCtx;

static int on_parsed_frame(void *ctx_ptr, XeDecParsedFrame *pf) {
    XeFrameEmitCtx *ec = (XeFrameEmitCtx *)ctx_ptr;
    XeDecInstance *inst = ec->inst;

    if (!ensure_vk_session(inst, pf)) {
        ec->status = kVTVideoDecoderBadDataErr;
        return -1;
    }

    int32_t slot = -1;
    if (getenv("XEDEC_DEBUG")) {
        fprintf(stderr, "xedec on_parsed_frame: codec=%d key=%d setup=%d refcnt=%u w=%d h=%d bs=%zu\n",
                pf->codec, pf->is_key, pf->setup_slot,
                (pf->codec == XEDEC_CODEC_AV1 ? pf->u.av1.ref_count : 0),
                pf->width, pf->height, pf->bs_size);
        if (pf->codec == XEDEC_CODEC_AV1) {
            fprintf(stderr, "  AV1 type=%d prim=%u refresh=0x%x tiles=%u off0=%u sz0=%u tc=%u tr=%u sbs=%u,%u\n",
                    pf->u.av1.std_pic.frame_type, pf->u.av1.std_pic.primary_ref_frame,
                    pf->u.av1.std_pic.refresh_frame_flags, pf->u.av1.vk_pic.tileCount,
                    pf->u.av1.tile_offsets[0], pf->u.av1.tile_sizes[0],
                    pf->u.av1.tile_info.TileCols, pf->u.av1.tile_info.TileRows,
                    pf->u.av1.wid_in_sbs_minus_1[0], pf->u.av1.ht_in_sbs_minus_1[0]);
        }
    }
    if (!xedec_vk_decode_frame(inst->vk, pf, &slot)) {
        ec->status = kVTVideoDecoderMalfunctionErr;
        return -1;
    }

    /* Respect show_frame=0 on VP9/AV1 non-displayed frames */
    if ((pf->codec == XEDEC_CODEC_VP9 || pf->codec == XEDEC_CODEC_AV1) && !pf->emit_immediately) {
        return 0;
    }

    if (ec->flags & kVTDecodeFrame_DoNotOutputFrame) {
        if (!ec->emitted) {
            if (inst->cur_async && inst->out_thr_on) {
                XeOutJob dj = {
                    .frame_ref = ec->frame_ref,
                    .status = noErr,
                    .emit_flags = kVTDecodeInfo_FrameDropped,
                    .do_readback = false,
                };
                if (xe_out_push(inst, dj)) {
                    inst->cur_queued_async = true;
                    ec->emitted = true;
                    return 0;
                }
            }
            xe_out_drain(inst);
            g_spi.VTDecoderSessionEmitDecodedFrame(inst->session, ec->frame_ref, noErr,
                                                  kVTDecodeInfo_FrameDropped, NULL);
            ec->emitted = true;
        }
        return 0;
    }

    CVPixelBufferPoolRef pool = g_spi.VTDecoderSessionGetPixelBufferPool(inst->session);
    CVPixelBufferRef pb = NULL;
    if (pool) {
        CVReturn cr = CVPixelBufferPoolCreatePixelBuffer(kCFAllocatorDefault, pool, &pb);
        if (cr != kCVReturnSuccess) pb = NULL;
    }
    if (!pb) {
        int32_t out_w = pf->crop_w > 0 ? pf->crop_w : pf->width;
        int32_t out_h = pf->crop_h > 0 ? pf->crop_h : pf->height;
        uint32_t pfmt = (pf->bit_depth > 8) ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange
                                            : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        CFDictionaryRef empty_ios = CFDictionaryCreate(kCFAllocatorDefault, NULL, NULL, 0,
                                                       &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *ak[2] = { kCVPixelBufferIOSurfacePropertiesKey, kCVPixelBufferMetalCompatibilityKey };
        const void *av[2] = { empty_ios, kCFBooleanTrue };
        CFDictionaryRef pa = CFDictionaryCreate(kCFAllocatorDefault, ak, av, 2,
                                                &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CVPixelBufferCreate(kCFAllocatorDefault, (size_t)out_w, (size_t)out_h, pfmt, pa, &pb);
        CFRelease(pa);
        CFRelease(empty_ios);
    }

    if (!pb) {
        ec->status = kVTAllocationFailedErr;
        return -1;
    }

    if (inst->cur_async) {
        int rb_idx = inst->next_rb_idx;
        xe_out_wait_rb(inst, rb_idx);
        if (!xedec_vk_copy_to_rb(inst->vk, rb_idx, slot)) {
            CVPixelBufferRelease(pb);
            ec->status = kVTVideoDecoderMalfunctionErr;
            return -1;
        }
        XeOutJob j = {
            .frame_ref = ec->frame_ref,
            .pb = pb,
            .slot = slot,
            .bit_depth = pf->bit_depth,
            .crop_x = pf->crop_x,
            .crop_y = pf->crop_y,
            .crop_w = pf->crop_w,
            .crop_h = pf->crop_h,
            .rb_idx = rb_idx,
            .status = noErr,
            .emit_flags = 0,
            .do_readback = true,
        };
        if (xe_out_push(inst, j)) {
            inst->next_rb_idx = (rb_idx + 1) % XEDEC_RB_SLOTS;
            inst->cur_queued_async = true;
            ec->emitted = true;
            return 0;
        }
        xe_out_drain(inst);
        if (!xedec_vk_rb_to_pixelbuffer(inst->vk, rb_idx, pf->bit_depth,
                                        pf->crop_x, pf->crop_y, pf->crop_w, pf->crop_h, pb)) {
            CVPixelBufferRelease(pb);
            ec->status = kVTVideoDecoderMalfunctionErr;
            return -1;
        }
        g_spi.VTDecoderSessionEmitDecodedFrame(inst->session, ec->frame_ref, noErr, 0, pb);
        CVPixelBufferRelease(pb);
        ec->emitted = true;
        return 0;
    }

    xe_out_drain(inst);
    if (!xedec_vk_readback_to_pixelbuffer_idx(inst->vk, 0, slot, pf->bit_depth,
                                              pf->crop_x, pf->crop_y, pf->crop_w, pf->crop_h, pb)) {
        CVPixelBufferRelease(pb);
        ec->status = kVTVideoDecoderMalfunctionErr;
        return -1;
    }

    g_spi.VTDecoderSessionEmitDecodedFrame(inst->session, ec->frame_ref, noErr, 0, pb);
    CVPixelBufferRelease(pb);
    ec->emitted = true;
    return 0;
}

/* ==================== CMBaseObject + Decoder Class Callbacks ==================== */

static Boolean xe_base_equal(CMBaseObjectRef a, CMBaseObjectRef b) { return a == b; }
static OSStatus xe_base_invalidate(CMBaseObjectRef obj) { (void)obj; return noErr; }
static void xe_base_finalize(CMBaseObjectRef obj) {
    XeDecInstance **slot = (XeDecInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    if (slot && *slot) {
        XeDecInstance *inst = *slot;
        pthread_mutex_lock(&inst->lock);
        xe_out_stop_join(inst);
        if (inst->vk) { xedec_vk_session_destroy(inst->vk); inst->vk = NULL; }
        if (inst->parser) { xedec_parser_destroy(inst->parser); inst->parser = NULL; }
        pthread_mutex_unlock(&inst->lock);
        pthread_cond_destroy(&inst->out_cv);
        pthread_mutex_destroy(&inst->out_lock);
        pthread_mutex_destroy(&inst->lock);
        free(inst);
        *slot = NULL;
    }
}
static CFStringRef xe_base_debug_desc(CMBaseObjectRef obj) {
    (void)obj;
    return CFRetain(CFSTR("XeDecVT Intel Xe Vulkan Video Decoder"));
}
static uint64_t xe_nmx_registry_id(void) {
    static uint64_t cached = 0;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    void (^lookup)(void) = ^{
        io_service_t nmx = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
        if (nmx) {
            IORegistryEntryGetRegistryEntryID(nmx, &cached);
            IOObjectRelease(nmx);
        }
    };
    (void)once;
    if (!cached) lookup();
    return cached;
}

static OSStatus xe_base_copy_prop(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *out_val) {
    (void)obj;
    if (!key || !out_val) return -12780; /* kCMBaseObjectError_ParamErr */
    if (CFEqual(key, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder)) {
        *(CFTypeRef *)out_val = kCFBooleanTrue;
        return noErr;
    }
    if (CFEqual(key, kVTDecompressionPropertyKey_RealTime)) {
        *(CFTypeRef *)out_val = kCFBooleanTrue;
        return noErr;
    }
    if (CFEqual(key, CFSTR("SupportsUsingHardwareAcceleratedVideoDecoder"))) {
        *(CFTypeRef *)out_val = kCFBooleanTrue;
        return noErr;
    }
    if (CFEqual(key, CFSTR("UsingMetalRegistryID"))) {
        uint64_t rid = xe_nmx_registry_id();
        if (rid) {
            *(CFTypeRef *)out_val = CFNumberCreate(alloc, kCFNumberSInt64Type, &rid);
            return *(CFTypeRef *)out_val ? noErr : kVTAllocationFailedErr;
        }
    }
    return -12784; /* kCMBaseObjectError_PropertyNotSupported */
}
static OSStatus xe_base_set_prop(CMBaseObjectRef obj, CFStringRef key, CFTypeRef val) {
    (void)obj; (void)key; (void)val;
    return noErr;
}
static OSStatus xe_base_barrier(CMBaseObjectRef obj) { (void)obj; return noErr; }

static OSStatus xe_dec_start_session(VTVideoDecoderRef dec, VTVideoDecoderSession sess,
                                     CMVideoFormatDescriptionRef desc) {
    XeDecInstance **slot = (XeDecInstance **)g_spi.CMBaseObjectGetDerivedStorage(dec);
    if (!slot || !*slot || !desc) return -12780;
    XeDecInstance *inst = *slot;
    if (!xedec_vk_global_init()) return kVTVideoDecoderNotAvailableNowErr;

    FourCharCode fcc = CMFormatDescriptionGetMediaSubType(desc);
    XeDecCodec codec = map_fourcc(fcc);
    if (codec == XEDEC_CODEC_NONE) return kVTVideoDecoderUnsupportedDataFormatErr;

    CMVideoDimensions dims = CMVideoFormatDescriptionGetDimensions(desc);
    const uint8_t *extra = NULL;
    size_t extra_len = 0;
    extract_extradata(desc, codec, &extra, &extra_len);

    pthread_mutex_lock(&inst->lock);
    xe_out_drain(inst);
    inst->session = sess;
    inst->codec = codec;
    if (inst->parser) xedec_parser_destroy(inst->parser);
    inst->parser = xedec_parser_create(codec, extra, extra_len, dims.width, dims.height);
    if (!inst->parser) {
        pthread_mutex_unlock(&inst->lock);
        return kVTAllocationFailedErr;
    }
    int32_t w = dims.width, h = dims.height, bd = 8, dpb = 8;
    uint32_t prof = 0;
    xedec_parser_get_profile(inst->parser, &w, &h, &bd, &dpb, &prof);
    if (w > 0 && h > 0) update_pb_attrs(inst, w, h, bd);
    pthread_mutex_unlock(&inst->lock);
    return noErr;
}

static OSStatus xe_dec_decode_frame(VTVideoDecoderRef dec, VTVideoDecoderFrame frame,
                                    CMSampleBufferRef sbuf, VTDecodeFrameFlags flags,
                                    VTDecodeInfoFlags *info_flags_out) {
    XeDecInstance **slot = (XeDecInstance **)g_spi.CMBaseObjectGetDerivedStorage(dec);
    if (!slot || !*slot || !sbuf) return -12780;
    XeDecInstance *inst = *slot;

    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sbuf);
    if (!bb) return kVTVideoDecoderBadDataErr;
    size_t total_len = CMBlockBufferGetDataLength(bb);
    if (total_len == 0) return kVTVideoDecoderBadDataErr;

    uint8_t stack_buf[65536];
    uint8_t *heap_buf = NULL;
    uint8_t *data_ptr = NULL;
    size_t avail_len = 0;
    char *direct_ptr = NULL;
    if (CMBlockBufferGetDataPointer(bb, 0, &avail_len, NULL, &direct_ptr) == kCMBlockBufferNoErr &&
        direct_ptr && avail_len >= total_len) {
        data_ptr = (uint8_t *)direct_ptr;
    } else {
        data_ptr = stack_buf;
        if (total_len > sizeof(stack_buf)) {
            heap_buf = (uint8_t *)malloc(total_len);
            if (!heap_buf) return kVTAllocationFailedErr;
            data_ptr = heap_buf;
        }
        if (CMBlockBufferCopyDataBytes(bb, 0, total_len, data_ptr) != kCMBlockBufferNoErr) {
            free(heap_buf);
            return kVTVideoDecoderBadDataErr;
        }
    }

    static int sync_env = -1;
    if (sync_env < 0) sync_env = getenv("XEDEC_SYNC") ? 1 : 0;

    pthread_mutex_lock(&inst->lock);
    inst->cur_async = ((flags & kVTDecodeFrame_EnableAsynchronousDecompression) != 0) && !sync_env;
    inst->cur_queued_async = false;
    XeFrameEmitCtx ec = {
        .inst = inst,
        .frame_ref = frame,
        .flags = flags,
        .emitted = false,
        .status = noErr,
    };
    int r = xedec_parser_parse_sample(inst->parser, data_ptr, total_len, on_parsed_frame, &ec);
    if (!ec.emitted) {
        OSStatus emit_st = (ec.status != noErr) ? ec.status : ((r != 0) ? kVTVideoDecoderBadDataErr : noErr);
        if (emit_st == noErr && inst->cur_async && inst->out_thr_on) {
            XeOutJob dj = {
                .frame_ref = frame,
                .status = emit_st,
                .emit_flags = kVTDecodeInfo_FrameDropped,
                .do_readback = false,
            };
            if (xe_out_push(inst, dj)) {
                inst->cur_queued_async = true;
                ec.emitted = true;
            }
        }
        if (!ec.emitted) {
            xe_out_drain(inst);
            g_spi.VTDecoderSessionEmitDecodedFrame(inst->session, frame, emit_st,
                                                  kVTDecodeInfo_FrameDropped, NULL);
        }
    }
    bool queued_async = inst->cur_queued_async;
    OSStatus st = ec.status;
    pthread_mutex_unlock(&inst->lock);

    free(heap_buf);
    if (info_flags_out) *info_flags_out = queued_async ? kVTDecodeInfo_Asynchronous : 0;
    return st;
}

static OSStatus xe_dec_copy_supported_props(VTVideoDecoderRef dec, CFDictionaryRef *out_dict) {
    (void)dec;
    if (!out_dict) return -12780;
    const void *pk[2] = { kVTPropertyTypeKey, kVTPropertyReadWriteStatusKey };
    const void *pv[2] = { kVTPropertyType_Boolean, kVTPropertyReadWriteStatus_ReadOnly };
    CFDictionaryRef ro_bool = CFDictionaryCreate(kCFAllocatorDefault, pk, pv, 2,
                                                 &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *dk[2] = { kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder,
                          kVTDecompressionPropertyKey_RealTime };
    const void *dv[2] = { ro_bool, ro_bool };
    *out_dict = CFDictionaryCreate(kCFAllocatorDefault, dk, dv, 2,
                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFRelease(ro_bool);
    return noErr;
}

static OSStatus xe_dec_set_props(VTVideoDecoderRef dec, CFDictionaryRef props) {
    (void)dec; (void)props; return noErr;
}
static OSStatus xe_dec_copy_ser_props(VTVideoDecoderRef dec, CFAllocatorRef alloc, CFDictionaryRef *out) {
    (void)dec;
    *out = CFDictionaryCreate(alloc, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    return noErr;
}
static Boolean xe_dec_can_accept(VTVideoDecoderRef dec, CMFormatDescriptionRef desc) {
    (void)dec;
    if (!desc) return false;
    return map_fourcc(CMFormatDescriptionGetMediaSubType(desc)) != XEDEC_CODEC_NONE;
}
static OSStatus xe_dec_finish_delayed(VTVideoDecoderRef dec) {
    XeDecInstance **slot = (XeDecInstance **)g_spi.CMBaseObjectGetDerivedStorage(dec);
    if (slot && *slot) {
        XeDecInstance *inst = *slot;
        pthread_mutex_lock(&inst->lock);
        xe_out_drain(inst);
        pthread_mutex_unlock(&inst->lock);
    }
    return noErr;
}

static const XeCMBaseClass k_base_class = {
    .version = 1,
    .derivedStorageSize = sizeof(XeDecInstance *),
    .equal = xe_base_equal,
    .invalidate = xe_base_invalidate,
    .finalize = xe_base_finalize,
    .copyDebugDescription = xe_base_debug_desc,
    .copyProperty = xe_base_copy_prop,
    .setProperty = xe_base_set_prop,
    .notificationBarrier = xe_base_barrier,
    .protocolTable = NULL,
};

static const XeDecoderClass k_dec_class = {
    .version = 1,
    .startSession = xe_dec_start_session,
    .decodeFrame = xe_dec_decode_frame,
    .copySupportedPropertyDictionary = xe_dec_copy_supported_props,
    .setProperties = xe_dec_set_props,
    .copySerializableProperties = xe_dec_copy_ser_props,
    .canAcceptFormatDescription = xe_dec_can_accept,
    .finishDelayedFrames = xe_dec_finish_delayed,
};

static const XeDecoderVTable k_vtable = {
    .base = { .reserved = NULL, .baseClass = &k_base_class },
    .decoderClass = &k_dec_class,
};

/* ==================== Public Exported Factory & Registration ==================== */

OSStatus XeDecVT_CreateInstance(FourCharCode codec, CFAllocatorRef alloc, void **out_decoder) {
    pthread_once(&g_spi_once, init_spi_once);
    if (!g_spi_ok || !out_decoder) return kVTVideoDecoderNotAvailableNowErr;
    if (map_fourcc(codec) == XEDEC_CODEC_NONE) return kVTCouldNotFindVideoDecoderErr;
    if (!xedec_vk_global_init()) return kVTVideoDecoderNotAvailableNowErr;

    CMBaseObjectRef obj = NULL;
    OSStatus st = g_spi.CMDerivedObjectCreate(alloc, &k_vtable, g_spi.VTVideoDecoderGetClassID(), &obj);
    if (st != noErr || !obj) return st ? st : kVTAllocationFailedErr;

    XeDecInstance *inst = (XeDecInstance *)calloc(1, sizeof(*inst));
    if (!inst) {
        CFRelease(obj);
        return kVTAllocationFailedErr;
    }
    pthread_mutex_init(&inst->lock, NULL);
    pthread_mutex_init(&inst->out_lock, NULL);
    pthread_cond_init(&inst->out_cv, NULL);

    XeDecInstance **slot = (XeDecInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    *slot = inst;
    *out_decoder = obj;
    return noErr;
}

static OSStatus reg_one(uint32_t fourcc, CFStringRef impl_id, CFStringRef impl_name, int rating) {
    CFNumberRef rat = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &rating);
    uint64_t rid = xe_nmx_registry_id();
    CFNumberRef rid_num = rid ? CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &rid) : NULL;
    const void *keys[5] = {
        CFSTR("CMClassImplementationID"),
        CFSTR("CMClassImplementationName"),
        CFSTR("VTRating"),
        CFSTR("VTIsHardwareAccelerated"),
        CFSTR("VTDecoderMetalRegistryID"),
    };
    const void *vals[5] = { impl_id, impl_name, rat, kCFBooleanTrue, rid_num };
    CFIndex n = rid_num ? 5 : 4;
    CFDictionaryRef info = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, n,
                                              &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    OSStatus st = g_spi.VTRegisterVideoDecoderWithInfo(fourcc, info, (void *)XeDecVT_CreateInstance);
    CFRelease(info);
    if (rid_num) CFRelease(rid_num);
    CFRelease(rat);
    return st;
}

int32_t XeDecVT_Register(int rating) {
    pthread_once(&g_spi_once, init_spi_once);
    if (!g_spi_ok || !g_spi.VTRegisterVideoDecoderWithInfo) return -1;
    if (!xedec_vk_global_init()) return -2;
    if (rating <= 0) rating = 1000;

    /* Note: do not fail if optional supplemental codecs fail; register all supported codecs */
    OSStatus st = noErr;
    st |= reg_one(XEDEC_CODEC_AVC1, CFSTR("com.wtl.videodecoder.xe.avc"), CFSTR("Intel Xe Vulkan Video H.264"), rating);
    reg_one(XEDEC_CODEC_AVC3, CFSTR("com.wtl.videodecoder.xe.avc3"), CFSTR("Intel Xe Vulkan Video H.264"), rating);
    st |= reg_one(XEDEC_CODEC_HVC1, CFSTR("com.wtl.videodecoder.xe.hevc"), CFSTR("Intel Xe Vulkan Video HEVC"), rating);
    reg_one(XEDEC_CODEC_HEV1, CFSTR("com.wtl.videodecoder.xe.hev1"), CFSTR("Intel Xe Vulkan Video HEVC"), rating);
    reg_one(XEDEC_CODEC_VP09, CFSTR("com.wtl.videodecoder.xe.vp9"), CFSTR("Intel Xe Vulkan Video VP9"), rating);
    reg_one(XEDEC_CODEC_AV01, CFSTR("com.wtl.videodecoder.xe.av1"), CFSTR("Intel Xe Vulkan Video AV1"), rating);

    if (g_spi.VTRegisterSupplementalVideoDecoderIfAvailable) {
        g_spi.VTRegisterSupplementalVideoDecoderIfAvailable(XEDEC_CODEC_VP09);
        g_spi.VTRegisterSupplementalVideoDecoderIfAvailable(XEDEC_CODEC_AV01);
    }
    return (int32_t)st;
}
