/*
 * VideoToolbox / CoreMedia Encoder BaseObject plugin SPI declarations.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#ifndef XEENCVT_VT_SPI_H
#define XEENCVT_VT_SPI_H

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>
#include <stdint.h>
#include <stdbool.h>

typedef struct OpaqueCMBaseObject *CMBaseObjectRef;
typedef struct OpaqueCMBaseClass  *CMBaseClassID;
typedef CMBaseObjectRef            VTVideoEncoderRef;
typedef void                      *VTEncoderSessionRef;
typedef void                      *VTEncoderFrameRef;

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
} XeEncCMBaseClass;

typedef struct {
    uint32_t version;
    OSStatus (*startSession)(VTVideoEncoderRef, VTEncoderSessionRef, CMVideoDimensions);
    OSStatus (*encodeFrame)(VTVideoEncoderRef, VTEncoderFrameRef, CVImageBufferRef,
                            CMTime pts, CMTime dur, CFDictionaryRef frameProps,
                            VTEncodeInfoFlags *infoFlagsOut);
    OSStatus (*completeFrames)(VTVideoEncoderRef, CMTime completeUntilPTS);
    OSStatus (*copySupportedPropertyDictionary)(VTVideoEncoderRef, CFDictionaryRef *outDict);
    void    *reserved[8];
} XeEncoderClass;
#pragma pack(pop)

typedef struct {
    const void             *reserved;
    const XeEncCMBaseClass *baseClass;
} XeEncCMBaseVTable;

typedef struct {
    XeEncCMBaseVTable     base;
    const XeEncoderClass *encoderClass;
} XeEncoderVTable;

typedef struct {
    CMBaseClassID (*VTVideoEncoderGetClassID)(void);
    OSStatus (*CMDerivedObjectCreate)(CFAllocatorRef, const void *vtable, CMBaseClassID, CMBaseObjectRef *);
    void *   (*CMBaseObjectGetDerivedStorage)(CMBaseObjectRef);
    OSStatus (*VTEncoderSessionSetPixelBufferAttributes)(VTEncoderSessionRef, CFDictionaryRef);
    OSStatus (*VTEncoderSessionEmitEncodedFrame)(VTEncoderSessionRef, VTEncoderFrameRef,
                                                 OSStatus, VTEncodeInfoFlags, CMSampleBufferRef);
    OSStatus (*VTRegisterVideoEncoderWithInfo)(uint32_t codecType, CFDictionaryRef info, void *factory);
} XeEncVTSPI;

bool xeenc_load_vt_spi(XeEncVTSPI *spi);

#endif /* XEENCVT_VT_SPI_H */
