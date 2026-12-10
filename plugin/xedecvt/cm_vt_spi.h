/*
 * VideoToolbox / CoreMedia BaseObject plugin SPI declarations.
 * Derived from public WebKit CMBaseObjectSPI contract.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEDECVT_CM_VT_SPI_H
#define XEDECVT_CM_VT_SPI_H

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueCMBaseClass  *CMBaseClassID;
typedef CMBaseObjectRef            VTVideoDecoderRef;
typedef void                      *VTVideoDecoderSession;
typedef void                      *VTVideoDecoderFrame;

#pragma pack(push, 4)
typedef struct {
    uint32_t version;
    size_t derivedStorageSize;
    Boolean (*equal)(CMBaseObjectRef, CMBaseObjectRef);
    OSStatus (*invalidate)(CMBaseObjectRef);
    void (*finalize)(CMBaseObjectRef);
    CFStringRef (*copyDebugDescription)(CMBaseObjectRef);
    OSStatus (*copyProperty)(CMBaseObjectRef, CFStringRef key, CFAllocatorRef alloc, void *outValue);
    OSStatus (*setProperty)(CMBaseObjectRef, CFStringRef key, CFTypeRef value);
    OSStatus (*notificationBarrier)(CMBaseObjectRef);
    const void *protocolTable;
} XeCMBaseClass;

typedef struct {
    uint32_t version;
    OSStatus (*startSession)(VTVideoDecoderRef, VTVideoDecoderSession, CMVideoFormatDescriptionRef);
    OSStatus (*decodeFrame)(VTVideoDecoderRef, VTVideoDecoderFrame, CMSampleBufferRef,
                            VTDecodeFrameFlags flags, VTDecodeInfoFlags *infoFlagsOut);
    OSStatus (*copySupportedPropertyDictionary)(VTVideoDecoderRef, CFDictionaryRef *outDict);
    OSStatus (*setProperties)(VTVideoDecoderRef, CFDictionaryRef props);
    OSStatus (*copySerializableProperties)(VTVideoDecoderRef, CFAllocatorRef alloc, CFDictionaryRef *outDict);
    Boolean  (*canAcceptFormatDescription)(VTVideoDecoderRef, CMFormatDescriptionRef desc);
    OSStatus (*finishDelayedFrames)(VTVideoDecoderRef);
    void    *reserved[3];
} XeDecoderClass;
#pragma pack(pop)

typedef struct {
    const void          *reserved;
    const XeCMBaseClass *baseClass;
} XeCMBaseVTable;

typedef struct {
    XeCMBaseVTable        base;
    const XeDecoderClass *decoderClass;
} XeDecoderVTable;

typedef struct {
    CMBaseClassID (*VTVideoDecoderGetClassID)(void);
    OSStatus (*CMDerivedObjectCreate)(CFAllocatorRef, const void *vtable, CMBaseClassID, CMBaseObjectRef *);
    void *   (*CMBaseObjectGetDerivedStorage)(CMBaseObjectRef);
    CVPixelBufferPoolRef (*VTDecoderSessionGetPixelBufferPool)(VTVideoDecoderSession);
    OSStatus (*VTDecoderSessionSetPixelBufferAttributes)(VTVideoDecoderSession, CFDictionaryRef);
    CFDictionaryRef (*VTDecoderSessionGetDestinationPixelBufferAttributes)(VTVideoDecoderSession);
    OSStatus (*VTDecoderSessionEmitDecodedFrame)(VTVideoDecoderSession, VTVideoDecoderFrame,
                                                 OSStatus, VTDecodeInfoFlags, CVImageBufferRef);
    OSStatus (*VTRegisterVideoDecoderWithInfo)(uint32_t codecType, CFDictionaryRef info, void *factory);
    void     (*VTRegisterSupplementalVideoDecoderIfAvailable)(uint32_t codecType);
} XeVTSPI;

bool xedec_load_vt_spi(XeVTSPI *spi);

#endif /* XEDECVT_CM_VT_SPI_H */
