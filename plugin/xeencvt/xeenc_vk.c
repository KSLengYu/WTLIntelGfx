/*
 * Intel Xe Vulkan Video Encode backend.
 * Supports H.264 (Baseline/Main/High) & HEVC (Main 8-bit / Main10 10-bit) via ANV VDEnc.
 * Directly loads Intel Vulkan ICD (/Library/GPUBundles/nvmtl/libvulkan_intel.dylib) — never wakes NVIDIA dGPU.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xeenc_vk.h"

#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void xeenc_clflush_range(const void *ptr, size_t len) {
    if (!ptr || !len) return;
    const uint8_t *p = (const uint8_t *)((uintptr_t)ptr & ~(uintptr_t)63);
    const uint8_t *end = (const uint8_t *)ptr + len;
    while (p < end) {
        __asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
        p += 64;
    }
    __asm__ volatile("mfence" ::: "memory");
}

static struct {
    pthread_mutex_t init_lock;
    bool            inited;
    bool            failed;
    void           *icd;
    VkInstance      inst;
    VkPhysicalDevice pd;
    VkDevice        dev;
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t        qf_gfx;
    uint32_t        qf_vid;
    VkQueue         q_gfx;
    VkQueue         q_vid;
    pthread_mutex_t gfx_q_lock;
    pthread_mutex_t vid_q_lock;

    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr   gdpa;

    PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR      vkGetPhysicalDeviceVideoCapabilitiesKHR;
    PFN_vkGetPhysicalDeviceVideoFormatPropertiesKHR  vkGetPhysicalDeviceVideoFormatPropertiesKHR;
    PFN_vkCreateBuffer     vkCreateBuffer;
    PFN_vkDestroyBuffer    vkDestroyBuffer;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements;
    PFN_vkAllocateMemory   vkAllocateMemory;
    PFN_vkFreeMemory       vkFreeMemory;
    PFN_vkBindBufferMemory vkBindBufferMemory;
    PFN_vkMapMemory        vkMapMemory;
    PFN_vkUnmapMemory      vkUnmapMemory;
    PFN_vkCreateImage      vkCreateImage;
    PFN_vkDestroyImage     vkDestroyImage;
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements;
    PFN_vkBindImageMemory  vkBindImageMemory;
    PFN_vkCreateImageView  vkCreateImageView;
    PFN_vkDestroyImageView vkDestroyImageView;
    PFN_vkCreateCommandPool    vkCreateCommandPool;
    PFN_vkDestroyCommandPool   vkDestroyCommandPool;
    PFN_vkResetCommandPool     vkResetCommandPool;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers;
    PFN_vkBeginCommandBuffer   vkBeginCommandBuffer;
    PFN_vkEndCommandBuffer     vkEndCommandBuffer;
    PFN_vkCmdPipelineBarrier   vkCmdPipelineBarrier;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage;
    PFN_vkCreateFence      vkCreateFence;
    PFN_vkDestroyFence     vkDestroyFence;
    PFN_vkResetFences      vkResetFences;
    PFN_vkWaitForFences    vkWaitForFences;
    PFN_vkQueueSubmit      vkQueueSubmit;
    PFN_vkCreateQueryPool  vkCreateQueryPool;
    PFN_vkDestroyQueryPool vkDestroyQueryPool;
    PFN_vkGetQueryPoolResults vkGetQueryPoolResults;

    PFN_vkCreateVideoSessionKHR               vkCreateVideoSessionKHR;
    PFN_vkDestroyVideoSessionKHR              vkDestroyVideoSessionKHR;
    PFN_vkGetVideoSessionMemoryRequirementsKHR vkGetVideoSessionMemoryRequirementsKHR;
    PFN_vkBindVideoSessionMemoryKHR           vkBindVideoSessionMemoryKHR;
    PFN_vkCreateVideoSessionParametersKHR     vkCreateVideoSessionParametersKHR;
    PFN_vkDestroyVideoSessionParametersKHR    vkDestroyVideoSessionParametersKHR;
    PFN_vkGetEncodedVideoSessionParametersKHR vkGetEncodedVideoSessionParametersKHR;
    PFN_vkCmdBeginVideoCodingKHR              vkCmdBeginVideoCodingKHR;
    PFN_vkCmdControlVideoCodingKHR            vkCmdControlVideoCodingKHR;
    PFN_vkCmdEncodeVideoKHR                   vkCmdEncodeVideoKHR;
    PFN_vkCmdEndVideoCodingKHR                vkCmdEndVideoCodingKHR;
} g_vk = {
    .init_lock = PTHREAD_MUTEX_INITIALIZER,
    .gfx_q_lock = PTHREAD_MUTEX_INITIALIZER,
    .vid_q_lock = PTHREAD_MUTEX_INITIALIZER,
};

static uint32_t find_mem_type(uint32_t bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < g_vk.mp.memoryTypeCount; i++) {
        if ((bits & (1U << i)) && (g_vk.mp.memoryTypes[i].propertyFlags & req) == req) return i;
    }
    for (uint32_t i = 0; i < g_vk.mp.memoryTypeCount; i++) {
        if (bits & (1U << i)) return i;
    }
    return 0;
}

bool xeenc_vk_global_init(void) {
    pthread_mutex_lock(&g_vk.init_lock);
    if (g_vk.inited) { pthread_mutex_unlock(&g_vk.init_lock); return true; }
    if (g_vk.failed) { pthread_mutex_unlock(&g_vk.init_lock); return false; }

    /* Ensure ANV enables video encode if an older ICD was not yet rebuilt with Apple default */
    setenv("ANV_DEBUG", "video-encode", 0);

    const char *icd_path = getenv("XEENC_INTEL_ICD");
    if (!icd_path || !*icd_path) icd_path = "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib";
    g_vk.icd = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_vk.icd) { g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false; }

    g_vk.gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_vk.icd, "vk_icdGetInstanceProcAddr");
    if (!g_vk.gipa) { g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false; }

    PFN_vkCreateInstance create_inst = (PFN_vkCreateInstance)g_vk.gipa(NULL, "vkCreateInstance");
    if (!create_inst) { g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false; }

    VkApplicationInfo ai = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "XeEncVT",
        .applicationVersion = 1,
        .pEngineName = "XeEncVT",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_4,
    };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai };
    if (create_inst(&ici, NULL, &g_vk.inst) != VK_SUCCESS || !g_vk.inst) {
        g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false;
    }

