/*
 * Intel Xe Vulkan Video Encode backend.
 * Supports H.264 (Baseline/Main/High) & HEVC (Main 8-bit / Main10 10-bit) via ANV VDEnc.
 * Directly loads Intel Vulkan ICD (/Library/GPUBundles/nvmtl/libvulkan_intel.dylib) — never wakes NVIDIA dGPU.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xeenc_vk.h"

#include <vulkan/vulkan.h>
#include <cpuid.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <os/log.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Sandboxed daemons (avconferenced) block sysctl hw.memsize; fall back to Mach host_info so ANV finds physical memory. */
static long xeenc_sysconf(int name) {
    long v = sysconf(name);
    if (v > 0 || name != _SC_PHYS_PAGES) return v;
    static mach_port_t host;
    if (!host) host = mach_host_self();
    host_basic_info_data_t hi;
    mach_msg_type_number_t n = HOST_BASIC_INFO_COUNT;
    if (host_info(host, HOST_BASIC_INFO, (host_info_t)&hi, &n) != KERN_SUCCESS || !hi.max_mem) return v;
    long page = getpagesize();
    return page > 0 ? (long)(hi.max_mem / (uint64_t)page) : v;
}

static int xeenc_rebind_import(const void *inside, const char *symbol, void *repl) {
    Dl_info di;
    if (!dladdr(inside, &di) || !di.dli_fbase) return -1;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)di.dli_fbase;
    if (mh->magic != MH_MAGIC_64) return -1;
    const struct segment_command_64 *text = NULL, *linkedit = NULL;
    const struct symtab_command *st = NULL;
    const struct dysymtab_command *dst = NULL;
    const uint8_t *lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++, lc += ((const struct load_command *)lc)->cmdsize) {
        const struct load_command *c = (const struct load_command *)lc;
        if (c->cmd == LC_SEGMENT_64) {
            const struct segment_command_64 *sg = (const struct segment_command_64 *)c;
            if (!strcmp(sg->segname, SEG_TEXT)) text = sg;
            else if (!strcmp(sg->segname, SEG_LINKEDIT)) linkedit = sg;
        } else if (c->cmd == LC_SYMTAB) st = (const struct symtab_command *)c;
        else if (c->cmd == LC_DYSYMTAB) dst = (const struct dysymtab_command *)c;
    }
    if (!text || !linkedit || !st || !dst || !dst->nindirectsyms) return -1;
    const intptr_t slide = (intptr_t)mh - (intptr_t)text->vmaddr;
    const uint8_t *lebase = (const uint8_t *)(slide + linkedit->vmaddr - linkedit->fileoff);
    const struct nlist_64 *syms = (const struct nlist_64 *)(lebase + st->symoff);
    const char *strs = (const char *)(lebase + st->stroff);
    const uint32_t *ind = (const uint32_t *)(lebase + dst->indirectsymoff);
    int changed = 0;
    lc = (const uint8_t *)(mh + 1);
    for (uint32_t i = 0; i < mh->ncmds; i++, lc += ((const struct load_command *)lc)->cmdsize) {
        const struct load_command *c = (const struct load_command *)lc;
        if (c->cmd != LC_SEGMENT_64) continue;
        const struct segment_command_64 *sg = (const struct segment_command_64 *)c;
        if (strncmp(sg->segname, "__DATA", 6)) continue;
        const struct section_64 *sec = (const struct section_64 *)(sg + 1);
        for (uint32_t k = 0; k < sg->nsects; k++, sec++) {
            const uint32_t type = sec->flags & SECTION_TYPE;
            if (type != S_LAZY_SYMBOL_POINTERS && type != S_NON_LAZY_SYMBOL_POINTERS) continue;
            void **slots = (void **)(slide + sec->addr);
            for (uint64_t e = 0; e < sec->size / sizeof(void *); e++) {
                if ((uint64_t)sec->reserved1 + e >= dst->nindirectsyms) break;
                const uint32_t si = ind[sec->reserved1 + e];
                if (si == INDIRECT_SYMBOL_ABS || si == INDIRECT_SYMBOL_LOCAL ||
                    (si & INDIRECT_SYMBOL_ABS) || si >= st->nsyms) continue;
                if (syms[si].n_un.n_strx >= st->strsize) continue;
                if (strcmp(strs + syms[si].n_un.n_strx, symbol)) continue;
                vm_address_t page = (vm_address_t)&slots[e] & ~(vm_address_t)(getpagesize() - 1);
                if (vm_protect(mach_task_self(), page, getpagesize(), 0,
                               VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY) != KERN_SUCCESS) continue;
                slots[e] = repl;
                if (!strcmp(sg->segname, "__DATA_CONST"))
                    vm_protect(mach_task_self(), page, getpagesize(), 0, VM_PROT_READ);
                changed++;
            }
        }
    }
    return changed;
}

static bool xeenc_has_clflushopt(void) {
    static int cached = -1;
    if (cached < 0) {
        unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
        if (__get_cpuid_max(0, NULL) >= 7) {
            __cpuid_count(7, 0, eax, ebx, ecx, edx);
            cached = (ebx & (1U << 23)) ? 1 : 0;
        } else {
            cached = 0;
        }
    }
    return cached == 1;
}

