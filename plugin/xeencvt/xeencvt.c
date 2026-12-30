/*
 * Intel Xe VideoToolbox Hardware Encoder plugin.
 * Registers H.264 ('avc1') & HEVC ('hvc1' Main / Main10) hardware encoders backed by xeenc_vk (ANV VDEnc).
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xeenc_vt_spi.h"
#include "xeenc_vk.h"

#include <dlfcn.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurface.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef kVTCouldNotFindVideoEncoderErr
#define kVTCouldNotFindVideoEncoderErr (-12908)
#endif
#ifndef kVTVideoEncoderNotAvailableNowErr
#define kVTVideoEncoderNotAvailableNowErr (-12915)
#endif
#ifndef kVTVideoEncoderMalfunctionErr
#define kVTVideoEncoderMalfunctionErr (-12911)
#endif
#ifndef kVTPropertyNotSupportedErr
#define kVTPropertyNotSupportedErr (-12900)
#endif
#ifndef kVTAllocationFailedErr
#define kVTAllocationFailedErr (-12901)
#endif
#ifndef kVTPixelTransferNotSupportedErr
#define kVTPixelTransferNotSupportedErr (-12905)
#endif

static XeEncVTSPI g_spi;
static pthread_once_t g_spi_once = PTHREAD_ONCE_INIT;
static bool g_spi_ok = false;

static void init_spi_once(void) {
    g_spi.VTVideoEncoderGetClassID = dlsym(RTLD_DEFAULT, "VTVideoEncoderGetClassID");
    g_spi.CMDerivedObjectCreate = dlsym(RTLD_DEFAULT, "CMDerivedObjectCreate");
    g_spi.CMBaseObjectGetDerivedStorage = dlsym(RTLD_DEFAULT, "CMBaseObjectGetDerivedStorage");
    g_spi.VTEncoderSessionSetPixelBufferAttributes = dlsym(RTLD_DEFAULT, "VTEncoderSessionSetPixelBufferAttributes");
    g_spi.VTEncoderSessionEmitEncodedFrame = dlsym(RTLD_DEFAULT, "VTEncoderSessionEmitEncodedFrame");
    g_spi.VTRegisterVideoEncoderWithInfo = dlsym(RTLD_DEFAULT, "VTRegisterVideoEncoderWithInfo");
    g_spi_ok = (g_spi.VTVideoEncoderGetClassID && g_spi.CMDerivedObjectCreate &&
                g_spi.CMBaseObjectGetDerivedStorage && g_spi.VTEncoderSessionSetPixelBufferAttributes &&
                g_spi.VTEncoderSessionEmitEncodedFrame && g_spi.VTRegisterVideoEncoderWithInfo);
}

bool xeenc_load_vt_spi(XeEncVTSPI *spi) {
    pthread_once(&g_spi_once, init_spi_once);
    if (spi && g_spi_ok) *spi = g_spi;
    return g_spi_ok;
}

typedef struct {
    VTEncoderFrameRef frame_ref;
    CVImageBufferRef  img;
    CMTime            pts;
    CMTime            dur;
    bool              force_idr;
} XeQueuedFrame;

typedef struct {
    pthread_mutex_t       lock;
    pthread_cond_t        cv;
    VTEncoderSessionRef   session;
    CMVideoFormatDescriptionRef fmt;
    XeEncVkSession       *vk;

    bool    is_hevc;
    bool    is_10bit;
    int32_t width;
    int32_t height;
    int32_t fps;
    int32_t bitrate;
    int32_t max_bitrate;
    bool    cbr;
    int32_t qp;
    int32_t max_key_interval;
    int32_t h264_profile;
    int32_t entropy; /* -1 auto, 0 cavlc, 1 cabac */
    bool    real_time;
    bool    speed_over_quality;
    bool    full_range;
    int32_t colour[3];

    bool    opened;
    bool    failed;
    bool    stop;
    bool    thread_on;
    pthread_t thread;

    XeQueuedFrame *q;
    uint32_t qcap;
    uint32_t qh;
    uint32_t qt;
    uint32_t inflight;
} XeEncInstance;

/* ==================== Colour Helpers ==================== */

static const struct { int kind, code; const CFStringRef *str; } k_colour_map[] = {
    { 0, 1, &kCVImageBufferColorPrimaries_ITU_R_709_2 },
    { 0, 5, &kCVImageBufferColorPrimaries_EBU_3213 },
    { 0, 6, &kCVImageBufferColorPrimaries_SMPTE_C },
    { 0, 9, &kCVImageBufferColorPrimaries_ITU_R_2020 },
    { 0, 11, &kCVImageBufferColorPrimaries_DCI_P3 },
    { 0, 12, &kCVImageBufferColorPrimaries_P3_D65 },
    { 1, 1, &kCVImageBufferTransferFunction_ITU_R_709_2 },
    { 1, 7, &kCVImageBufferTransferFunction_SMPTE_240M_1995 },
    { 1, 8, &kCVImageBufferTransferFunction_Linear },
    { 1, 13, &kCVImageBufferTransferFunction_sRGB },
    { 1, 14, &kCVImageBufferTransferFunction_ITU_R_2020 },
    { 1, 16, &kCVImageBufferTransferFunction_SMPTE_ST_2084_PQ },
    { 1, 17, &kCVImageBufferTransferFunction_SMPTE_ST_428_1 },
    { 1, 18, &kCVImageBufferTransferFunction_ITU_R_2100_HLG },
    { 2, 1, &kCVImageBufferYCbCrMatrix_ITU_R_709_2 },
    { 2, 6, &kCVImageBufferYCbCrMatrix_ITU_R_601_4 },
    { 2, 7, &kCVImageBufferYCbCrMatrix_SMPTE_240M_1995 },
    { 2, 9, &kCVImageBufferYCbCrMatrix_ITU_R_2020 },
};