#define GI(name) g_vk.name = (PFN_##name)g_vk.gipa(g_vk.inst, #name)
    PFN_vkEnumeratePhysicalDevices enum_pd = (PFN_vkEnumeratePhysicalDevices)g_vk.gipa(g_vk.inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties get_props = (PFN_vkGetPhysicalDeviceProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties get_mp = (PFN_vkGetPhysicalDeviceMemoryProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties get_qfp = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkCreateDevice create_dev = (PFN_vkCreateDevice)g_vk.gipa(g_vk.inst, "vkCreateDevice");
    GI(vkGetPhysicalDeviceVideoCapabilitiesKHR);
    GI(vkGetPhysicalDeviceVideoFormatPropertiesKHR);
    g_vk.gdpa = (PFN_vkGetDeviceProcAddr)g_vk.gipa(g_vk.inst, "vkGetDeviceProcAddr");

    uint32_t pd_cnt = 4;
    VkPhysicalDevice pds[4] = {0};
    if (!enum_pd || enum_pd(g_vk.inst, &pd_cnt, pds) != VK_SUCCESS || pd_cnt == 0) {
        g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false;
    }
    for (uint32_t i = 0; i < pd_cnt; i++) {
        VkPhysicalDeviceProperties props;
        get_props(pds[i], &props);
        if (props.vendorID == 0x8086) { g_vk.pd = pds[i]; break; }
    }
    if (!g_vk.pd) { g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false; }

    get_mp(g_vk.pd, &g_vk.mp);

    uint32_t qcnt = 0;
    get_qfp(g_vk.pd, &qcnt, NULL);
    if (qcnt > 16) qcnt = 16;
    VkQueueFamilyProperties qfp[16] = {0};
    get_qfp(g_vk.pd, &qcnt, qfp);

    g_vk.qf_gfx = UINT32_MAX;
    g_vk.qf_vid = UINT32_MAX;
    for (uint32_t i = 0; i < qcnt; i++) {
        if (g_vk.qf_gfx == UINT32_MAX && (qfp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) g_vk.qf_gfx = i;
        if (g_vk.qf_vid == UINT32_MAX && (qfp[i].queueFlags & VK_QUEUE_VIDEO_ENCODE_BIT_KHR)) g_vk.qf_vid = i;
    }
    if (g_vk.qf_gfx == UINT32_MAX || g_vk.qf_vid == UINT32_MAX) {
        g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false;
    }

    float prio = 1.0f;
    VkDeviceQueueCreateInfo dqci[2] = {
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qf_gfx, .queueCount = 1, .pQueuePriorities = &prio },
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qf_vid, .queueCount = 1, .pQueuePriorities = &prio },
    };
    const char *exts[] = {
        VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,
        VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME,
        VK_KHR_VIDEO_ENCODE_H264_EXTENSION_NAME,
        VK_KHR_VIDEO_ENCODE_H265_EXTENSION_NAME,
        VK_KHR_VIDEO_MAINTENANCE_1_EXTENSION_NAME,
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = (g_vk.qf_gfx == g_vk.qf_vid) ? 1U : 2U,
        .pQueueCreateInfos = dqci,
        .enabledExtensionCount = (uint32_t)(sizeof(exts) / sizeof(exts[0])),
        .ppEnabledExtensionNames = exts,
    };
    if (create_dev(g_vk.pd, &dci, NULL, &g_vk.dev) != VK_SUCCESS || !g_vk.dev) {
        g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false;
    }

#define GD(name) g_vk.name = (PFN_##name)g_vk.gdpa(g_vk.dev, #name)
    PFN_vkGetDeviceQueue get_dq = (PFN_vkGetDeviceQueue)g_vk.gdpa(g_vk.dev, "vkGetDeviceQueue");
    get_dq(g_vk.dev, g_vk.qf_gfx, 0, &g_vk.q_gfx);
    get_dq(g_vk.dev, g_vk.qf_vid, 0, &g_vk.q_vid);

    GD(vkCreateBuffer); GD(vkDestroyBuffer); GD(vkGetBufferMemoryRequirements);
    GD(vkAllocateMemory); GD(vkFreeMemory); GD(vkBindBufferMemory); GD(vkMapMemory); GD(vkUnmapMemory);
    GD(vkCreateImage); GD(vkDestroyImage); GD(vkGetImageMemoryRequirements); GD(vkBindImageMemory);
    GD(vkCreateImageView); GD(vkDestroyImageView);
    GD(vkCreateCommandPool); GD(vkDestroyCommandPool); GD(vkResetCommandPool); GD(vkAllocateCommandBuffers);
    GD(vkBeginCommandBuffer); GD(vkEndCommandBuffer); GD(vkCmdPipelineBarrier); GD(vkCmdCopyBufferToImage);
    GD(vkCreateFence); GD(vkDestroyFence); GD(vkResetFences); GD(vkWaitForFences); GD(vkQueueSubmit);
    GD(vkCreateQueryPool); GD(vkDestroyQueryPool); GD(vkGetQueryPoolResults);
    GD(vkCreateVideoSessionKHR); GD(vkDestroyVideoSessionKHR);
    GD(vkGetVideoSessionMemoryRequirementsKHR); GD(vkBindVideoSessionMemoryKHR);
    GD(vkCreateVideoSessionParametersKHR); GD(vkDestroyVideoSessionParametersKHR);
    GD(vkGetEncodedVideoSessionParametersKHR);
    GD(vkCmdBeginVideoCodingKHR); GD(vkCmdControlVideoCodingKHR);
    GD(vkCmdEncodeVideoKHR); GD(vkCmdEndVideoCodingKHR);

    if (!g_vk.vkCreateVideoSessionKHR || !g_vk.vkCmdEncodeVideoKHR || !g_vk.vkGetEncodedVideoSessionParametersKHR) {
        g_vk.failed = true; pthread_mutex_unlock(&g_vk.init_lock); return false;
    }

    g_vk.inited = true;
    pthread_mutex_unlock(&g_vk.init_lock);
    return true;
}

struct XeEncVkSession {
    XeEncVkConfig cfg;
    uint32_t coded_w, coded_h;
    VkFormat vk_fmt;
    VkVideoCodecOperationFlagBitsKHR op;
    union {
        VkVideoEncodeH264ProfileInfoKHR h264;
        VkVideoEncodeH265ProfileInfoKHR h265;
    } prof_ext;
    VkVideoProfileInfoKHR prof;
    VkVideoProfileListInfoKHR prof_list;

    VkVideoSessionKHR           session;
    VkVideoSessionParametersKHR params;
    VkDeviceMemory              sess_mems[64];
    uint32_t                    sess_mem_cnt;

    VkImage        src_img;
    VkDeviceMemory src_mem;
    VkImageView    src_view;

    VkImage        dpb_img;
    VkDeviceMemory dpb_mem;
    VkImageView    dpb_view;

    VkBuffer       stg_buf;
    VkDeviceMemory stg_mem;
    void          *stg_map;
    size_t         stg_cap;

    VkBuffer       bs_buf;
    VkDeviceMemory bs_mem;
    void          *bs_map;
    size_t         bs_cap;

    VkQueryPool     qpool;
    VkCommandPool   gfx_cp;
    VkCommandBuffer gfx_cb;
    VkFence         gfx_fence;

    VkCommandPool   vid_cp;
    VkCommandBuffer vid_cb;
    VkFence         vid_fence;

    bool     dpb_inited;
    bool     rc_dirty;
    uint64_t frame_idx;
    uint32_t since_idr;
    uint32_t cur_slot;
    uint16_t frame_num;
    int32_t  poc;
    uint16_t idr_id;
};

static StdVideoH264LevelIdc pick_h264_level(uint32_t w, uint32_t h) {
    uint64_t mbs = (uint64_t)(w / 16) * (h / 16);
    if (mbs <= 3600) return STD_VIDEO_H264_LEVEL_IDC_3_1;
    if (mbs <= 8192) return STD_VIDEO_H264_LEVEL_IDC_4_0;
    if (mbs <= 8704) return STD_VIDEO_H264_LEVEL_IDC_4_2;
    if (mbs <= 22080) return STD_VIDEO_H264_LEVEL_IDC_5_0;
    return STD_VIDEO_H264_LEVEL_IDC_5_1;
}

static StdVideoH265LevelIdc pick_h265_level(uint32_t w, uint32_t h) {
    uint64_t px = (uint64_t)w * h;
    if (px <= 983040) return STD_VIDEO_H265_LEVEL_IDC_3_1;
    if (px <= 2228224) return STD_VIDEO_H265_LEVEL_IDC_4_1;
    if (px <= 8912896) return STD_VIDEO_H265_LEVEL_IDC_5_0;
    return STD_VIDEO_H265_LEVEL_IDC_5_1;
}

static bool alloc_host_buf(size_t sz, VkBufferUsageFlags usage, const void *pnext,
                           VkBuffer *out_b, VkDeviceMemory *out_m, void **out_map) {
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = pnext, .size = sz, .usage = usage };
    if (g_vk.vkCreateBuffer(g_vk.dev, &bci, NULL, out_b) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    g_vk.vkGetBufferMemoryRequirements(g_vk.dev, *out_b, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, out_m) != VK_SUCCESS) return false;
    if (g_vk.vkBindBufferMemory(g_vk.dev, *out_b, *out_m, 0) != VK_SUCCESS) return false;
    if (g_vk.vkMapMemory(g_vk.dev, *out_m, 0, sz, 0, out_map) != VK_SUCCESS) return false;
    return true;
}

