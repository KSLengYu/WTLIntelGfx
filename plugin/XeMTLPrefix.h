/*
 * Dual-bundle class and sysctl isolation header.
 * When compiled with -DXEMTL_BUNDLE=1, builds XeMTLDriver.bundle (Intel ANV only)
 * with zero Objective-C runtime class collisions against NVMTLDriver.bundle.
 */
#ifndef XEMTL_PREFIX_H
#define XEMTL_PREFIX_H

#ifdef XEMTL_BUNDLE

#define NVMTL_CLASS_PREFIX "XeMTL"
#define NVMTL_ACCELFB_SYSCTL "debug.xegfx_accelfb"
#define NVMTL_IOP_OK_SYSCTL "debug.xegfx_iop_ok"
#define NVMTL_BUNDLE_VENDOR 0x8086u

/* Categories & category methods on Apple classes */
#define NVMTLExternSPI XeMTLExternSPI
#define NVMTLSPI XeMTLSPI
#define NVMTLApps1 XeMTLApps1
#define nvmtlAppleTwinOf xemtlAppleTwinOf
#define nvmtlAppleTwinOfLocked xemtlAppleTwinOfLocked

/* All internal Objective-C classes */
#define NVMTLAccelerationStructure XeMTLAccelerationStructure
#define NVMTLAccelerationStructureCommandEncoder XeMTLAccelerationStructureCommandEncoder
#define NVMTLAirDigest XeMTLAirDigest
#define NVMTLArgument XeMTLArgument
#define NVMTLArgumentEncoder XeMTLArgumentEncoder
#define NVMTLBinaryArchive XeMTLBinaryArchive
#define NVMTLBlitCommandEncoder XeMTLBlitCommandEncoder
#define NVMTLBuffer XeMTLBuffer
#define NVMTLBufferArgument XeMTLBufferArgument
#define NVMTLCIBinding XeMTLCIBinding
#define NVMTLCIStitchBinding XeMTLCIStitchBinding
#define NVMTLCIStructType XeMTLCIStructType
#define NVMTLCommandBuffer XeMTLCommandBuffer
#define NVMTLCommandQueue XeMTLCommandQueue
#define NVMTLComputeCommandEncoder XeMTLComputeCommandEncoder
#define NVMTLComputePipelineReflection XeMTLComputePipelineReflection
#define NVMTLComputePipelineState XeMTLComputePipelineState
#define NVMTLComputeVariant XeMTLComputeVariant
#define NVMTLCounter XeMTLCounter
#define NVMTLCounterSampleBuffer XeMTLCounterSampleBuffer
#define NVMTLCounterSet XeMTLCounterSet
#define NVMTLDeferredPublication XeMTLDeferredPublication
#define NVMTLDeferredRenderCommandEncoder XeMTLDeferredRenderCommandEncoder
#define NVMTLDepthStencilState XeMTLDepthStencilState
#define NVMTLDevice XeMTLDevice
#define NVMTLDynamicLibrary XeMTLDynamicLibrary
#define NVMTLEmbeddedPlan XeMTLEmbeddedPlan
#define NVMTLEvent XeMTLEvent
#define NVMTLFence XeMTLFence
#define NVMTLForwardInstaller XeMTLForwardInstaller
#define NVMTLFunction XeMTLFunction
#define NVMTLFunctionConstantInit XeMTLFunctionConstantInit
#define NVMTLFunctionHandle XeMTLFunctionHandle
#define NVMTLGLBinding XeMTLGLBinding
#define NVMTLGLFunctionReflection XeMTLGLFunctionReflection
#define NVMTLGLPointerType XeMTLGLPointerType
#define NVMTLGLTexBinding XeMTLGLTexBinding
#define NVMTLHeap XeMTLHeap
#define NVMTLIndirectCommand XeMTLIndirectCommand
#define NVMTLIndirectCommandBuffer XeMTLIndirectCommandBuffer
#define NVMTLIntersectionFunctionTable XeMTLIntersectionFunctionTable
#define NVMTLLazyAirs XeMTLLazyAirs
#define NVMTLLibrary XeMTLLibrary
#define NVMTLMeshBinds XeMTLMeshBinds
#define NVMTLMeshInfo XeMTLMeshInfo
#define NVMTLParallelRenderCommandEncoder XeMTLParallelRenderCommandEncoder
#define NVMTLPendingSurfaceWrite XeMTLPendingSurfaceWrite
#define NVMTLPointerType XeMTLPointerType
#define NVMTLQueueReservation XeMTLQueueReservation
#define NVMTLRenderCommandEncoder XeMTLRenderCommandEncoder
#define NVMTLRenderPipelineReflection XeMTLRenderPipelineReflection
#define NVMTLRenderPipelineState XeMTLRenderPipelineState
#define NVMTLResSet XeMTLResSet
#define NVMTLResidencySet XeMTLResidencySet
#define NVMTLSamplerState XeMTLSamplerState
#define NVMTLSassKernel XeMTLSassKernel
#define NVMTLSharedEvent XeMTLSharedEvent
#define NVMTLStageInArgument XeMTLStageInArgument
#define NVMTLStructMember XeMTLStructMember
#define NVMTLStructType XeMTLStructType
#define NVMTLSubmissionPart XeMTLSubmissionPart
#define NVMTLSurfaceHolds XeMTLSurfaceHolds
#define NVMTLTexture XeMTLTexture
#define NVMTLTextureArgument XeMTLTextureArgument
#define NVMTLTextureReferenceType XeMTLTextureReferenceType
#define NVMTLType XeMTLType
#define NVMTLVertexAttribute XeMTLVertexAttribute
#define NVMTLVisibleFunctionTable XeMTLVisibleFunctionTable

#else /* !XEMTL_BUNDLE */

#define NVMTL_CLASS_PREFIX "NVMTL"
#define NVMTL_ACCELFB_SYSCTL "debug.nvaccelfb"
#define NVMTL_IOP_OK_SYSCTL "debug.nvaccel_iop_ok"
#define NVMTL_BUNDLE_VENDOR 0x10deu

#endif /* XEMTL_BUNDLE */

#endif /* XEMTL_PREFIX_H */