static int colour_code(int kind, CFTypeRef v) {
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) return 0;
    for (size_t i = 0; i < sizeof(k_colour_map) / sizeof(k_colour_map[0]); i++) {
        if (k_colour_map[i].kind == kind && CFEqual(v, *k_colour_map[i].str)) return k_colour_map[i].code;
    }
    return 0;
}

static CFStringRef colour_str(int kind, int code) {
    for (size_t i = 0; i < sizeof(k_colour_map) / sizeof(k_colour_map[0]); i++) {
        if (k_colour_map[i].kind == kind && k_colour_map[i].code == code) return *k_colour_map[i].str;
    }
    return NULL;
}

static int num_val(CFTypeRef v, int dflt) {
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return dflt;
    double d = 0.0;
    CFNumberGetValue(v, kCFNumberDoubleType, &d);
    return (int)d;
}

static CFArrayRef supported_profiles(bool is_hevc) {
    static CFArrayRef lists[2];
    static dispatch_once_t d_once;
    dispatch_once(&d_once, ^{
        CFMutableArrayRef h = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        CFMutableArrayRef v = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        static const char *pnames[] = { "Baseline", "Main", "High" };
        static const char *levs[] = { "1_3", "3_0", "3_1", "3_2", "4_0", "4_1", "4_2", "5_0", "5_1", "5_2", "AutoLevel" };
        for (int i = 0; i < 3; i++) {
            for (int j = 0; j < 11; j++) {
                CFStringRef x = CFStringCreateWithFormat(NULL, NULL, CFSTR("H264_%s_%s"), pnames[i], levs[j]);
                CFArrayAppendValue(h, x);
                CFRelease(x);
            }
        }
        CFArrayAppendValue(h, CFSTR("H264_ConstrainedBaseline_AutoLevel"));
        CFArrayAppendValue(h, CFSTR("H264_ConstrainedHigh_AutoLevel"));
        CFArrayAppendValue(v, kVTProfileLevel_HEVC_Main_AutoLevel);
        CFArrayAppendValue(v, kVTProfileLevel_HEVC_Main10_AutoLevel);
        lists[0] = h;
        lists[1] = v;
    });
    return lists[is_hevc ? 1 : 0];
}

static bool profile_allowed(bool is_hevc, CFTypeRef v) {
    CFArrayRef list = supported_profiles(is_hevc);
    return v && CFGetTypeID(v) == CFStringGetTypeID() &&
           CFArrayContainsValue(list, CFRangeMake(0, CFArrayGetCount(list)), v);
}

static CFDictionaryRef make_prop_desc(CFStringRef type, CFStringRef rw) {
    const void *k[2] = { kVTPropertyTypeKey, kVTPropertyReadWriteStatusKey };
    const void *v[2] = { type, rw };
    return CFDictionaryCreate(NULL, k, v, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static CFDictionaryRef supported_props_dict(void) {
    static CFDictionaryRef dict = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionaryRef num = make_prop_desc(kVTPropertyType_Number, kVTPropertyReadWriteStatus_ReadWrite);
        CFDictionaryRef bol = make_prop_desc(kVTPropertyType_Boolean, kVTPropertyReadWriteStatus_ReadWrite);
        CFDictionaryRef enm = make_prop_desc(kVTPropertyType_Enumeration, kVTPropertyReadWriteStatus_ReadWrite);
        CFDictionaryRef num_ro = make_prop_desc(kVTPropertyType_Number, kVTPropertyReadWriteStatus_ReadOnly);
        CFDictionaryRef bol_ro = make_prop_desc(kVTPropertyType_Boolean, kVTPropertyReadWriteStatus_ReadOnly);

        CFDictionarySetValue(d, kVTCompressionPropertyKey_AverageBitRate, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_ConstantBitRate, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_DataRateLimits, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_MaxKeyFrameInterval, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_ExpectedFrameRate, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_BaseLayerFrameRate, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_Quality, num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_RealTime, bol);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_AllowFrameReordering, bol);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_ProfileLevel, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_H264EntropyMode, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, bol);
        CFDictionarySetValue(d, CFSTR("EnableLowLatencyRateControl"), bol);
        CFDictionarySetValue(d, CFSTR("MaxFrameDelayCount"), num);
        CFDictionarySetValue(d, CFSTR("ReferenceBufferCount"), num);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_ColorPrimaries, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_TransferFunction, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_YCbCrMatrix, enm);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_NumberOfPendingFrames, num_ro);
        CFDictionarySetValue(d, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder, bol_ro);
        CFDictionarySetValue(d, CFSTR("UsingMetalRegistryID"), num_ro);

        CFRelease(num); CFRelease(bol); CFRelease(enm); CFRelease(num_ro); CFRelease(bol_ro);
        dict = d;
    });
    return dict;
}