static void xeenc_clflush_range(const void *ptr, size_t len) {
    if (!ptr || !len) return;
    const uint8_t *p = (const uint8_t *)((uintptr_t)ptr & ~(uintptr_t)63);
    const uint8_t *end = (const uint8_t *)ptr + len;
    if (xeenc_has_clflushopt()) {
        __asm__ volatile("sfence" ::: "memory");
        while (p < end) {
            __asm__ volatile("clflushopt (%0)" :: "r"(p) : "memory");
            p += 64;
        }
        __asm__ volatile("sfence" ::: "memory");
    } else {
        while (p < end) {
            __asm__ volatile("clflush (%0)" :: "r"(p) : "memory");
            p += 64;
        }
        __asm__ volatile("mfence" ::: "memory");
    }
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
    PFN_vkCreateSemaphore  vkCreateSemaphore;
    PFN_vkDestroySemaphore vkDestroySemaphore;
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
    return UINT32_MAX;
}

static uint32_t pick_host_mem_type(uint32_t bits, VkMemoryPropertyFlags pref, bool *out_cached) {
    uint32_t idx = find_mem_type(bits, pref);
    if (idx == UINT32_MAX) {
        idx = find_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    if (idx == UINT32_MAX) {
        idx = find_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    if (idx == UINT32_MAX) idx = 0;
    if (out_cached) *out_cached = (g_vk.mp.memoryTypes[idx].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0;
    return idx;
}

bool xeenc_vk_global_init(void) {
    pthread_mutex_lock(&g_vk.init_lock);
    if (g_vk.inited) { pthread_mutex_unlock(&g_vk.init_lock); return true; }
    if (g_vk.failed) { pthread_mutex_unlock(&g_vk.init_lock); return false; }

    /* Ensure ANV enables video encode if an older ICD was not yet rebuilt with Apple default */
    setenv("ANV_DEBUG", "video-encode", 0);
    /* Keep GuC SLPC clocks responsive across 60Hz intervals and expose BCS copy engine to avoid RCS contention */
    setenv("force_guc_low_latency", "true", 0);
    if (!getenv("XEENC_NO_BCS")) setenv("ANV_QUEUE_OVERRIDE", "b=1", 0);

    /* Sandboxed daemons (e.g. avconferenced) block /tmp and ~/.cache; redirect Mesa runtime/cache to a writable path */
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (!xdg || !*xdg || access(xdg, W_OK | X_OK) != 0) {
        char tmpbuf[PATH_MAX], ucbuf[PATH_MAX];
        const char *cands[5] = { getenv("TMPDIR"), NULL, NULL, "/private/var/tmp/AVConference", "/private/var/tmp" };
        size_t tn = confstr(_CS_DARWIN_USER_TEMP_DIR, tmpbuf, sizeof tmpbuf);
        if (tn > 0 && tn <= sizeof tmpbuf) cands[1] = tmpbuf;
        tn = confstr(_CS_DARWIN_USER_CACHE_DIR, ucbuf, sizeof ucbuf);
        if (tn > 0 && tn <= sizeof ucbuf) cands[2] = ucbuf;
        for (int i = 0; i < 5; i++) {
            if (!cands[i] || !*cands[i]) continue;
            char base[PATH_MAX], sub[PATH_MAX];
            size_t len = strlcpy(base, cands[i], sizeof base);
            if (len == 0 || len >= sizeof base) continue;
            while (len > 1 && base[len - 1] == '/') base[--len] = '\0';
            if (snprintf(sub, sizeof sub, "%s/xdg-runtime", base) < (int)sizeof sub) {
                if ((mkdir(sub, 0700) == 0 || errno == EEXIST) && access(sub, W_OK | X_OK) == 0) {
                    setenv("XDG_RUNTIME_DIR", sub, 1);
                    break;
                }
            }
            if (access(base, W_OK | X_OK) == 0) {
                setenv("XDG_RUNTIME_DIR", base, 1);
                break;
            }
        }
    }
    if (!getenv("MESA_SHADER_CACHE_DISABLE") && !getenv("XDG_CACHE_HOME")) {
        const char *scd = getenv("MESA_SHADER_CACHE_DIR");
        if (!scd || !*scd || access(scd, W_OK | X_OK) != 0) {
            const char *home = getenv("HOME");
            char hcache[512];
            bool cache_ok = false;
            if (home && *home) {
                snprintf(hcache, sizeof(hcache), "%s/.cache", home);
                cache_ok = (access(hcache, W_OK | X_OK) == 0);
            }
            if (!cache_ok) {
                char ucd[1024], dir[1024];
                const size_t n = confstr(_CS_DARWIN_USER_CACHE_DIR, ucd, sizeof(ucd));
                if (n > 0 && n <= sizeof(ucd) && snprintf(dir, sizeof(dir), "%snvmtl-mesa", ucd) < (int)sizeof(dir)) {
                    mkdir(dir, 0700);
                    if (access(dir, W_OK | X_OK) == 0) {
                        setenv("MESA_SHADER_CACHE_DIR", dir, 1);
                        cache_ok = true;
                    }
                }
            }
            if (!cache_ok) setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
        }
    }

    const char *icd_path = getenv("XEENC_INTEL_ICD");
    if (!icd_path || !*icd_path) icd_path = "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib";
    g_vk.icd = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_vk.icd) {
        os_log(OS_LOG_DEFAULT, "xeencvt: dlopen(%s) failed: %{public}s", icd_path, dlerror() ?: "?");
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    g_vk.gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_vk.icd, "vk_icdGetInstanceProcAddr");
    if (!g_vk.gipa) {
        os_log(OS_LOG_DEFAULT, "xeencvt: missing vk_icdGetInstanceProcAddr in %{public}s", icd_path);
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }
    xeenc_rebind_import((const void *)g_vk.gipa, "_sysconf", (void *)xeenc_sysconf);

    PFN_vkCreateInstance create_inst = (PFN_vkCreateInstance)g_vk.gipa(NULL, "vkCreateInstance");
    if (!create_inst) {
        os_log(OS_LOG_DEFAULT, "xeencvt: missing vkCreateInstance");
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    VkApplicationInfo ai = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "XeEncVT",
        .applicationVersion = 1,
        .pEngineName = "XeEncVT",
        .engineVersion = 1,
        .apiVersion = VK_API_VERSION_1_4,
    };
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai };
    VkResult cir = create_inst(&ici, NULL, &g_vk.inst);
    if (cir != VK_SUCCESS || !g_vk.inst) {
        os_log(OS_LOG_DEFAULT, "xeencvt: vkCreateInstance failed -> %d", (int)cir);
        g_vk.inst = VK_NULL_HANDLE;
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

#define GI(name) g_vk.name = (PFN_##name)g_vk.gipa(g_vk.inst, #name)
    PFN_vkEnumeratePhysicalDevices enum_pd = (PFN_vkEnumeratePhysicalDevices)g_vk.gipa(g_vk.inst, "vkEnumeratePhysicalDevices");
    PFN_vkDestroyInstance destroy_inst = (PFN_vkDestroyInstance)g_vk.gipa(g_vk.inst, "vkDestroyInstance");
    PFN_vkGetPhysicalDeviceProperties get_props = (PFN_vkGetPhysicalDeviceProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties get_mp = (PFN_vkGetPhysicalDeviceMemoryProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties get_qfp = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkCreateDevice create_dev = (PFN_vkCreateDevice)g_vk.gipa(g_vk.inst, "vkCreateDevice");
    GI(vkGetPhysicalDeviceVideoCapabilitiesKHR);
    GI(vkGetPhysicalDeviceVideoFormatPropertiesKHR);
    g_vk.gdpa = (PFN_vkGetDeviceProcAddr)g_vk.gipa(g_vk.inst, "vkGetDeviceProcAddr");

    uint32_t pd_cnt = 4;
    VkPhysicalDevice pds[4] = {0};
    VkResult epdr = enum_pd ? enum_pd(g_vk.inst, &pd_cnt, pds) : VK_ERROR_INITIALIZATION_FAILED;
    if ((epdr != VK_SUCCESS && epdr != VK_INCOMPLETE) || pd_cnt == 0) {
        os_log(OS_LOG_DEFAULT, "xeencvt: vkEnumeratePhysicalDevices failed -> %d (cnt=%u)", (int)epdr, pd_cnt);
        if (destroy_inst && g_vk.inst) destroy_inst(g_vk.inst, NULL);
        g_vk.inst = VK_NULL_HANDLE;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }
    for (uint32_t i = 0; i < pd_cnt; i++) {
        VkPhysicalDeviceProperties props;
        get_props(pds[i], &props);
        if (props.vendorID == 0x8086) { g_vk.pd = pds[i]; break; }
    }
    if (!g_vk.pd) {
        os_log(OS_LOG_DEFAULT, "xeencvt: no 0x8086 physical device among %u device(s)", pd_cnt);
        if (destroy_inst && g_vk.inst) destroy_inst(g_vk.inst, NULL);
        g_vk.inst = VK_NULL_HANDLE;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    get_mp(g_vk.pd, &g_vk.mp);

    uint32_t qcnt = 0;
    get_qfp(g_vk.pd, &qcnt, NULL);
    if (qcnt > 16) qcnt = 16;
    VkQueueFamilyProperties qfp[16] = {0};
    get_qfp(g_vk.pd, &qcnt, qfp);

    g_vk.qf_gfx = UINT32_MAX;
    g_vk.qf_vid = UINT32_MAX;
    uint32_t qf_xfer = UINT32_MAX;
    for (uint32_t i = 0; i < qcnt; i++) {
        VkQueueFlags fl = qfp[i].queueFlags;
        if (qf_xfer == UINT32_MAX && (fl & VK_QUEUE_TRANSFER_BIT) &&
            !(fl & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) qf_xfer = i;
        if (g_vk.qf_gfx == UINT32_MAX && (fl & VK_QUEUE_GRAPHICS_BIT)) g_vk.qf_gfx = i;
        if (g_vk.qf_vid == UINT32_MAX && (fl & VK_QUEUE_VIDEO_ENCODE_BIT_KHR)) g_vk.qf_vid = i;
    }
    if (qf_xfer != UINT32_MAX && !getenv("XEENC_NO_BCS")) g_vk.qf_gfx = qf_xfer;
    if (g_vk.qf_gfx == UINT32_MAX || g_vk.qf_vid == UINT32_MAX) {
        os_log(OS_LOG_DEFAULT, "xeencvt: missing required queues (qf_gfx=%u qf_vid=%u)", g_vk.qf_gfx, g_vk.qf_vid);
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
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
    VkResult cdr = create_dev(g_vk.pd, &dci, NULL, &g_vk.dev);
    if (cdr != VK_SUCCESS || !g_vk.dev) {
        os_log(OS_LOG_DEFAULT, "xeencvt: vkCreateDevice failed -> %d (qf_gfx=%u qf_vid=%u)", (int)cdr, g_vk.qf_gfx, g_vk.qf_vid);
        g_vk.dev = VK_NULL_HANDLE;
        g_vk.failed = true;
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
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
    GD(vkCreateFence); GD(vkDestroyFence); GD(vkResetFences); GD(vkWaitForFences);
    GD(vkCreateSemaphore); GD(vkDestroySemaphore); GD(vkQueueSubmit);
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

    VkImage        dpb_img[2];
    VkDeviceMemory dpb_mem[2];
    VkImageView    dpb_view[2];

    VkBuffer       stg_buf;
    VkDeviceMemory stg_mem;
    void          *stg_map;
    size_t         stg_cap;
    bool           stg_cached;

    VkBuffer       bs_buf;
    VkDeviceMemory bs_mem;
    void          *bs_map;
    size_t         bs_cap;
    bool           bs_cached;

    VkQueryPool     qpool;
    VkCommandPool   gfx_cp;
    VkCommandBuffer gfx_cb;
    VkFence         gfx_fence;
    VkSemaphore     upload_sem;

    VkCommandPool   vid_cp;
    VkCommandBuffer vid_cb;
    VkFence         vid_fence;

    bool     dpb_inited;
    bool     use_aqp;
    bool     rc_dirty;
    int32_t  rc_last_bitrate;
    float    aqp_qp;
    double   aqp_vbv_bits;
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
                           VkMemoryPropertyFlags pref_flags,
                           VkBuffer *out_b, VkDeviceMemory *out_m, void **out_map, bool *out_cached) {
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = pnext, .size = sz, .usage = usage };
    if (g_vk.vkCreateBuffer(g_vk.dev, &bci, NULL, out_b) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    g_vk.vkGetBufferMemoryRequirements(g_vk.dev, *out_b, &mr);
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = pick_host_mem_type(mr.memoryTypeBits, pref_flags, out_cached),
    };
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, out_m) != VK_SUCCESS) return false;
    if (g_vk.vkBindBufferMemory(g_vk.dev, *out_b, *out_m, 0) != VK_SUCCESS) return false;
    if (g_vk.vkMapMemory(g_vk.dev, *out_m, 0, sz, 0, out_map) != VK_SUCCESS) return false;
    return true;
}

static bool xeenc_pick_aqp(const XeEncVkConfig *cfg) {
    const char *rc = getenv("XEENC_RC");
    if (rc && strcasecmp(rc, "brc") == 0) return false;
    if (rc && strcasecmp(rc, "cqp") == 0) return false;
    if (rc && strcasecmp(rc, "aqp") == 0) return cfg->bitrate > 0;
    return cfg->real_time && cfg->bitrate > 0;
}

static int32_t xeenc_eff_bitrate(int32_t bitrate, int32_t max_bitrate) {
    int32_t eff = bitrate;
    if (max_bitrate > 0 && (eff <= 0 || max_bitrate < eff)) eff = max_bitrate;
    return eff;
}

static void xeenc_aqp_bounds(uint32_t w, uint32_t h, float *out_min_qp, float *out_idle_floor) {
    bool hi_res = ((uint64_t)w * (uint64_t)h) > 2100000ULL; /* > 1080p */
    if (out_min_qp) *out_min_qp = hi_res ? 22.0f : 20.0f;
    if (out_idle_floor) *out_idle_floor = hi_res ? 24.5f : 22.5f;
}

static float xeenc_init_aqp(const XeEncVkConfig *cfg) {
    if (cfg->bitrate <= 0) return (float)(cfg->qp > 0 ? cfg->qp : 26);
    double px = (double)cfg->width * (double)cfg->height;
    double mbps = (double)cfg->bitrate / 1e6;
    double norm = (px > 0.0) ? (mbps * (2073600.0 / px)) : mbps;
    float qp = 28.0f;
    if (norm >= 18.0) qp = 24.0f;
    else if (norm >= 12.0) qp = 26.0f;
    else if (norm >= 7.0) qp = 29.0f;
    else if (norm >= 3.5) qp = 32.0f;
    else qp = 35.0f;
    float idle_floor = 22.5f;
    xeenc_aqp_bounds((uint32_t)cfg->width, (uint32_t)cfg->height, NULL, &idle_floor);
    if (qp < idle_floor) qp = idle_floor;
    return qp;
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
    s->use_aqp = xeenc_pick_aqp(cfg);
    s->aqp_qp = xeenc_init_aqp(cfg);
    s->rc_last_bitrate = xeenc_eff_bitrate(cfg->bitrate, cfg->max_bitrate);
    s->rc_dirty = !s->use_aqp;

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
    bool has_vui = true;
    if (!cfg->is_hevc) {
        bool crop = (s->coded_w != (uint32_t)cfg->width) || (s->coded_h != (uint32_t)cfg->height);
        StdVideoH264SequenceParameterSetVui vui = {
            .flags = {
                .video_signal_type_present_flag = (cfg->full_range || has_colour) ? 1U : 0U,
                .video_full_range_flag = cfg->full_range ? 1U : 0U,
                .color_description_present_flag = has_colour ? 1U : 0U,
                .bitstream_restriction_flag = 1U,
            },
            .video_format = 5,
            .colour_primaries = (uint8_t)(cfg->colour[0] ? cfg->colour[0] : 2),
            .transfer_characteristics = (uint8_t)(cfg->colour[1] ? cfg->colour[1] : 2),
            .matrix_coefficients = (uint8_t)(cfg->colour[2] ? cfg->colour[2] : 2),
            .max_num_reorder_frames = 0U,
            .max_dec_frame_buffering = 1U,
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
            .log2_max_frame_num_minus4 = 4,
            .log2_max_pic_order_cnt_lsb_minus4 = 4,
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

    ici.arrayLayers = 1;
    ici.usage = VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.subresourceRange.layerCount = 1;
    for (uint32_t i = 0; i < 2; i++) {
        if (g_vk.vkCreateImage(g_vk.dev, &ici, NULL, &s->dpb_img[i]) != VK_SUCCESS) goto fail;
        g_vk.vkGetImageMemoryRequirements(g_vk.dev, s->dpb_img[i], &mr);
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = find_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, &s->dpb_mem[i]) != VK_SUCCESS) goto fail;
        if (g_vk.vkBindImageMemory(g_vk.dev, s->dpb_img[i], s->dpb_mem[i], 0) != VK_SUCCESS) goto fail;
        ivci.image = s->dpb_img[i];
        if (g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &s->dpb_view[i]) != VK_SUCCESS) goto fail;
    }

    size_t pxb = cfg->is_10bit ? 2U : 1U;
    s->stg_cap = (size_t)s->coded_w * s->coded_h * 3U / 2U * pxb;
    if (!alloc_host_buf(s->stg_cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, NULL,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                        &s->stg_buf, &s->stg_mem, &s->stg_map, &s->stg_cached)) goto fail;

    size_t min_bs = (size_t)s->coded_w * s->coded_h * 2U;
    if (min_bs < 1024U * 1024U) min_bs = 1024U * 1024U;
    s->bs_cap = (min_bs + 4095U) & ~(size_t)4095U;
    if (!alloc_host_buf(s->bs_cap, VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR, &s->prof_list,
                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                        &s->bs_buf, &s->bs_mem, &s->bs_map, &s->bs_cached)) goto fail;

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
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    if (g_vk.vkCreateSemaphore(g_vk.dev, &sci, NULL, &s->upload_sem) != VK_SUCCESS) goto fail;

    return s;

fail:
    xeenc_vk_session_destroy(s);
    return NULL;
}

void xeenc_vk_session_destroy(XeEncVkSession *s) {
    if (!s) return;
    if (s->upload_sem) g_vk.vkDestroySemaphore(g_vk.dev, s->upload_sem, NULL);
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
    for (uint32_t i = 0; i < 2; i++) {
        if (s->dpb_view[i]) g_vk.vkDestroyImageView(g_vk.dev, s->dpb_view[i], NULL);
        if (s->dpb_img[i]) g_vk.vkDestroyImage(g_vk.dev, s->dpb_img[i], NULL);
        if (s->dpb_mem[i]) g_vk.vkFreeMemory(g_vk.dev, s->dpb_mem[i], NULL);
    }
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
    int32_t old_eff = s->rc_last_bitrate > 0 ? s->rc_last_bitrate : xeenc_eff_bitrate(s->cfg.bitrate, s->cfg.max_bitrate);
    bool mode_changed = (s->cfg.cbr != cbr) || ((s->cfg.bitrate > 0) != (bitrate > 0)) ||
                        (s->cfg.qp != qp) || (s->cfg.fps != fps);
    int32_t base_br = s->rc_last_bitrate > 0 ? s->rc_last_bitrate : s->cfg.bitrate;
    bool br_drop = (base_br > 0 && bitrate > 0 && bitrate < base_br);
    bool max_drop = (s->cfg.max_bitrate > 0 && max_bitrate > 0 && max_bitrate < s->cfg.max_bitrate);
    bool br_major_up = (base_br <= 0) ? (bitrate > 0) : (bitrate > base_br && (int64_t)(bitrate - base_br) * 5 >= (int64_t)base_br);
    s->cfg.bitrate = bitrate;
    s->cfg.max_bitrate = max_bitrate;
    s->cfg.cbr = cbr;
    s->cfg.qp = qp;
    s->cfg.fps = fps;
    int32_t new_eff = xeenc_eff_bitrate(bitrate, max_bitrate);
    if (s->use_aqp) {
        if (old_eff > 0 && new_eff > 0 && new_eff < old_eff) {
            float bump = 6.0f * log2f((float)old_eff / (float)new_eff);
            if (bump < 0.5f) bump = 0.5f;
            if (bump > 8.0f) bump = 8.0f;
            s->aqp_qp += bump;
            if (s->aqp_qp > 44.0f) s->aqp_qp = 44.0f;
            if (s->aqp_vbv_bits < 0.0) s->aqp_vbv_bits = 0.0;
        }
        if (new_eff > 0) s->rc_last_bitrate = new_eff;
    } else if (mode_changed || br_drop || max_drop || br_major_up) {
        s->rc_dirty = true;
    }
}

static bool copy_pb_to_staging(XeEncVkSession *s, CVPixelBufferRef pb) {
    OSType pfmt = CVPixelBufferGetPixelFormatType(pb);
    uint32_t w = (uint32_t)CVPixelBufferGetWidth(pb);
    uint32_t h = (uint32_t)CVPixelBufferGetHeight(pb);
    if (w > s->coded_w) w = s->coded_w;
    if (h > s->coded_h) h = s->coded_h;
    if (w < 2U || h < 2U) return false;

    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return false;

    size_t pxb = s->cfg.is_10bit ? 2U : 1U;
    size_t cw = s->coded_w, ch = s->coded_h;
    size_t y_plane_sz = cw * ch * pxb;

    if (pfmt == kCVPixelFormatType_32BGRA && !s->cfg.is_10bit) {
        const uint8_t *src = (const uint8_t *)CVPixelBufferGetBaseAddress(pb);
        size_t sstride = CVPixelBufferGetBytesPerRow(pb);
        uint8_t *dy = (uint8_t *)s->stg_map;
        uint8_t *duv = dy + y_plane_sz;
        if (!src || sstride < (size_t)w * 4U) { CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly); return false; }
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
        bool fmt_ok = s->cfg.is_10bit
            ? (pfmt == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || pfmt == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange)
            : (pfmt == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange || pfmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
        if (!fmt_ok) { CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly); return false; }
        const uint8_t *src_y = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
        const uint8_t *src_uv = (const uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
        size_t sy_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
        size_t suv_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
        size_t row_bytes = (size_t)w * pxb;
        size_t sy_h = CVPixelBufferGetHeightOfPlane(pb, 0);
        size_t suv_h = CVPixelBufferGetHeightOfPlane(pb, 1);
        uint32_t uv_h = h / 2U, uv_ch = (uint32_t)(ch / 2U);
        if (!src_y || !src_uv || sy_stride < row_bytes || suv_stride < row_bytes ||
            h > sy_h || uv_h > suv_h) {
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            return false;
        }

        size_t pad_bytes = (cw - w) * pxb;
        uint8_t *dy = (uint8_t *)s->stg_map;
        uint8_t *duv = dy + y_plane_sz;
        const bool is10 = s->cfg.is_10bit;
        if (ch >= 64U) {
            const size_t bands = 8;
            dispatch_queue_t dq = dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
            dispatch_apply(bands, dq, ^(size_t band) {
                uint32_t y0 = (uint32_t)((ch * band) / bands);
                uint32_t y1 = (uint32_t)((ch * (band + 1)) / bands);
                for (uint32_t r = y0; r < y1; r++) {
                    uint32_t sr = (r < h) ? r : (h - 1U);
                    uint8_t *dst = dy + (size_t)r * cw * pxb;
                    memcpy(dst, src_y + (size_t)sr * sy_stride, row_bytes);
                    if (pad_bytes) {
                        if (is10) {
                            uint16_t *p16 = (uint16_t *)(dst + row_bytes);
                            uint16_t lv = ((const uint16_t *)(dst + row_bytes))[-1];
                            for (size_t i = 0; i < pad_bytes / 2U; i++) p16[i] = lv;
                        } else {
                            memset(dst + row_bytes, dst[row_bytes - 1], pad_bytes);
                        }
                    }
                }
                uint32_t u0 = (uint32_t)((uv_ch * band) / bands);
                uint32_t u1 = (uint32_t)((uv_ch * (band + 1)) / bands);
                for (uint32_t r = u0; r < u1; r++) {
                    uint32_t sr = (r < uv_h) ? r : (uv_h - 1U);
                    uint8_t *dst = duv + (size_t)r * cw * pxb;
                    memcpy(dst, src_uv + (size_t)sr * suv_stride, row_bytes);
                    if (pad_bytes) {
                        if (is10) {
                            uint16_t *p16 = (uint16_t *)(dst + row_bytes);
                            for (size_t i = 0; i < pad_bytes / 2U; i++) p16[i] = 0x8000U;
                        } else {
                            memset(dst + row_bytes, 0x80, pad_bytes);
                        }
                    }
                }
            });
        } else {
            for (uint32_t r = 0; r < ch; r++) {
                uint32_t sr = (r < h) ? r : (h - 1U);
                uint8_t *dst = dy + (size_t)r * cw * pxb;
                memcpy(dst, src_y + (size_t)sr * sy_stride, row_bytes);
                if (pad_bytes) {
                    if (is10) {
                        uint16_t *p16 = (uint16_t *)(dst + row_bytes);
                        uint16_t lv = ((const uint16_t *)(dst + row_bytes))[-1];
                        for (size_t i = 0; i < pad_bytes / 2U; i++) p16[i] = lv;
                    } else {
                        memset(dst + row_bytes, dst[row_bytes - 1], pad_bytes);
                    }
                }
            }
            for (uint32_t r = 0; r < uv_ch; r++) {
                uint32_t sr = (r < uv_h) ? r : (uv_h - 1U);
                uint8_t *dst = duv + (size_t)r * cw * pxb;
                memcpy(dst, src_uv + (size_t)sr * suv_stride, row_bytes);
                if (pad_bytes) {
                    if (is10) {
                        uint16_t *p16 = (uint16_t *)(dst + row_bytes);
                        for (size_t i = 0; i < pad_bytes / 2U; i++) p16[i] = 0x8000U;
                    } else {
                        memset(dst + row_bytes, 0x80, pad_bytes);
                    }
                }
            }
        }
    } else {
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        return false;
    }

    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    if (s->stg_cached) xeenc_clflush_range(s->stg_map, s->stg_cap);
    return true;
}

bool xeenc_vk_encode_frame(XeEncVkSession *s, CVPixelBufferRef pb, bool force_idr,
                           bool *out_is_idr, const uint8_t **out_data, size_t *out_size) {
    if (!s || !pb) return false;
    if (!copy_pb_to_staging(s, pb)) return false;

    size_t pxb = s->cfg.is_10bit ? 2U : 1U;
    size_t y_plane_sz = (size_t)s->coded_w * s->coded_h * pxb;

    /* Upload staging -> src_img on dedicated BCS copy queue, pipelined into vid_cb via upload_sem */
    pthread_mutex_lock(&g_vk.gfx_q_lock);
    g_vk.vkResetCommandPool(g_vk.dev, s->gfx_cp, 0);
    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    g_vk.vkBeginCommandBuffer(s->gfx_cb, &cbbi);

    VkImageMemoryBarrier bar_src = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s->src_img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    g_vk.vkCmdPipelineBarrier(s->gfx_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, NULL, 0, NULL, 1U, &bar_src);

    VkBufferImageCopy copies[2] = {
        { .bufferOffset = 0, .imageSubresource = { VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1 }, .imageExtent = { s->coded_w, s->coded_h, 1 } },
        { .bufferOffset = y_plane_sz, .imageSubresource = { VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1 }, .imageExtent = { s->coded_w / 2U, s->coded_h / 2U, 1 } },
    };
    g_vk.vkCmdCopyBufferToImage(s->gfx_cb, s->stg_buf, s->src_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 2, copies);
    VkMemoryBarrier xfer_done = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = 0,
    };
    g_vk.vkCmdPipelineBarrier(s->gfx_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                              0, 1U, &xfer_done, 0, NULL, 0, NULL);
    g_vk.vkEndCommandBuffer(s->gfx_cb);
    VkSubmitInfo si_g = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &s->gfx_cb,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &s->upload_sem,
    };
    VkResult gr = g_vk.vkQueueSubmit(g_vk.q_gfx, 1, &si_g, VK_NULL_HANDLE);
    pthread_mutex_unlock(&g_vk.gfx_q_lock);
    if (gr != VK_SUCCESS) return false;

    uint32_t idr_per = (s->cfg.idr_period > 0) ? (uint32_t)s->cfg.idr_period : 0U;
    uint32_t rc_gop = idr_per;
    if (rc_gop == 0 || rc_gop > 300U) rc_gop = (uint32_t)(s->cfg.fps > 0 ? s->cfg.fps * 2 : 120);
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
    g_vk.vkCmdPipelineBarrier(s->vid_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                              0, 0, NULL, 0, NULL, 1U, &to_enc);
    if (!s->dpb_inited) {
        VkImageMemoryBarrier bar_dpb[2] = {
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = s->dpb_img[0],
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            },
            {
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = s->dpb_img[1],
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            },
        };
        g_vk.vkCmdPipelineBarrier(s->vid_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                  0, 0, NULL, 0, NULL, 2U, bar_dpb);
        s->dpb_inited = true;
    }

    VkVideoPictureResourceInfoKHR src_res = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
        .codedOffset = { 0, 0 }, .codedExtent = { s->coded_w, s->coded_h },
        .baseArrayLayer = 0, .imageViewBinding = s->src_view,
    };
    VkVideoPictureResourceInfoKHR dpb_res[2] = {
        { .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = { s->coded_w, s->coded_h }, .baseArrayLayer = 0, .imageViewBinding = s->dpb_view[dst_slot] },
        { .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR, .codedExtent = { s->coded_w, s->coded_h }, .baseArrayLayer = 0, .imageViewBinding = s->dpb_view[ref_slot] },
    };

    VkVideoEncodeRateControlModeFlagBitsKHR rc_mode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
    const char *rc_env = getenv("XEENC_RC");
    bool force_cqp = (rc_env && strcasecmp(rc_env, "cqp") == 0);
    if (!s->use_aqp && !force_cqp && s->cfg.bitrate > 0) {
        rc_mode = s->cfg.cbr ? VK_VIDEO_ENCODE_RATE_CONTROL_MODE_CBR_BIT_KHR : VK_VIDEO_ENCODE_RATE_CONTROL_MODE_VBR_BIT_KHR;
    }
    int32_t frame_qp = s->cfg.qp;
    if (s->use_aqp) {
        float min_qp = 20.0f;
        xeenc_aqp_bounds(s->coded_w, s->coded_h, &min_qp, NULL);
        int32_t q = (int32_t)lroundf(s->aqp_qp) + (is_idr ? 4 : 0);
        if (q < (int32_t)min_qp) q = (int32_t)min_qp;
        if (q > 46) q = 46;
        frame_qp = q;
    }
    uint64_t avg_br = (uint64_t)(s->cfg.bitrate > 0 ? s->cfg.bitrate : 0);
    uint64_t max_br = (uint64_t)(s->cfg.max_bitrate > s->cfg.bitrate ? s->cfg.max_bitrate : (avg_br + avg_br / 4U));

    VkVideoEncodeH264RateControlLayerInfoKHR h264_rcl = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_RATE_CONTROL_LAYER_INFO_KHR,
        .useMinQp = VK_TRUE, .minQp = { 26, 22, 22 },
        .useMaxQp = VK_TRUE, .maxQp = { 48, 48, 48 },
    };
    VkVideoEncodeH265RateControlLayerInfoKHR h265_rcl = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_LAYER_INFO_KHR,
        .useMinQp = VK_TRUE, .minQp = { 24, 20, 20 },
        .useMaxQp = VK_TRUE, .maxQp = { 48, 48, 48 },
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
        .gopFrameCount = rc_gop, .idrPeriod = rc_gop, .temporalLayerCount = 1,
    };
    VkVideoEncodeH265RateControlInfoKHR h265_rc = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_RATE_CONTROL_INFO_KHR,
        .flags = VK_VIDEO_ENCODE_H265_RATE_CONTROL_REGULAR_GOP_BIT_KHR,
        .gopFrameCount = rc_gop, .idrPeriod = rc_gop, .subLayerCount = 1,
    };
    VkVideoEncodeRateControlInfoKHR rc_info = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR,
        .pNext = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR)
                     ? ((!s->cfg.is_hevc) ? (const void *)&h264_rc : (const void *)&h265_rc)
                     : NULL,
        .rateControlMode = rc_mode,
        .virtualBufferSizeInMs = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) ? 100U : 0U,
        .initialVirtualBufferSizeInMs = (rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) ? 50U : 0U,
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
        uint32_t h264_fn = s->frame_num & 0xFFU;
        uint32_t prev_h264_fn = (s->frame_num - 1U) & 0xFFU;
        int32_t h264_poc = s->poc & 0xFF;
        int32_t prev_h264_poc = (s->poc - 2) & 0xFF;
        st.h264.r_dst = (StdVideoEncodeH264ReferenceInfo){
            .primary_pic_type = is_idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR : STD_VIDEO_H264_PICTURE_TYPE_P,
            .FrameNum = h264_fn, .PicOrderCnt = h264_poc,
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
                .FrameNum = prev_h264_fn, .PicOrderCnt = prev_h264_poc,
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

        memset(st.h264.rli.RefPicList0, STD_VIDEO_H264_NO_REFERENCE_PICTURE, sizeof(st.h264.rli.RefPicList0));
        memset(st.h264.rli.RefPicList1, STD_VIDEO_H264_NO_REFERENCE_PICTURE, sizeof(st.h264.rli.RefPicList1));
        st.h264.rli.num_ref_idx_l0_active_minus1 = 0;
        st.h264.rli.RefPicList0[0] = (uint8_t)ref_slot;
        st.h264.sh = (StdVideoEncodeH264SliceHeader){
            .slice_type = is_idr ? STD_VIDEO_H264_SLICE_TYPE_I : STD_VIDEO_H264_SLICE_TYPE_P,
            .cabac_init_idc = 0,
        };
        st.h264.nalu = (VkVideoEncodeH264NaluSliceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_NALU_SLICE_INFO_KHR,
            .constantQp = frame_qp, .pStdSliceHeader = &st.h264.sh,
        };
        st.h264.sp = (StdVideoEncodeH264PictureInfo){
            .flags = { .IdrPicFlag = is_idr ? 1U : 0U, .is_reference = 1U },
            .seq_parameter_set_id = 0, .pic_parameter_set_id = 0,
            .idr_pic_id = is_idr ? s->idr_id : 0U,
            .primary_pic_type = is_idr ? STD_VIDEO_H264_PICTURE_TYPE_IDR : STD_VIDEO_H264_PICTURE_TYPE_P,
            .frame_num = h264_fn, .PicOrderCnt = h264_poc,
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

        memset(st.h265.rli.RefPicList0, STD_VIDEO_H265_NO_REFERENCE_PICTURE, sizeof(st.h265.rli.RefPicList0));
        memset(st.h265.rli.RefPicList1, STD_VIDEO_H265_NO_REFERENCE_PICTURE, sizeof(st.h265.rli.RefPicList1));
        st.h265.rli.num_ref_idx_l0_active_minus1 = 0;
        st.h265.rli.RefPicList0[0] = (uint8_t)ref_slot;
        st.h265.ssh = (StdVideoEncodeH265SliceSegmentHeader){
            .flags = { .first_slice_segment_in_pic_flag = 1 },
            .slice_type = is_idr ? STD_VIDEO_H265_SLICE_TYPE_I : STD_VIDEO_H265_SLICE_TYPE_P,
            .MaxNumMergeCand = 5,
        };
        st.h265.nalu = (VkVideoEncodeH265NaluSliceSegmentInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_NALU_SLICE_SEGMENT_INFO_KHR,
            .constantQp = frame_qp, .pStdSliceSegmentHeader = &st.h265.ssh,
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

    if (!s->use_aqp && (s->frame_idx == 0 || s->rc_dirty)) {
        VkVideoCodingControlFlagsKHR cflags = VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
        if (s->frame_idx == 0 || (s->rc_dirty && rc_mode != VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR)) {
            cflags |= VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR;
        }
        VkVideoCodingControlInfoKHR vcci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .pNext = &rc_info, .flags = cflags,
        };
        g_vk.vkCmdControlVideoCodingKHR(s->vid_cb, &vcci);
        s->rc_dirty = false;
        s->rc_last_bitrate = s->cfg.bitrate;
    } else if (s->use_aqp && s->frame_idx == 0) {
        VkVideoCodingControlInfoKHR vcci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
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

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si_v = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &s->upload_sem,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &s->vid_cb,
    };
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
    if (s->bs_cached) xeenc_clflush_range(bs_ptr, (size_t)qr[1]);

    if (s->use_aqp) {
        float min_qp = 20.0f, idle_floor = 22.5f;
        xeenc_aqp_bounds(s->coded_w, s->coded_h, &min_qp, &idle_floor);
        int32_t eff_br = xeenc_eff_bitrate(s->cfg.bitrate, s->cfg.max_bitrate);
        double fps = (s->cfg.fps > 0) ? (double)s->cfg.fps : 60.0;
        double target_bits = (eff_br > 0) ? ((double)eff_br / fps) : 200000.0;
        if (target_bits < 16000.0) target_bits = 16000.0;
        double frame_bits = (double)qr[1] * 8.0;
        double vbv_cap = target_bits * 3.0;
        double credit_floor = -target_bits * 1.5;
        s->aqp_vbv_bits += frame_bits - target_bits;
        if (s->aqp_vbv_bits < credit_floor) s->aqp_vbv_bits = credit_floor;
        if (s->aqp_vbv_bits > vbv_cap * 2.0) s->aqp_vbv_bits = vbv_cap * 2.0;

        float delta = 0.0f;
        if (frame_bits > target_bits * 2.5) {
            delta = 4.5f;
        } else if (frame_bits > target_bits * 1.65 || s->aqp_vbv_bits > vbv_cap * 0.80) {
            delta = 2.5f;
        } else if (frame_bits > target_bits * 1.25 || s->aqp_vbv_bits > vbv_cap * 0.35) {
            delta = 1.0f;
        } else if (frame_bits > target_bits * 1.08 || s->aqp_vbv_bits > vbv_cap * 0.15) {
            delta = 0.4f;
        } else if (frame_bits < target_bits * 0.25) {
            /* Static/cursor-only frame: settle back down to idle_floor quickly, but never dive below idle_floor */
            if (s->aqp_qp > idle_floor) {
                delta = (s->aqp_qp > idle_floor + 2.0f) ? -1.8f : -0.8f;
                if (s->aqp_qp + delta < idle_floor) delta = idle_floor - s->aqp_qp;
            }
        } else if (frame_bits < target_bits * 0.65 && s->aqp_vbv_bits < 0.0) {
            delta = -0.8f;
        } else if (frame_bits < target_bits * 0.85 && s->aqp_vbv_bits <= 0.0) {
            delta = -0.35f;
        }

        s->aqp_qp += delta;
        if (s->aqp_qp < min_qp) s->aqp_qp = min_qp;
        if (s->aqp_qp > 44.0f) s->aqp_qp = 44.0f;
    }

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