XeEncVkSession *xeenc_vk_session_create(const XeEncVkConfig *cfg,
                                        uint8_t *out_hdr, size_t out_hdr_cap, size_t *out_hdr_sz) {
    if (!cfg || !xeenc_vk_global_init() || cfg->width <= 0 || cfg->height <= 0) return NULL;
    XeEncVkSession *s = (XeEncVkSession *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->cfg = *cfg;
    if (s->cfg.qp <= 0) s->cfg.qp = 24;
    if (s->cfg.fps <= 0) s->cfg.fps = 30;
    s->coded_w = ((uint32_t)cfg->width + 15U) & ~15U;
    s->coded_h = ((uint32_t)cfg->height + 15U) & ~15U;
    s->rc_dirty = true;

    const void *prof_pnext = NULL;
    if (!cfg->is_hevc) {
        s->op = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR;
        StdVideoH264ProfileIdc pidc = (cfg->h264_profile == 66) ? STD_VIDEO_H264_PROFILE_IDC_BASELINE :
                                      (cfg->h264_profile == 77) ? STD_VIDEO_H264_PROFILE_IDC_MAIN :
                                                                  STD_VIDEO_H264_PROFILE_IDC_HIGH;
        s->prof_ext.h264 = (VkVideoEncodeH264ProfileInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR,
            .stdProfileIdc = pidc,
        };
        prof_pnext = &s->prof_ext.h264;
    } else {
        s->op = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
        s->prof_ext.h265 = (VkVideoEncodeH265ProfileInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR,
            .stdProfileIdc = cfg->is_10bit ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN,
        };
        prof_pnext = &s->prof_ext.h265;
    }

    uint32_t bd_bit = cfg->is_10bit ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    s->prof = (VkVideoProfileInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
        .pNext = prof_pnext,
        .videoCodecOperation = s->op,
        .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
        .lumaBitDepth = bd_bit,
        .chromaBitDepth = bd_bit,
    };
    s->prof_list = (VkVideoProfileListInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
        .profileCount = 1,
        .pProfiles = &s->prof,
    };
    s->vk_fmt = cfg->is_10bit ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16 : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;

    VkExtensionProperties std_hdr = {0};
    if (!cfg->is_hevc) {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_H264_ENCODE_SPEC_VERSION;
    } else {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_SPEC_VERSION;
    }

    VkVideoSessionCreateInfoKHR vsci = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR,
        .queueFamilyIndex = g_vk.qf_vid,
        .pVideoProfile = &s->prof,
        .pictureFormat = s->vk_fmt,
        .maxCodedExtent = { s->coded_w, s->coded_h },
        .referencePictureFormat = s->vk_fmt,
        .maxDpbSlots = 2,
        .maxActiveReferencePictures = 1,
        .pStdHeaderVersion = &std_hdr,
    };
    if (g_vk.vkCreateVideoSessionKHR(g_vk.dev, &vsci, NULL, &s->session) != VK_SUCCESS) goto fail;

    uint32_t mr_cnt = 0;
    if (g_vk.vkGetVideoSessionMemoryRequirementsKHR(g_vk.dev, s->session, &mr_cnt, NULL) != VK_SUCCESS) goto fail;
    if (mr_cnt > 64) mr_cnt = 64;
    VkVideoSessionMemoryRequirementsKHR mrs[64] = {0};
    for (uint32_t i = 0; i < mr_cnt; i++) mrs[i].sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
    if (mr_cnt && g_vk.vkGetVideoSessionMemoryRequirementsKHR(g_vk.dev, s->session, &mr_cnt, mrs) != VK_SUCCESS) goto fail;

    VkBindVideoSessionMemoryInfoKHR binds[64] = {0};
    for (uint32_t i = 0; i < mr_cnt; i++) {
        VkMemoryAllocateInfo mai = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .allocationSize = mrs[i].memoryRequirements.size,
            .memoryTypeIndex = find_mem_type(mrs[i].memoryRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
        };
        if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, &s->sess_mems[i]) != VK_SUCCESS) goto fail;
        s->sess_mem_cnt++;
        binds[i].sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
        binds[i].memoryBindIndex = mrs[i].memoryBindIndex;
        binds[i].memory = s->sess_mems[i];
        binds[i].memorySize = mai.allocationSize;
    }
    if (mr_cnt && g_vk.vkBindVideoSessionMemoryKHR(g_vk.dev, s->session, mr_cnt, binds) != VK_SUCCESS) goto fail;

    bool has_colour = (cfg->colour[0] || cfg->colour[1] || cfg->colour[2]);
    bool has_vui = cfg->full_range || has_colour;
    if (!cfg->is_hevc) {
        bool crop = (s->coded_w != (uint32_t)cfg->width) || (s->coded_h != (uint32_t)cfg->height);
        StdVideoH264SequenceParameterSetVui vui = {
            .flags = {
                .video_signal_type_present_flag = has_vui ? 1U : 0U,
                .video_full_range_flag = cfg->full_range ? 1U : 0U,
                .color_description_present_flag = has_colour ? 1U : 0U,
            },
            .video_format = 5,
            .colour_primaries = (uint8_t)(cfg->colour[0] ? cfg->colour[0] : 2),
            .transfer_characteristics = (uint8_t)(cfg->colour[1] ? cfg->colour[1] : 2),
            .matrix_coefficients = (uint8_t)(cfg->colour[2] ? cfg->colour[2] : 2),
        };
        StdVideoH264SequenceParameterSet sps = {
            .flags = {
                .frame_mbs_only_flag = 1,
                .direct_8x8_inference_flag = 1,
                .frame_cropping_flag = crop ? 1U : 0U,
                .vui_parameters_present_flag = has_vui ? 1U : 0U,
            },
            .profile_idc = s->prof_ext.h264.stdProfileIdc,
            .level_idc = pick_h264_level(s->coded_w, s->coded_h),
            .chroma_format_idc = STD_VIDEO_H264_CHROMA_FORMAT_IDC_420,
            .max_num_ref_frames = 1,
            .pic_width_in_mbs_minus1 = (s->coded_w / 16U) - 1U,
            .pic_height_in_map_units_minus1 = (s->coded_h / 16U) - 1U,
            .frame_crop_right_offset = crop ? ((s->coded_w - (uint32_t)cfg->width) / 2U) : 0U,
            .frame_crop_bottom_offset = crop ? ((s->coded_h - (uint32_t)cfg->height) / 2U) : 0U,
            .pSequenceParameterSetVui = has_vui ? &vui : NULL,
        };
        StdVideoH264PictureParameterSet pps = {
            .flags = {
                .entropy_coding_mode_flag = (cfg->h264_profile != 66 && cfg->h264_cabac) ? 1U : 0U,
                .transform_8x8_mode_flag = (s->prof_ext.h264.stdProfileIdc == STD_VIDEO_H264_PROFILE_IDC_HIGH) ? 1U : 0U,
            },
        };
        VkVideoEncodeH264SessionParametersAddInfoKHR add = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_ADD_INFO_KHR,
            .stdSPSCount = 1, .pStdSPSs = &sps, .stdPPSCount = 1, .pStdPPSs = &pps,
        };
        VkVideoEncodeH264SessionParametersCreateInfoKHR sp264 = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_CREATE_INFO_KHR,
            .maxStdSPSCount = 1, .maxStdPPSCount = 1, .pParametersAddInfo = &add,
        };
        VkVideoSessionParametersCreateInfoKHR spci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
            .pNext = &sp264, .videoSession = s->session,
        };
        if (g_vk.vkCreateVideoSessionParametersKHR(g_vk.dev, &spci, NULL, &s->params) != VK_SUCCESS) goto fail;

        VkVideoEncodeH264SessionParametersGetInfoKHR gi264 = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_SESSION_PARAMETERS_GET_INFO_KHR,
            .writeStdSPS = VK_TRUE, .writeStdPPS = VK_TRUE,
        };
        VkVideoEncodeSessionParametersGetInfoKHR gi = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR,
            .pNext = &gi264, .videoSessionParameters = s->params,
        };
        size_t sz = out_hdr_cap;
        if (g_vk.vkGetEncodedVideoSessionParametersKHR(g_vk.dev, &gi, NULL, &sz, out_hdr) != VK_SUCCESS) goto fail;
        if (out_hdr_sz) *out_hdr_sz = sz;
    } else {
        bool crop = (s->coded_w != (uint32_t)cfg->width) || (s->coded_h != (uint32_t)cfg->height);
        StdVideoH265ProfileTierLevel ptl = {
            .general_profile_idc = s->prof_ext.h265.stdProfileIdc,
            .general_level_idc = pick_h265_level(s->coded_w, s->coded_h),
        };
        StdVideoH265DecPicBufMgr dbm = { .max_dec_pic_buffering_minus1 = { 1 } };
        StdVideoH265VideoParameterSet vps = {
            .flags = { .vps_temporal_id_nesting_flag = 1 },
            .pDecPicBufMgr = &dbm, .pProfileTierLevel = &ptl,
        };
        StdVideoH265SequenceParameterSetVui vui = {
            .flags = {
                .video_signal_type_present_flag = has_vui ? 1U : 0U,
                .video_full_range_flag = cfg->full_range ? 1U : 0U,
                .colour_description_present_flag = has_colour ? 1U : 0U,
            },
            .video_format = 5,
            .colour_primaries = (uint8_t)(cfg->colour[0] ? cfg->colour[0] : 2),
            .transfer_characteristics = (uint8_t)(cfg->colour[1] ? cfg->colour[1] : 2),
            .matrix_coeffs = (uint8_t)(cfg->colour[2] ? cfg->colour[2] : 2),
        };
        StdVideoH265ShortTermRefPicSet st_rps = {
            .num_negative_pics = 1, .used_by_curr_pic_s0_flag = 1, .delta_poc_s0_minus1 = { 0 },
        };
        StdVideoH265SequenceParameterSet sps = {
            .flags = {
                .sps_temporal_id_nesting_flag = 1,
                .sample_adaptive_offset_enabled_flag = 1,
                .conformance_window_flag = crop ? 1U : 0U,
                .vui_parameters_present_flag = has_vui ? 1U : 0U,
            },
            .chroma_format_idc = STD_VIDEO_H265_CHROMA_FORMAT_IDC_420,
            .bit_depth_luma_minus8 = cfg->is_10bit ? 2 : 0,
            .bit_depth_chroma_minus8 = cfg->is_10bit ? 2 : 0,
            .pic_width_in_luma_samples = s->coded_w,
            .pic_height_in_luma_samples = s->coded_h,
            .conf_win_right_offset = crop ? ((s->coded_w - (uint32_t)cfg->width) / 2U) : 0U,
            .conf_win_bottom_offset = crop ? ((s->coded_h - (uint32_t)cfg->height) / 2U) : 0U,
            .log2_diff_max_min_luma_coding_block_size = 3,
            .log2_diff_max_min_luma_transform_block_size = 3,
            .max_transform_hierarchy_depth_inter = 2,
            .max_transform_hierarchy_depth_intra = 2,
            .num_short_term_ref_pic_sets = 1,
            .pShortTermRefPicSet = &st_rps,
            .log2_max_pic_order_cnt_lsb_minus4 = 4,
            .pProfileTierLevel = &ptl,
            .pDecPicBufMgr = &dbm,
            .pSequenceParameterSetVui = has_vui ? &vui : NULL,
        };
        StdVideoH265PictureParameterSet pps = { .flags = { .cu_qp_delta_enabled_flag = 1 } };
        VkVideoEncodeH265SessionParametersAddInfoKHR add = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR,
            .stdVPSCount = 1, .pStdVPSs = &vps, .stdSPSCount = 1, .pStdSPSs = &sps, .stdPPSCount = 1, .pStdPPSs = &pps,
        };
        VkVideoEncodeH265SessionParametersCreateInfoKHR sp265 = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR,
            .maxStdVPSCount = 1, .maxStdSPSCount = 1, .maxStdPPSCount = 1, .pParametersAddInfo = &add,
        };
        VkVideoSessionParametersCreateInfoKHR spci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR,
            .pNext = &sp265, .videoSession = s->session,
        };
        if (g_vk.vkCreateVideoSessionParametersKHR(g_vk.dev, &spci, NULL, &s->params) != VK_SUCCESS) goto fail;

        VkVideoEncodeH265SessionParametersGetInfoKHR gi265 = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR,
            .writeStdVPS = VK_TRUE, .writeStdSPS = VK_TRUE, .writeStdPPS = VK_TRUE,
        };
        VkVideoEncodeSessionParametersGetInfoKHR gi = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR,
            .pNext = &gi265, .videoSessionParameters = s->params,
        };
        size_t sz = out_hdr_cap;
        if (g_vk.vkGetEncodedVideoSessionParametersKHR(g_vk.dev, &gi, NULL, &sz, out_hdr) != VK_SUCCESS) goto fail;
        if (out_hdr_sz) *out_hdr_sz = sz;
    }

    uint32_t qfs[2] = { g_vk.qf_gfx, g_vk.qf_vid };
    uint32_t qfc = (g_vk.qf_gfx != g_vk.qf_vid) ? 2U : 1U;
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &s->prof_list,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = s->vk_fmt,
        .extent = { s->coded_w, s->coded_h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = (qfc > 1) ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = (qfc > 1) ? qfc : 0,
        .pQueueFamilyIndices = (qfc > 1) ? qfs : NULL,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (g_vk.vkCreateImage(g_vk.dev, &ici, NULL, &s->src_img) != VK_SUCCESS) goto fail;
    VkMemoryRequirements mr;
    g_vk.vkGetImageMemoryRequirements(g_vk.dev, s->src_img, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, &s->src_mem) != VK_SUCCESS) goto fail;
    if (g_vk.vkBindImageMemory(g_vk.dev, s->src_img, s->src_mem, 0) != VK_SUCCESS) goto fail;
    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = s->src_img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = s->vk_fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &s->src_view) != VK_SUCCESS) goto fail;

    ici.arrayLayers = 2;
    ici.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
    if (g_vk.vkCreateImage(g_vk.dev, &ici, NULL, &s->dpb_img) != VK_SUCCESS) goto fail;
    g_vk.vkGetImageMemoryRequirements(g_vk.dev, s->dpb_img, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, &s->dpb_mem) != VK_SUCCESS) goto fail;
    if (g_vk.vkBindImageMemory(g_vk.dev, s->dpb_img, s->dpb_mem, 0) != VK_SUCCESS) goto fail;
    ivci.image = s->dpb_img;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    ivci.subresourceRange.layerCount = 2;
    if (g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &s->dpb_view) != VK_SUCCESS) goto fail;

    size_t pxb = cfg->is_10bit ? 2U : 1U;
    s->stg_cap = (size_t)s->coded_w * s->coded_h * 3U / 2U * pxb;
    if (!alloc_host_buf(s->stg_cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, NULL, &s->stg_buf, &s->stg_mem, &s->stg_map)) goto fail;

    size_t min_bs = (size_t)s->coded_w * s->coded_h * 2U;
    if (min_bs < 1024U * 1024U) min_bs = 1024U * 1024U;
    s->bs_cap = (min_bs + 4095U) & ~(size_t)4095U;
    if (!alloc_host_buf(s->bs_cap, VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR, &s->prof_list, &s->bs_buf, &s->bs_mem, &s->bs_map)) goto fail;

    VkQueryPoolVideoEncodeFeedbackCreateInfoKHR qpf = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR,
        .pNext = &s->prof,
        .encodeFeedbackFlags = VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
                               VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR,
    };
    VkQueryPoolCreateInfo qpci = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .pNext = &qpf,
        .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR, .queryCount = 1,
    };
    if (g_vk.vkCreateQueryPool(g_vk.dev, &qpci, NULL, &s->qpool) != VK_SUCCESS) goto fail;

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qf_gfx };
    if (g_vk.vkCreateCommandPool(g_vk.dev, &cpci, NULL, &s->gfx_cp) != VK_SUCCESS) goto fail;
    cpci.queueFamilyIndex = g_vk.qf_vid;
    if (g_vk.vkCreateCommandPool(g_vk.dev, &cpci, NULL, &s->vid_cp) != VK_SUCCESS) goto fail;

    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .commandPool = s->gfx_cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    if (g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &s->gfx_cb) != VK_SUCCESS) goto fail;
    cbai.commandPool = s->vid_cp;
    if (g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &s->vid_cb) != VK_SUCCESS) goto fail;

    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (g_vk.vkCreateFence(g_vk.dev, &fci, NULL, &s->gfx_fence) != VK_SUCCESS) goto fail;
    if (g_vk.vkCreateFence(g_vk.dev, &fci, NULL, &s->vid_fence) != VK_SUCCESS) goto fail;

    return s;