static OSStatus update_pixel_attrs(XeEncInstance *inst) {
    if (!inst->session) return noErr;
    int fmts[4];
    int nf = 0;
    if (inst->is_10bit) {
        fmts[nf++] = kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
        fmts[nf++] = kCVPixelFormatType_420YpCbCr10BiPlanarFullRange;
    } else {
        fmts[nf++] = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
        fmts[nf++] = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
        fmts[nf++] = kCVPixelFormatType_32BGRA;
    }
    CFNumberRef nums[4];
    for (int i = 0; i < nf; i++) nums[i] = CFNumberCreate(NULL, kCFNumberIntType, &fmts[i]);
    CFArrayRef arr = CFArrayCreate(NULL, (const void **)nums, nf, &kCFTypeArrayCallBacks);
    CFNumberRef w = CFNumberCreate(NULL, kCFNumberIntType, &inst->width);
    CFNumberRef h = CFNumberCreate(NULL, kCFNumberIntType, &inst->height);
    CFDictionaryRef ios = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *k[4] = { kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey };
    const void *v[4] = { arr, w, h, ios };
    CFDictionaryRef attrs = CFDictionaryCreate(NULL, k, v, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    OSStatus st = g_spi.VTEncoderSessionSetPixelBufferAttributes(inst->session, attrs);
    CFRelease(attrs); CFRelease(ios); CFRelease(w); CFRelease(h); CFRelease(arr);
    for (int i = 0; i < nf; i++) CFRelease(nums[i]);
    return st;
}

/* ==================== Annex-B -> AVCC/HVCC Emit ==================== */

static void emit_encoded_packet(XeEncInstance *inst, VTEncoderFrameRef frame_ref, CMTime pts, CMTime dur,
                                bool is_idr, const uint8_t *annexb, size_t len, OSStatus err) {
    if (err != noErr || !annexb || len == 0) {
        g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, err ? err : kVTVideoEncoderMalfunctionErr, 0, NULL);
        return;
    }

    size_t cap = len + (len / 3) + 8;
    if (cap < len) {
        g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, kVTAllocationFailedErr, 0, NULL);
        return;
    }
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, kVTAllocationFailedErr, 0, NULL);
        return;
    }

    /* Convert 3- or 4-byte Annex-B start codes to 4-byte big-endian AVCC/HVCC NAL lengths */
    size_t out_len = 0;
    for (size_t pos = 0; pos < len; ) {
        size_t sc = 0;
        if (pos + 4 <= len && annexb[pos] == 0 && annexb[pos+1] == 0 && annexb[pos+2] == 0 && annexb[pos+3] == 1) sc = 4;
        else if (pos + 3 <= len && annexb[pos] == 0 && annexb[pos+1] == 0 && annexb[pos+2] == 1) sc = 3;
        else { pos++; continue; }
        pos += sc;
        size_t next = pos;
        while (next + 3 <= len &&
               !(annexb[next] == 0 && annexb[next+1] == 0 &&
                 (annexb[next+2] == 1 || (next + 4 <= len && annexb[next+2] == 0 && annexb[next+3] == 1)))) {
            next++;
        }
        if (next + 3 > len) next = len;
        uint32_t nsz = (uint32_t)(next - pos);
        if (nsz > 0) {
            if (out_len > cap || 4 + nsz > cap - out_len) {
                free(buf);
                g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
                return;
            }
            buf[out_len + 0] = (uint8_t)(nsz >> 24);
            buf[out_len + 1] = (uint8_t)(nsz >> 16);
            buf[out_len + 2] = (uint8_t)(nsz >> 8);
            buf[out_len + 3] = (uint8_t)nsz;
            memcpy(buf + out_len + 4, annexb + pos, nsz);
            out_len += 4 + nsz;
        }
        pos = next;
    }

    if (out_len == 0) {
        free(buf);
        g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
        return;
    }

    CMBlockBufferRef bb = NULL;
    CMSampleBufferRef sb = NULL;
    OSStatus st = CMBlockBufferCreateWithMemoryBlock(NULL, buf, out_len, kCFAllocatorMalloc, NULL, 0, out_len, 0, &bb);
    if (st != noErr) free(buf);

    CMSampleTimingInfo ti = { .duration = dur, .presentationTimeStamp = pts, .decodeTimeStamp = pts };
    if (st == noErr) st = CMSampleBufferCreateReady(NULL, bb, inst->fmt, 1, 1, &ti, 1, &out_len, &sb);
    if (st == noErr && sb) {
        CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, true);
        if (att && CFArrayGetCount(att) > 0) {
            CFMutableDictionaryRef a = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(att, 0);
            if (is_idr) {
                CFDictionaryRemoveValue(a, kCMSampleAttachmentKey_NotSync);
                if (inst->is_hevc && out_len >= 5) {
                    int ntype = ((uint8_t)buf[4] >> 1) & 0x3f;
                    CFNumberRef nt = CFNumberCreate(NULL, kCFNumberIntType, &ntype);
                    if (nt) {
                        CFDictionarySetValue(a, CFSTR("HEVCSyncSampleNALUnitType"), nt);
                        CFRelease(nt);
                    }
                }
            } else {
                CFDictionarySetValue(a, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
            }
            CFDictionarySetValue(a, kCMSampleAttachmentKey_DependsOnOthers, is_idr ? kCFBooleanFalse : kCFBooleanTrue);
        }
    }
    g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, st, 0, (st == noErr) ? sb : NULL);
    if (sb) CFRelease(sb);
    if (bb) CFRelease(bb);
}

/* ==================== Lazy Open & Worker Thread ==================== */

static OSStatus open_vk_locked(XeEncInstance *inst, CVImageBufferRef first_pb) {
    if (inst->opened) return noErr;
    OSType pfmt = CVPixelBufferGetPixelFormatType(first_pb);
    if (pfmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange ||
        pfmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange) {
        inst->full_range = true;
    }
    if (!inst->colour[0] || !inst->colour[1] || !inst->colour[2]) {
        CFTypeRef cp = CVBufferCopyAttachment(first_pb, kCVImageBufferColorPrimariesKey, NULL);
        CFTypeRef tf = CVBufferCopyAttachment(first_pb, kCVImageBufferTransferFunctionKey, NULL);
        CFTypeRef ym = CVBufferCopyAttachment(first_pb, kCVImageBufferYCbCrMatrixKey, NULL);
        if (!inst->colour[0] && cp) inst->colour[0] = colour_code(0, cp);
        if (!inst->colour[1] && tf) inst->colour[1] = colour_code(1, tf);
        if (!inst->colour[2] && ym) inst->colour[2] = colour_code(2, ym);
        if (cp) CFRelease(cp);
        if (tf) CFRelease(tf);
        if (ym) CFRelease(ym);
    }

    XeEncVkConfig cfg = {
        .is_hevc = inst->is_hevc,
        .is_10bit = inst->is_10bit,
        .width = inst->width,
        .height = inst->height,
        .fps = inst->fps > 0 ? inst->fps : 30,
        .bitrate = inst->bitrate,
        .max_bitrate = inst->max_bitrate,
        .cbr = inst->cbr,
        .qp = inst->qp > 0 ? inst->qp : 24,
        .idr_period = inst->max_key_interval,
        .h264_profile = inst->h264_profile ? inst->h264_profile : 100,
        .h264_cabac = (inst->entropy != 0),
        .real_time = inst->real_time,
        .full_range = inst->full_range,
        .colour = { inst->colour[0], inst->colour[1], inst->colour[2] },
    };

    uint8_t hdr[512] = {0};
    size_t hdr_sz = 0;
    inst->vk = xeenc_vk_session_create(&cfg, hdr, sizeof(hdr), &hdr_sz);
    if (!inst->vk || hdr_sz == 0) return kVTVideoEncoderMalfunctionErr;

    const uint8_t *ps[3] = {0};
    size_t pl[3] = {0};
    int cnt = 0, want = inst->is_hevc ? 3 : 2;
    for (size_t i = 0; i + 4 <= hdr_sz && cnt < want; i++) {
        if (!hdr[i] && !hdr[i+1] && !hdr[i+2] && hdr[i+3] == 1) {
            ps[cnt++] = hdr + i + 4;
            i += 3;
        }
    }
    for (int k = 0; k < cnt; k++) {
        pl[k] = (size_t)((k + 1 < cnt ? ps[k + 1] - 4 : hdr + hdr_sz) - ps[k]);
    }
    if (cnt != want) return kVTVideoEncoderMalfunctionErr;

    OSStatus st = inst->is_hevc
        ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, ps, pl, 4, NULL, &inst->fmt)
        : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, ps, pl, 4, &inst->fmt);
    if (st != noErr || !inst->fmt) return kVTVideoEncoderMalfunctionErr;

    inst->opened = true;
    return noErr;
}

static void *encode_worker(void *arg) {
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    XeEncInstance *inst = (XeEncInstance *)arg;
    pthread_mutex_lock(&inst->lock);
    for (;;) {
        while (inst->qh == inst->qt && !inst->stop) pthread_cond_wait(&inst->cv, &inst->lock);
        if (inst->qh == inst->qt) break;

        XeQueuedFrame qf = inst->q[inst->qh % inst->qcap];
        inst->qh++;
        inst->inflight++;

        OSStatus open_st = open_vk_locked(inst, qf.img);
        if (open_st == noErr) {
            xeenc_vk_update_rc(inst->vk, inst->bitrate, inst->max_bitrate, inst->cbr, inst->qp, inst->fps);
        }
        XeEncVkSession *vk = inst->vk;
        pthread_mutex_unlock(&inst->lock);

        bool is_idr = false;
        const uint8_t *bs = NULL;
        size_t bs_sz = 0;
        bool ok = (open_st == noErr && vk) ? xeenc_vk_encode_frame(vk, qf.img, qf.force_idr, &is_idr, &bs, &bs_sz) : false;

        emit_encoded_packet(inst, qf.frame_ref, qf.pts, qf.dur, is_idr, bs, bs_sz, ok ? noErr : kVTVideoEncoderMalfunctionErr);
        IOSurfaceRef surf = CVPixelBufferGetIOSurface(qf.img);
        if (surf) IOSurfaceDecrementUseCount(surf);
        CVPixelBufferRelease(qf.img);

        pthread_mutex_lock(&inst->lock);
        inst->inflight--;
        if (!ok) inst->failed = true;
        pthread_cond_broadcast(&inst->cv);
    }
    pthread_mutex_unlock(&inst->lock);
    return NULL;
}