fail:
    xeenc_vk_session_destroy(s);
    return NULL;
}

void xeenc_vk_session_destroy(XeEncVkSession *s) {
    if (!s) return;
    if (s->vid_fence) g_vk.vkDestroyFence(g_vk.dev, s->vid_fence, NULL);
    if (s->gfx_fence) g_vk.vkDestroyFence(g_vk.dev, s->gfx_fence, NULL);
    if (s->vid_cp) g_vk.vkDestroyCommandPool(g_vk.dev, s->vid_cp, NULL);
    if (s->gfx_cp) g_vk.vkDestroyCommandPool(g_vk.dev, s->gfx_cp, NULL);
    if (s->qpool) g_vk.vkDestroyQueryPool(g_vk.dev, s->qpool, NULL);
    if (s->bs_map) g_vk.vkUnmapMemory(g_vk.dev, s->bs_mem);
    if (s->bs_buf) g_vk.vkDestroyBuffer(g_vk.dev, s->bs_buf, NULL);
    if (s->bs_mem) g_vk.vkFreeMemory(g_vk.dev, s->bs_mem, NULL);
    if (s->stg_map) g_vk.vkUnmapMemory(g_vk.dev, s->stg_mem);
    if (s->stg_buf) g_vk.vkDestroyBuffer(g_vk.dev, s->stg_buf, NULL);
    if (s->stg_mem) g_vk.vkFreeMemory(g_vk.dev, s->stg_mem, NULL);
    if (s->dpb_view) g_vk.vkDestroyImageView(g_vk.dev, s->dpb_view, NULL);
    if (s->dpb_img) g_vk.vkDestroyImage(g_vk.dev, s->dpb_img, NULL);
    if (s->dpb_mem) g_vk.vkFreeMemory(g_vk.dev, s->dpb_mem, NULL);
    if (s->src_view) g_vk.vkDestroyImageView(g_vk.dev, s->src_view, NULL);
    if (s->src_img) g_vk.vkDestroyImage(g_vk.dev, s->src_img, NULL);
    if (s->src_mem) g_vk.vkFreeMemory(g_vk.dev, s->src_mem, NULL);
    if (s->params) g_vk.vkDestroyVideoSessionParametersKHR(g_vk.dev, s->params, NULL);
    if (s->session) g_vk.vkDestroyVideoSessionKHR(g_vk.dev, s->session, NULL);
    for (uint32_t i = 0; i < s->sess_mem_cnt; i++) {
        if (s->sess_mems[i]) g_vk.vkFreeMemory(g_vk.dev, s->sess_mems[i], NULL);
    }
    free(s);
}