/* ==================== CMBaseObject + EncoderClass Callbacks ==================== */

static Boolean xe_base_equal(CMBaseObjectRef a, CMBaseObjectRef b) { return a == b; }

static OSStatus xe_base_invalidate(CMBaseObjectRef obj) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    if (!slot || !*slot) return noErr;
    XeEncInstance *inst = *slot;
    pthread_mutex_lock(&inst->lock);
    if (inst->thread_on) {
        while (inst->qh != inst->qt || inst->inflight > 0) pthread_cond_wait(&inst->cv, &inst->lock);
        inst->stop = true;
        pthread_cond_broadcast(&inst->cv);
        pthread_mutex_unlock(&inst->lock);
        pthread_join(inst->thread, NULL);
        pthread_mutex_lock(&inst->lock);
        inst->thread_on = false;
    }
    while (inst->qh != inst->qt) {
        XeQueuedFrame qf = inst->q[inst->qh % inst->qcap];
        inst->qh++;
        IOSurfaceRef surf = CVPixelBufferGetIOSurface(qf.img);
        if (surf) IOSurfaceDecrementUseCount(surf);
        CVPixelBufferRelease(qf.img);
    }
    if (inst->vk) { xeenc_vk_session_destroy(inst->vk); inst->vk = NULL; }
    if (inst->fmt) { CFRelease(inst->fmt); inst->fmt = NULL; }
    inst->opened = false;
    pthread_mutex_unlock(&inst->lock);
    return noErr;
}

static void xe_base_finalize(CMBaseObjectRef obj) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    if (slot && *slot) {
        xe_base_invalidate(obj);
        XeEncInstance *inst = *slot;
        free(inst->q);
        pthread_mutex_destroy(&inst->lock);
        pthread_cond_destroy(&inst->cv);
        free(inst);
        *slot = NULL;
    }
}

static CFStringRef xe_base_debug_desc(CMBaseObjectRef obj) {
    (void)obj;
    return CFRetain(CFSTR("XeEncVT Intel Xe VDEnc Hardware Video Encoder"));
}

static uint64_t xe_enc_nmx_registry_id(void);

static OSStatus xe_base_copy_prop(CMBaseObjectRef obj, CFStringRef key, CFAllocatorRef alloc, void *out_val) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    if (!slot || !*slot || !key || !out_val) return -12780;
    XeEncInstance *inst = *slot;

    pthread_mutex_lock(&inst->lock);
    CFTypeRef v = NULL;
    if (CFEqual(key, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder)) {
        v = CFRetain(kCFBooleanTrue);
    } else if (CFEqual(key, CFSTR("UsingMetalRegistryID"))) {
        uint64_t rid = xe_enc_nmx_registry_id();
        if (rid) v = CFNumberCreate(alloc, kCFNumberSInt64Type, &rid);
    } else if (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {
        int n = inst->bitrate; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ConstantBitRate)) {
        int n = inst->cbr ? inst->bitrate : 0; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {
        int n = inst->max_key_interval; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate) ||
               CFEqual(key, kVTCompressionPropertyKey_BaseLayerFrameRate)) {
        int n = inst->fps; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_RealTime)) {
        v = CFRetain(inst->real_time ? kCFBooleanTrue : kCFBooleanFalse);
    } else if (CFEqual(key, kVTCompressionPropertyKey_AllowFrameReordering)) {
        v = CFRetain(kCFBooleanFalse);
    } else if (CFEqual(key, CFSTR("EnableLowLatencyRateControl"))) {
        v = CFRetain(kCFBooleanTrue);
    } else if (CFEqual(key, CFSTR("MaxFrameDelayCount"))) {
        int n = inst->real_time ? 0 : 1; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, CFSTR("ReferenceBufferCount"))) {
        int n = 1; v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ProfileLevel)) {
        if (inst->is_hevc) v = CFRetain(inst->is_10bit ? kVTProfileLevel_HEVC_Main10_AutoLevel : kVTProfileLevel_HEVC_Main_AutoLevel);
        else v = CFRetain(inst->h264_profile == 66 ? kVTProfileLevel_H264_Baseline_AutoLevel :
                          inst->h264_profile == 77 ? kVTProfileLevel_H264_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel);
    } else if (CFEqual(key, kVTCompressionPropertyKey_H264EntropyMode) && !inst->is_hevc) {
        v = CFRetain((inst->h264_profile == 66 || inst->entropy == 0) ? kVTH264EntropyMode_CAVLC : kVTH264EntropyMode_CABAC);
    } else if (CFEqual(key, kVTCompressionPropertyKey_NumberOfPendingFrames)) {
        int n = (int)((inst->qt - inst->qh) + inst->inflight);
        v = CFNumberCreate(alloc, kCFNumberIntType, &n);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ColorPrimaries) && colour_str(0, inst->colour[0])) {
        v = CFRetain(colour_str(0, inst->colour[0]));
    } else if (CFEqual(key, kVTCompressionPropertyKey_TransferFunction) && colour_str(1, inst->colour[1])) {
        v = CFRetain(colour_str(1, inst->colour[1]));
    } else if (CFEqual(key, kVTCompressionPropertyKey_YCbCrMatrix) && colour_str(2, inst->colour[2])) {
        v = CFRetain(colour_str(2, inst->colour[2]));
    }
    pthread_mutex_unlock(&inst->lock);

    if (!v) return -12784;
    *(CFTypeRef *)out_val = v;
    return noErr;
}