void xeenc_vk_update_rc(XeEncVkSession *s, int32_t bitrate, int32_t max_bitrate, bool cbr, int32_t qp, int32_t fps) {
    if (!s) return;
    if (qp <= 0) qp = 24;
    if (fps <= 0) fps = 30;
    if (s->cfg.bitrate != bitrate || s->cfg.max_bitrate != max_bitrate || s->cfg.cbr != cbr || s->cfg.qp != qp || s->cfg.fps != fps) {
        s->cfg.bitrate = bitrate;
        s->cfg.max_bitrate = max_bitrate;
        s->cfg.cbr = cbr;
        s->cfg.qp = qp;
        s->cfg.fps = fps;
        s->rc_dirty = true;
    }
}

static bool copy_pb_to_staging(XeEncVkSession *s, CVPixelBufferRef pb) {
    OSType pfmt = CVPixelBufferGetPixelFormatType(pb);
    uint32_t w = (uint32_t)CVPixelBufferGetWidth(pb);
    uint32_t h = (uint32_t)CVPixelBufferGetHeight(pb);
    if (w > s->coded_w) w = s->coded_w;
    if (h > s->coded_h) h = s->coded_h;

    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;

    size_t pxb = s->cfg.is_10bit ? 2U : 1U;
    size_t cw = s->coded_w, ch = s->coded_h;
    size_t y_plane_sz = cw * ch * pxb;

    if (pfmt == kCVPixelFormatType_32BGRA && !s->cfg.is_10bit) {
        const uint8_t *src = (const uint8_t *)CVPixelBufferGetBaseAddress(pb);
        size_t sstride = CVPixelBufferGetBytesPerRow(pb);
        uint8_t *dy = (uint8_t *)s->stg_map;
        uint8_t *duv = dy + y_plane_sz;
        if (!src) { CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly); return false; }
        for (uint32_t r = 0; r < ch; r++) {
            uint32_t sr = (r < h) ? r : (h - 1U);
            const uint8_t *row = src + (size_t)sr * sstride;
            uint8_t *yrow = dy + (size_t)r * cw;
            for (uint32_t c = 0; c < cw; c++) {
                uint32_t sc = (c < w) ? c : (w - 1U);
                int B = row[sc * 4 + 0], G = row[sc * 4 + 1], R = row[sc * 4 + 2];
                int Y = ((66 * R + 129 * G + 25 * B + 128) >> 8) + 16;
                yrow[c] = (uint8_t)(Y < 0 ? 0 : (Y > 255 ? 255 : Y));
            }
            if ((r & 1U) == 0U) {
                uint8_t *uvrow = duv + (size_t)(r / 2U) * cw;
                for (uint32_t c = 0; c < cw; c += 2U) {
                    uint32_t sc = (c < w) ? c : ((w - 2U) & ~1U);
                    int B = row[sc * 4 + 0], G = row[sc * 4 + 1], R = row[sc * 4 + 2];
                    int U = ((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128;
                    int V = ((112 * R - 94 * G - 18 * B + 128) >> 8) + 128;
                    uvrow[c + 0] = (uint8_t)(U < 0 ? 0 : (U > 255 ? 255 : U));
                    uvrow[c + 1] = (uint8_t)(V < 0 ? 0 : (V > 255 ? 255 : V));
                }
            }
        }
    } else if (CVPixelBufferGetPlaneCount(pb) >= 2) {
        const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
        const uint8_t *src_uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
        size_t sy_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
        size_t suv_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
        if (!src_y || !src_uv) { CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly); return false; }

        size_t row_bytes = (size_t)w * pxb;
        size_t pad_bytes = (cw - w) * pxb;
        uint8_t *dy = (uint8_t *)s->stg_map;
        for (uint32_t r = 0; r < ch; r++) {
            uint32_t sr = (r < h) ? r : (h - 1U);
            uint8_t *dst = dy + (size_t)r * cw * pxb;
            memcpy(dst, src_y + (size_t)sr * sy_stride, row_bytes);
            if (pad_bytes) memset(dst + row_bytes, dst[row_bytes - 1], pad_bytes);
        }
        uint8_t *duv = dy + y_plane_sz;
        uint32_t uv_h = h / 2U, uv_ch = (uint32_t)(ch / 2U);
        for (uint32_t r = 0; r < uv_ch; r++) {
            uint32_t sr = (r < uv_h) ? r : (uv_h - 1U);
            uint8_t *dst = duv + (size_t)r * cw * pxb;
            memcpy(dst, src_uv + (size_t)sr * suv_stride, row_bytes);
            if (pad_bytes) memset(dst + row_bytes, 0x80, pad_bytes);
        }
    } else {
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        return false;
    }

    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    xeenc_clflush_range(s->stg_map, s->stg_cap);
    return true;
}