static OSStatus xe_base_set_prop(CMBaseObjectRef obj, CFStringRef key, CFTypeRef val) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    if (!slot || !*slot || !key) return -12780;
    XeEncInstance *inst = *slot;
    OSStatus st = noErr;
    bool need_pix = false;

    pthread_mutex_lock(&inst->lock);
    if (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {
        inst->bitrate = num_val(val, 0);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ConstantBitRate)) {
        inst->bitrate = num_val(val, 0);
        inst->cbr = (inst->bitrate > 0);
    } else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {
        inst->max_key_interval = num_val(val, 0);
    } else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration)) {
        int d = num_val(val, 0);
        if (!inst->max_key_interval && d > 0) inst->max_key_interval = d * (inst->fps ? inst->fps : 30);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate) ||
               CFEqual(key, kVTCompressionPropertyKey_BaseLayerFrameRate)) {
        int fps = num_val(val, 30);
        if (fps > 0) inst->fps = fps;
    } else if (CFEqual(key, kVTCompressionPropertyKey_Quality)) {
        if (val && CFGetTypeID(val) == CFNumberGetTypeID()) {
            double q = 0.5;
            CFNumberGetValue(val, kCFNumberDoubleType, &q);
            if (q < 0.0) q = 0.0; if (q > 1.0) q = 1.0;
            inst->qp = (int32_t)(42.0 - q * 24.0);
        }
    } else if (CFEqual(key, kVTCompressionPropertyKey_RealTime)) {
        inst->real_time = val && CFGetTypeID(val) == CFBooleanGetTypeID() && CFBooleanGetValue(val);
    } else if (CFEqual(key, kVTCompressionPropertyKey_AllowFrameReordering) ||
               CFEqual(key, CFSTR("EnableLowLatencyRateControl")) ||
               CFEqual(key, CFSTR("MaxFrameDelayCount")) ||
               CFEqual(key, CFSTR("ReferenceBufferCount"))) {
        /* P-only / IP low-latency pipeline (1 ref frame, depth 1) */
    } else if (CFEqual(key, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality)) {
        inst->speed_over_quality = val && CFGetTypeID(val) == CFBooleanGetTypeID() && CFBooleanGetValue(val);
    } else if (CFEqual(key, kVTCompressionPropertyKey_ProfileLevel)) {
        if (!profile_allowed(inst->is_hevc, val)) {
            st = kVTPropertyNotSupportedErr;
        } else if (inst->is_hevc) {
            bool want10 = CFEqual(val, kVTProfileLevel_HEVC_Main10_AutoLevel);
            if (want10 != inst->is_10bit) { inst->is_10bit = want10; need_pix = true; }
        } else {
            char buf[64] = {0};
            CFStringGetCString(val, buf, sizeof(buf), kCFStringEncodingUTF8);
            if (strstr(buf, "Baseline")) inst->h264_profile = 66;
            else if (strstr(buf, "Main")) inst->h264_profile = 77;
            else inst->h264_profile = 100;
        }
    } else if (CFEqual(key, kVTCompressionPropertyKey_H264EntropyMode) && !inst->is_hevc) {
        if (val && CFGetTypeID(val) == CFStringGetTypeID()) {
            inst->entropy = CFEqual(val, kVTH264EntropyMode_CAVLC) ? 0 : 1;
        }
    } else if (CFEqual(key, kVTCompressionPropertyKey_DataRateLimits)) {
        if (val && CFGetTypeID(val) == CFArrayGetTypeID() && CFArrayGetCount(val) >= 2) {
            int bytes = num_val(CFArrayGetValueAtIndex(val, 0), 0);
            double sec = 1.0;
            CFTypeRef sv = CFArrayGetValueAtIndex(val, 1);
            if (sv && CFGetTypeID(sv) == CFNumberGetTypeID()) CFNumberGetValue(sv, kCFNumberDoubleType, &sec);
            if (bytes > 0 && sec > 0.0) {
                double bps = (double)bytes * 8.0 / sec;
                inst->max_bitrate = (bps > 2e8) ? 200000000 : (int32_t)bps;
            }
        }
    } else if (CFEqual(key, kVTCompressionPropertyKey_ColorPrimaries)) {
        inst->colour[0] = colour_code(0, val);
    } else if (CFEqual(key, kVTCompressionPropertyKey_TransferFunction)) {
        inst->colour[1] = colour_code(1, val);
    } else if (CFEqual(key, kVTCompressionPropertyKey_YCbCrMatrix)) {
        inst->colour[2] = colour_code(2, val);
    } else {
        st = kVTPropertyNotSupportedErr;
    }
    if (need_pix && inst->session) update_pixel_attrs(inst);
    pthread_mutex_unlock(&inst->lock);
    return st;
}

static OSStatus xe_base_barrier(CMBaseObjectRef obj) { (void)obj; return noErr; }

static OSStatus xe_enc_start_session(VTVideoEncoderRef enc, VTEncoderSessionRef sess, CMVideoDimensions dims) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(enc);
    if (!slot || !*slot || !sess || dims.width <= 0 || dims.height <= 0) return -12780;
    if (!xeenc_vk_global_init()) return kVTVideoEncoderNotAvailableNowErr;
    if (dims.width > 4096 || dims.height > 4096) return kVTVideoEncoderNotAvailableNowErr;

    XeEncInstance *inst = *slot;
    pthread_mutex_lock(&inst->lock);
    inst->session = sess;
    inst->width = dims.width;
    inst->height = dims.height;
    OSStatus st = update_pixel_attrs(inst);
    if (st == noErr && !inst->thread_on) {
        inst->stop = false;
        inst->thread_on = (pthread_create(&inst->thread, NULL, encode_worker, inst) == 0);
        if (!inst->thread_on) st = kVTVideoEncoderMalfunctionErr;
    }
    pthread_mutex_unlock(&inst->lock);
    return st;
}

static OSStatus xe_enc_encode_frame(VTVideoEncoderRef enc, VTEncoderFrameRef frame_ref, CVImageBufferRef img,
                                    CMTime pts, CMTime dur, CFDictionaryRef props, VTEncodeInfoFlags *info_out) {
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(enc);
    if (!slot || !*slot || !img) return -12780;
    XeEncInstance *inst = *slot;

    bool force_idr = false;
    if (props) {
        CFTypeRef k = CFDictionaryGetValue(props, kVTEncodeFrameOptionKey_ForceKeyFrame);
        if (k) {
            if (CFGetTypeID(k) == CFBooleanGetTypeID()) {
                force_idr = CFBooleanGetValue((CFBooleanRef)k);
            } else if (CFGetTypeID(k) == CFNumberGetTypeID()) {
                int v = 0;
                CFNumberGetValue((CFNumberRef)k, kCFNumberIntType, &v);
                force_idr = (v != 0);
            }
        }
    }

    pthread_mutex_lock(&inst->lock);
    if (inst->failed || !inst->thread_on) {
        pthread_mutex_unlock(&inst->lock);
        g_spi.VTEncoderSessionEmitEncodedFrame(inst->session, frame_ref, kVTVideoEncoderMalfunctionErr, 0, NULL);
        return kVTVideoEncoderMalfunctionErr;
    }
    if ((inst->qt - inst->qh) >= inst->qcap) {
        uint32_t ncap = inst->qcap * 2U;
        XeQueuedFrame *nq = (XeQueuedFrame *)calloc(ncap, sizeof(XeQueuedFrame));
        if (!nq) { pthread_mutex_unlock(&inst->lock); return kVTAllocationFailedErr; }
        for (uint32_t i = inst->qh; i < inst->qt; i++) nq[i % ncap] = inst->q[i % inst->qcap];
        free(inst->q);
        inst->q = nq;
        inst->qcap = ncap;
    }
    CVPixelBufferRetain(img);
    IOSurfaceRef surf = CVPixelBufferGetIOSurface(img);
    if (surf) IOSurfaceIncrementUseCount(surf);
    inst->q[inst->qt % inst->qcap] = (XeQueuedFrame){
        .frame_ref = frame_ref, .img = img, .pts = pts, .dur = dur, .force_idr = force_idr,
    };
    uint32_t ticket = ++inst->qt;
    pthread_cond_broadcast(&inst->cv);

    if (inst->real_time) {
        if (getenv("XEENC_SYNC")) {
            while (inst->qh < ticket && inst->thread_on) pthread_cond_wait(&inst->cv, &inst->lock);
            while (inst->inflight > 0 && inst->thread_on) pthread_cond_wait(&inst->cv, &inst->lock);
        } else {
            /* Keep capture queue shallow (max 1 queued + 1 in-flight) without blocking caller on frame N */
            while ((inst->qt - inst->qh) > 1 && inst->thread_on) pthread_cond_wait(&inst->cv, &inst->lock);
        }
    }
    bool sync = inst->real_time && getenv("XEENC_SYNC");
    pthread_mutex_unlock(&inst->lock);

    if (info_out) *info_out = sync ? 0 : kVTEncodeInfo_Asynchronous;
    return noErr;
}

static OSStatus xe_enc_complete_frames(VTVideoEncoderRef enc, CMTime until) {
    (void)until;
    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(enc);
    if (!slot || !*slot) return noErr;
    XeEncInstance *inst = *slot;
    pthread_mutex_lock(&inst->lock);
    while ((inst->qh != inst->qt || inst->inflight > 0) && inst->thread_on) {
        pthread_cond_wait(&inst->cv, &inst->lock);
    }
    pthread_mutex_unlock(&inst->lock);
    return noErr;
}

static OSStatus xe_enc_copy_supported(VTVideoEncoderRef enc, CFDictionaryRef *out_dict) {
    (void)enc;
    if (!out_dict) return -12780;
    *out_dict = CFRetain(supported_props_dict());
    return noErr;
}

static const XeEncCMBaseClass k_base_class = {
    .version = 1,
    .derivedStorageSize = sizeof(void *),
    .equal = xe_base_equal,
    .invalidate = xe_base_invalidate,
    .finalize = xe_base_finalize,
    .copyDebugDescription = xe_base_debug_desc,
    .copyProperty = xe_base_copy_prop,
    .setProperty = xe_base_set_prop,
    .notificationBarrier = xe_base_barrier,
    .protocolTable = NULL,
};