bool xeenc_vk_encode_frame(XeEncVkSession *s, CVPixelBufferRef pb, bool force_idr,
                           bool *out_is_idr, const uint8_t **out_data, size_t *out_size) {
    if (!s || !pb) return false;
    if (!copy_pb_to_staging(s, pb)) return false;

    size_t pxb = s->cfg.is_10bit ? 2U : 1U;
    size_t y_plane_sz = (size_t)s->coded_w * s->coded_h * pxb;

    /* Upload staging -> src_img (+ transition dpb_img on first frame) */
    pthread_mutex_lock(&g_vk.gfx_q_lock);
    g_vk.vkResetCommandPool(g_vk.dev, s->gfx_cp, 0);
    g_vk.vkResetFences(g_vk.dev, 1, &s->gfx_fence);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    g_vk.vkBeginCommandBuffer(s->gfx_cb, &cbbi);

    VkImageMemoryBarrier bars[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->src_img,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        },
        {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->dpb_img,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 2 },
        },
    };
    g_vk.vkCmdPipelineBarrier(s->gfx_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 0, NULL, 0, NULL, s->dpb_inited ? 1U : 2U, bars);
    s->dpb_inited = true;

    VkBufferImageCopy copies[2] = {
        { .bufferOffset = 0, .imageSubresource = { VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1 }, .imageExtent = { s->coded_w, s->coded_h, 1 } },
        { .bufferOffset = y_plane_sz, .imageSubresource = { VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1 }, .imageExtent = { s->coded_w / 2U, s->coded_h / 2U, 1 } },
    };
    g_vk.vkCmdCopyBufferToImage(s->gfx_cb, s->stg_buf, s->src_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, copies);

    VkImageMemoryBarrier to_enc = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s->src_img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    g_vk.vkCmdPipelineBarrier(s->gfx_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 0, NULL, 0, NULL, 1, &to_enc);
    g_vk.vkEndCommandBuffer(s->gfx_cb);
    VkSubmitInfo si_g = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->gfx_cb };
    VkResult gr = g_vk.vkQueueSubmit(g_vk.q_gfx, 1, &si_g, s->gfx_fence);
    if (gr == VK_SUCCESS) gr = g_vk.vkWaitForFences(g_vk.dev, 1, &s->gfx_fence, VK_TRUE, 3000000000ULL);
    pthread_mutex_unlock(&g_vk.gfx_q_lock);
    if (gr != VK_SUCCESS) return false;

    uint32_t idr_per = (uint32_t)(s->cfg.idr_period > 0 ? s->cfg.idr_period : (s->cfg.fps * 2));
    bool is_idr = (s->frame_idx == 0) || force_idr || (idr_per > 0 && s->since_idr >= idr_per);
    if (is_idr) {
        s->frame_num = 0;
        s->poc = 0;
        s->since_idr = 0;
    }

    uint32_t dst_slot = s->cur_slot;
    uint32_t ref_slot = s->cur_slot ^ 1U;

    pthread_mutex_lock(&g_vk.vid_q_lock);
    g_vk.vkResetCommandPool(g_vk.dev, s->vid_cp, 0);
    g_vk.vkResetFences(g_vk.dev, 1, &s->vid_fence);
    g_vk.vkBeginCommandBuffer(s->vid_cb, &cbbi);

    VkVideoPictureResourceInfoKHR src_res = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
        .codedOffset = { 0, 0 }, .codedExtent = { s->coded_w, s->coded_h },
        .baseArrayLayer = 0, .imageViewBinding = s->src_view,
    };
    VkVideoPictureResourceInfoKHR dpb_res[2] = {
        { .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = { s->coded_w, s->coded_h }, .baseArrayLayer = dst_slot, .imageViewBinding = s->dpb_view },
        { .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = { s->coded_w, s->coded_h }, .baseArrayLayer = ref_slot, .imageViewBinding = s->dpb_view },
    };

    VkVideoEncodeRateControlModeFlagBitsKHR rc_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
    if (s->cfg.bitrate > 0) {
        rc_mode = s->cfg.cbr ? VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR : VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
    }
    uint64_t avg_br = (uint64_t)(s->cfg.bitrate > 0 ? s->cfg.bitrate : 0);
    uint64_t max_br = (uint64_t)(s->cfg.max_bitrate > s->cfg.bitrate ? s->cfg.max_bitrate : (avg_br + avg_br / 4U));

    VkVideoEncodeH264RateControlLayerInfoKHR h264_rcl = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR,
        .useMinQp = VK_TRUE, .minQp = { 10, 10, 10 },
        .useMaxQp = VK_TRUE, .maxQp = { 51, 51, 51 },
    };
    VkVideoEncodeH265RateControlLayerInfoKHR h265_rcl = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_LAYER_INFO_KHR,
        .useMinQp = VK_TRUE, .minQp = { 10, 10, 10 },
        .useMaxQp = VK_TRUE, .maxQp = { 51, 51, 51 },
    };
    VkVideoEncodeRateControlLayerInfoKHR rc_layer = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_LAYER_INFO_KHR,
        .pNext = (!s->cfg.is_hevc) ? (const void *)&h264_rcl : (const void *)&h265_rcl,
        .averageBitrate = avg_br,
        .maxBitrate = max_br,
        .frameRateNumerator = (uint32_t)s->cfg.fps,
        .frameRateDenominator = 1,
    };
    VkVideoEncodeH264RateControlInfoKHR h264_rc = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_INFO_KHR,
        .flags = VK_VIDEO_ENCODE_H264_RATE_CONTROL_REGULAR_GOP_BIT_KHR,
        .gopFrameCount = idr_per, .idrPeriod = idr_per, .temporalLayerCount = 1,
    };
    VkVideoEncodeH265RateControlInfoKHR h265_rc = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR,
        .flags = VK_VIDEO_ENCODE_H265_RATE_CONTROL_REGULAR_GOP_BIT_KHR,
        .gopFrameCount = idr_per, .idrPeriod = idr_per, .subLayerCount = 1,
    };
    VkVideoEncodeRateControlInfoKHR rc_info = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR,
        .pNext = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR)
                     ? ((!s->cfg.is_hevc) ? (const void *)&h264_rc : (const void *)&h265_rc)
                     : NULL,
        .rateControlMode = rc_mode,
        .layerCount = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) ? 1U : 0U,
        .pLayers = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) ? &rc_layer : NULL,
    };

    VkVideoReferenceSlotInfoKHR begin_slots[2] = {0};
    VkVideoReferenceSlotInfoKHR setup_slot = {0};
    VkVideoReferenceSlotInfoKHR ref_slot_info = {0};
    uint32_t begin_cnt = is_idr ? 1U : 2U;

    union {
        struct {
            StdVideoEncodeH264ReferenceInfo r_dst, r_ref;
            VkVideoEncodeH264DpbSlotInfoKHR d_dst, d_ref;
            StdVideoEncodeH264ReferenceListsInfo rli;
            StdVideoEncodeH264SliceHeader sh;
            VkVideoEncodeH264NaluSliceInfoKHR nalu;
            StdVideoEncodeH264PictureInfo sp;
            VkVideoEncodeH264PictureInfoKHR pic;
        } h264;
        struct {
            StdVideoEncodeH265ReferenceInfo r_dst, r_ref;
            VkVideoEncodeH265DpbSlotInfoKHR d_dst, d_ref;
            StdVideoEncodeH265ReferenceListsInfo rli;
            StdVideoEncodeH265SliceSegmentHeader ssh;
            VkVideoEncodeH265NaluSliceSegmentInfoKHR nalu;
            StdVideoEncodeH265PictureInfo sp;
            VkVideoEncodeH265PictureInfoKHR pic;
        } h265;
    } st;
    memset(&st, 0, sizeof(st));

    const void *pic_pnext = NULL;
    if (!s->cfg.is_hevc) {
        st.h264.r_dst = (StdVideoEncodeH264ReferenceInfo){
            .primary_pic_type = is_idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR : STD_VIDEO_H264_PICTURE_TYPE_P,
            .FrameNum = s->frame_num, .PicOrderCnt = s->poc,
        };
        st.h264.d_dst = (VkVideoEncodeH264DpbSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &st.h264.r_dst,
        };
        setup_slot = (VkVideoReferenceSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &st.h264.d_dst,
            .slotIndex = (int32_t)dst_slot, .pPictureResource = &dpb_res[0],
        };
        if (!is_idr) {
            st.h264.r_ref = (StdVideoEncodeH264ReferenceInfo){
                .primary_pic_type = (s->since_idr == 1) ? STD_VIDEO_H264_PICTURE_TYPE_IDR : STD_VIDEO_H264_PICTURE_TYPE_P,
                .FrameNum = (uint32_t)(s->frame_num - 1U), .PicOrderCnt = s->poc - 2,
            };
            st.h264.d_ref = (VkVideoEncodeH264DpbSlotInfoKHR){
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &st.h264.r_ref,
            };
            ref_slot_info = (VkVideoReferenceSlotInfoKHR){
                .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &st.h264.d_ref,
                .slotIndex = (int32_t)ref_slot, .pPictureResource = &dpb_res[1],
            };
            begin_slots[0] = ref_slot_info;
            begin_slots[1] = setup_slot;
            begin_slots[1].slotIndex = -1;
        } else {
            begin_slots[0] = setup_slot;
            begin_slots[0].slotIndex = -1;
        }

        st.h264.rli.num_ref_idx_l0_active_minus1 = 0;
        st.h264.rli.RefPicList0[0] = (uint8_t)ref_slot;
        st.h264.sh = (StdVideoEncodeH264SliceHeader){
            .slice_type = is_idr ? STD_VIDEO_H264_SLICE_TYPE_I : STD_VIDEO_H264_SLICE_TYPE_P,
            .cabac_init_idc = 0,
        };
        st.h264.nalu = (VkVideoEncodeH264NaluSliceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR,
            .constantQp = s->cfg.qp, .pStdSliceHeader = &st.h264.sh,
        };
        st.h264.sp = (StdVideoEncodeH264PictureInfo){
            .flags = { .IdrPicFlag = is_idr ? 1U : 0U, .is_reference = 1U },
            .seq_parameter_set_id = 0, .pic_parameter_set_id = 0,
            .idr_pic_id = is_idr ? s->idr_id : 0U,
            .primary_pic_type = is_idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR : STD_VIDEO_H264_PICTURE_TYPE_P,
            .frame_num = s->frame_num, .PicOrderCnt = s->poc,
            .pRefLists = is_idr ? NULL : &st.h264.rli,
        };
        st.h264.pic = (VkVideoEncodeH264PictureInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PICTURE_INFO_KHR,
            .naluSliceEntryCount = 1, .pNaluSliceEntries = &st.h264.nalu,
            .pStdPictureInfo = &st.h264.sp,
        };
        pic_pnext = &st.h264.pic;
    } else {
        st.h265.r_dst = (StdVideoEncodeH265ReferenceInfo){
            .pic_type = is_idr ? STD_VIDEO_H265_PICTURE_TYPE_IDR : STD_VIDEO_H265_PICTURE_TYPE_P,
            .PicOrderCntVal = s->poc,
        };
        st.h265.d_dst = (VkVideoEncodeH265DpbSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &st.h265.r_dst,
        };
        setup_slot = (VkVideoReferenceSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &st.h265.d_dst,
            .slotIndex = (int32_t)dst_slot, .pPictureResource = &dpb_res[0],
        };
        if (!is_idr) {
            st.h265.r_ref = (StdVideoEncodeH265ReferenceInfo){
                .pic_type = (s->since_idr == 1) ? STD_VIDEO_H265_PICTURE_TYPE_IDR : STD_VIDEO_H265_PICTURE_TYPE_P,
                .PicOrderCntVal = s->poc - 1,
            };
            st.h265.d_ref = (VkVideoEncodeH265DpbSlotInfoKHR){
                .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_DPB_SLOT_INFO_KHR, .pStdReferenceInfo = &st.h265.r_ref,
            };
            ref_slot_info = (VkVideoReferenceSlotInfoKHR){
                .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR, .pNext = &st.h265.d_ref,
                .slotIndex = (int32_t)ref_slot, .pPictureResource = &dpb_res[1],
            };
            begin_slots[0] = ref_slot_info;
            begin_slots[1] = setup_slot;
            begin_slots[1].slotIndex = -1;
        } else {
            begin_slots[0] = setup_slot;
            begin_slots[0].slotIndex = -1;
        }

        st.h265.rli.num_ref_idx_l0_active_minus1 = 0;
        st.h265.rli.RefPicList0[0] = (uint8_t)ref_slot;
        st.h265.ssh = (StdVideoEncodeH265SliceSegmentHeader){
            .flags = { .first_slice_segment_in_pic_flag = 1 },
            .slice_type = is_idr ? STD_VIDEO_H265_SLICE_TYPE_I : STD_VIDEO_H265_SLICE_TYPE_P,
            .MaxNumMergeCand = 5,
        };
        st.h265.nalu = (VkVideoEncodeH265NaluSliceSegmentInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
            .constantQp = s->cfg.qp, .pStdSliceSegmentHeader = &st.h265.ssh,
        };
        st.h265.sp = (StdVideoEncodeH265PictureInfo){
            .flags = {
                .is_reference = 1, .IrapPicFlag = is_idr ? 1U : 0U,
                .pic_output_flag = 1, .short_term_ref_pic_set_sps_flag = is_idr ? 0U : 1U,
            },
            .pic_type = is_idr ? STD_VIDEO_H265_PICTURE_TYPE_IDR : STD_VIDEO_H265_PICTURE_TYPE_P,
            .PicOrderCntVal = s->poc,
            .pRefLists = is_idr ? NULL : &st.h265.rli,
        };
        st.h265.pic = (VkVideoEncodeH265PictureInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PICTURE_INFO_KHR,
            .naluSliceSegmentEntryCount = 1, .pNaluSliceSegmentEntries = &st.h265.nalu,
            .pStdPictureInfo = &st.h265.sp,
        };
        pic_pnext = &st.h265.pic;
    }

    VkVideoBeginCodingInfoKHR vbci = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
        .pNext = &rc_info,
        .videoSession = s->session,
        .videoSessionParameters = s->params,
        .referenceSlotCount = begin_cnt,
        .pReferenceSlots = begin_slots,
    };
    g_vk.vkCmdBeginVideoCodingKHR(s->vid_cb, &vbci);

    if (s->frame_idx == 0 || s->rc_dirty) {
        VkVideoCodingControlFlagsKHR cflags = VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
        if (s->frame_idx == 0) cflags |= VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR;
        VkVideoCodingControlInfoKHR vcci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .pNext = &rc_info, .flags = cflags,
        };
        g_vk.vkCmdControlVideoCodingKHR(s->vid_cb, &vcci);
        s->rc_dirty = false;
    }

    VkVideoInlineQueryInfoKHR inline_q = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_INLINE_QUERY_INFO_KHR,
        .pNext = pic_pnext,
        .queryPool = s->qpool, .firstQuery = 0, .queryCount = 1,
    };
    VkVideoEncodeInfoKHR ei = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR,
        .pNext = &inline_q,
        .dstBuffer = s->bs_buf,
        .dstBufferOffset = 0,
        .dstBufferRange = s->bs_cap,
        .srcPictureResource = src_res,
        .pSetupReferenceSlot = &setup_slot,
        .referenceSlotCount = is_idr ? 0U : 1U,
        .pReferenceSlots = is_idr ? NULL : &ref_slot_info,
    };
    g_vk.vkCmdEncodeVideoKHR(s->vid_cb, &ei);

    VkVideoEndCodingInfoKHR veci = { .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR };
    g_vk.vkCmdEndVideoCodingKHR(s->vid_cb, &veci);
    if (g_vk.vkEndCommandBuffer(s->vid_cb) != VK_SUCCESS) {
        pthread_mutex_unlock(&g_vk.vid_q_lock);
        return false;
    }

    VkSubmitInfo si_v = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->vid_cb };
    VkResult vr = g_vk.vkQueueSubmit(g_vk.q_vid, 1, &si_v, s->vid_fence);
    if (vr == VK_SUCCESS) vr = g_vk.vkWaitForFences(g_vk.dev, 1, &s->vid_fence, VK_TRUE, 5000000000ULL);
    if (vr != VK_SUCCESS) {
        pthread_mutex_unlock(&g_vk.vid_q_lock);
        if (getenv("XEENC_DEBUG")) fprintf(stderr, "xeenc_vk_encode_frame FAILED vr=%d\n", vr);
        return false;
    }

    uint64_t qr[3] = { 0, 0, 0 };
    VkResult qst = g_vk.vkGetQueryPoolResults(g_vk.dev, s->qpool, 0, 1, sizeof(qr), qr, sizeof(qr),
                                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    pthread_mutex_unlock(&g_vk.vid_q_lock);
    if (qst != VK_SUCCESS || qr[2] == 0 || qr[1] == 0 || qr[0] + qr[1] > s->bs_cap) return false;

    const uint8_t *bs_ptr = (const uint8_t *)s->bs_map + qr[0];
    xeenc_clflush_range(bs_ptr, (size_t)qr[1]);

    if (out_is_idr) *out_is_idr = is_idr;
    if (out_data) *out_data = bs_ptr;
    if (out_size) *out_size = (size_t)qr[1];

    if (is_idr) s->idr_id++;
    s->frame_idx++;
    s->since_idr++;
    s->cur_slot ^= 1U;
    s->frame_num++;
    s->poc += s->cfg.is_hevc ? 1 : 2;
    return true;
}