static const XeEncoderClass k_enc_class = {
    .version = 1,
    .startSession = xe_enc_start_session,
    .encodeFrame = xe_enc_encode_frame,
    .completeFrames = xe_enc_complete_frames,
    .copySupportedPropertyDictionary = xe_enc_copy_supported,
};

static const XeEncoderVTable k_vtable = {
    .base = { .reserved = NULL, .baseClass = &k_base_class },
    .encoderClass = &k_enc_class,
};

/* ==================== Public Exported Factory & Registration ==================== */

OSStatus XeEncVT_CreateInstance(FourCharCode codec, CFAllocatorRef alloc, void **out_encoder) {
    pthread_once(&g_spi_once, init_spi_once);
    if (!g_spi_ok || !out_encoder) return kVTVideoEncoderNotAvailableNowErr;
    if (codec != kCMVideoCodecType_H264 && codec != kCMVideoCodecType_HEVC) return kVTCouldNotFindVideoEncoderErr;
    if (!xeenc_vk_global_init()) return kVTVideoEncoderNotAvailableNowErr;

    CMBaseObjectRef obj = NULL;
    OSStatus st = g_spi.CMDerivedObjectCreate(alloc, &k_vtable, g_spi.VTVideoEncoderGetClassID(), &obj);
    if (st != noErr || !obj) return st ? st : kVTAllocationFailedErr;

    XeEncInstance *inst = (XeEncInstance *)calloc(1, sizeof(*inst));
    if (!inst) { CFRelease(obj); return kVTAllocationFailedErr; }
    pthread_mutex_init(&inst->lock, NULL);
    pthread_cond_init(&inst->cv, NULL);
    inst->qcap = 16;
    inst->q = (XeQueuedFrame *)calloc(inst->qcap, sizeof(XeQueuedFrame));
    if (!inst->q) {
        pthread_mutex_destroy(&inst->lock);
        pthread_cond_destroy(&inst->cv);
        free(inst);
        CFRelease(obj);
        return kVTAllocationFailedErr;
    }
    inst->is_hevc = (codec == kCMVideoCodecType_HEVC);
    inst->fps = 30;
    inst->qp = 24;
    inst->h264_profile = 100;
    inst->entropy = -1;

    XeEncInstance **slot = (XeEncInstance **)g_spi.CMBaseObjectGetDerivedStorage(obj);
    *slot = inst;
    *out_encoder = obj;
    return noErr;
}

static uint64_t xe_enc_nmx_registry_id(void) {
    static uint64_t cached = 0;
    if (!cached) {
        io_service_t nmx = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NMXAccel"));
        if (nmx) {
            IORegistryEntryGetRegistryEntryID(nmx, &cached);
            IOObjectRelease(nmx);
        }
    }
    return cached;
}

static OSStatus reg_one(FourCharCode codec, CFStringRef impl_id, CFStringRef impl_name, int rating) {
    CFNumberRef rat = CFNumberCreate(kCFAllocatorDefault, kCFNumberIntType, &rating);
    uint64_t rid = xe_enc_nmx_registry_id();
    CFNumberRef rid_num = rid ? CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &rid) : NULL;
    const void *sk[1] = { kVTCompressionPropertyKey_ProfileLevel };
    const void *sv[1] = { supported_profiles(codec == kCMVideoCodecType_HEVC) };
    CFDictionaryRef sel = CFDictionaryCreate(kCFAllocatorDefault, sk, sv, 1,
                                             &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *keys[6] = {
        CFSTR("CMClassImplementationID"),
        CFSTR("CMClassImplementationName"),
        CFSTR("VTRating"),
        CFSTR("VTIsHardwareAccelerated"),
        kVTVideoEncoderList_SupportedSelectionProperties,
        CFSTR("VTEncoderMetalRegistryID"),
    };
    const void *vals[6] = { impl_id, impl_name, rat, kCFBooleanTrue, sel, rid_num };
    CFIndex n = rid_num ? 6 : 5;
    CFDictionaryRef info = CFDictionaryCreate(kCFAllocatorDefault, keys, vals, n,
                                              &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    OSStatus st = g_spi.VTRegisterVideoEncoderWithInfo(codec, info, (void *)XeEncVT_CreateInstance);
    CFRelease(info);
    CFRelease(sel);
    if (rid_num) CFRelease(rid_num);
    CFRelease(rat);
    return st;
}

int32_t XeEncVT_Register(int rating) {
    pthread_once(&g_spi_once, init_spi_once);
    if (!g_spi_ok || !g_spi.VTRegisterVideoEncoderWithInfo) return -1;
    if (!xeenc_vk_global_init()) return -2;
    if (rating <= 0) rating = 1050;

    OSStatus st = noErr;
    st |= reg_one(kCMVideoCodecType_H264, CFSTR("com.wtl.videoencoder.xe.avc"), CFSTR("Intel Xe VDEnc H.264"), rating);
    st |= reg_one(kCMVideoCodecType_HEVC, CFSTR("com.wtl.videoencoder.xe.hevc"), CFSTR("Intel Xe VDEnc HEVC"), rating);
    return (int32_t)st;
}
