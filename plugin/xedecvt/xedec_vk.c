/*
 * Intel Xe Vulkan Video Decode backend implementation.
 * Copyright (c) 2026 KSLengYu
 * SPDX-License-Identifier: MIT OR BSD-2-Clause
 */
#include "xedec_vk.h"
#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Sandboxed apps/daemons block sysctl hw.memsize; fall back to Mach host_info so ANV sees physical memory. */
static long xedec_sysconf(int name) {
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

static int xedec_rebind_import(const void *inside, const char *symbol, void *repl) {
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

static void xedec_ensure_xdg_and_cache(void) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (!xdg || !*xdg || access(xdg, W_OK | X_OK) != 0) {
        char tmpbuf[PATH_MAX], ucbuf[PATH_MAX];
        const char *cands[4] = { getenv("TMPDIR"), NULL, NULL, "/tmp" };
        size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, tmpbuf, sizeof(tmpbuf));
        if (n > 0 && n <= sizeof(tmpbuf)) cands[1] = tmpbuf;
        n = confstr(_CS_DARWIN_USER_CACHE_DIR, ucbuf, sizeof(ucbuf));
        if (n > 0 && n <= sizeof(ucbuf)) cands[2] = ucbuf;
        for (int i = 0; i < 4; i++) {
            if (!cands[i] || !*cands[i]) continue;
            char base[PATH_MAX], sub[PATH_MAX];
            size_t len = strlcpy(base, cands[i], sizeof(base));
            if (len == 0 || len >= sizeof(base)) continue;
            while (len > 1 && base[len - 1] == '/') base[--len] = '\0';
            if (snprintf(sub, sizeof(sub), "%s/xdg-runtime", base) < (int)sizeof(sub)) {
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
            bool cache_ok = false;
            if (home && *home) {
                char hcache[PATH_MAX];
                if (snprintf(hcache, sizeof(hcache), "%s/.cache", home) < (int)sizeof(hcache)) {
                    cache_ok = (access(hcache, W_OK | X_OK) == 0) ||
                               ((mkdir(hcache, 0700) == 0 || errno == EEXIST) && access(hcache, W_OK | X_OK) == 0);
                }
            }
            if (!cache_ok) {
                char ucd[PATH_MAX], dir[PATH_MAX];
                size_t n = confstr(_CS_DARWIN_USER_CACHE_DIR, ucd, sizeof(ucd));
                if (n > 0 && n <= sizeof(ucd) && snprintf(dir, sizeof(dir), "%snvmtl-mesa", ucd) < (int)sizeof(dir)) {
                    if ((mkdir(dir, 0700) == 0 || errno == EEXIST) && access(dir, W_OK | X_OK) == 0) {
                        setenv("MESA_SHADER_CACHE_DIR", dir, 1);
                        cache_ok = true;
                    }
                }
            }
            if (!cache_ok) {
                const char *tmp = getenv("TMPDIR");
                if (tmp && *tmp) {
                    char tbase[PATH_MAX], dir[PATH_MAX];
                    size_t len = strlcpy(tbase, tmp, sizeof(tbase));
                    if (len > 0 && len < sizeof(tbase)) {
                        while (len > 1 && tbase[len - 1] == '/') tbase[--len] = '\0';
                        if (snprintf(dir, sizeof(dir), "%s/mesa_shader_cache", tbase) < (int)sizeof(dir)) {
                            if ((mkdir(dir, 0700) == 0 || errno == EEXIST) && access(dir, W_OK | X_OK) == 0) {
                                setenv("MESA_SHADER_CACHE_DIR", dir, 1);
                                cache_ok = true;
                            }
                        }
                    }
                }
            }
            if (!cache_ok) setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
        }
    }
}

static bool xedec_rb_clflush_enabled(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("XEDEC_CLFLUSH");
        on = (e && !strcmp(e, "1")) ? 1 : 0;
    }
    return on == 1;
}

static void xedec_clflush_range(const void *ptr, size_t len) {
    const uint8_t *p = (const uint8_t *)((uintptr_t)ptr & ~(uintptr_t)63);
    const uint8_t *end = (const uint8_t *)ptr + len;
    __asm__ volatile("mfence" ::: "memory");
    while (p < end) {
        __asm__ volatile("clflushopt (%0)" :: "r"(p) : "memory");
        p += 64;
    }
    __asm__ volatile("mfence" ::: "memory");
}

typedef struct {
    bool                 inited;
    bool                 ok;
    pthread_mutex_t      init_lock;
    pthread_mutex_t      vid_q_lock;
    pthread_mutex_t      gfx_q_lock;
    void                *icd_handle;
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr   gdpa;
    VkInstance           inst;
    VkPhysicalDevice     pd;
    VkPhysicalDeviceMemoryProperties mem_props;
    VkDevice             dev;
    uint32_t             qf_gfx;
    uint32_t             qf_vid;
    VkQueue              q_gfx;
    VkQueue              q_vid;

    /* Core Vulkan fn pointers */
    PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR       vkGetPhysicalDeviceVideoCapabilitiesKHR;
    PFN_vkGetPhysicalDeviceVideoFormatPropertiesKHR   vkGetPhysicalDeviceVideoFormatPropertiesKHR;
    PFN_vkCreateBuffer                                vkCreateBuffer;
    PFN_vkDestroyBuffer                               vkDestroyBuffer;
    PFN_vkGetBufferMemoryRequirements                 vkGetBufferMemoryRequirements;
    PFN_vkAllocateMemory                              vkAllocateMemory;
    PFN_vkFreeMemory                                  vkFreeMemory;
    PFN_vkBindBufferMemory                            vkBindBufferMemory;
    PFN_vkMapMemory                                   vkMapMemory;
    PFN_vkUnmapMemory                                 vkUnmapMemory;
    PFN_vkCreateImage                                 vkCreateImage;
    PFN_vkDestroyImage                                vkDestroyImage;
    PFN_vkGetImageMemoryRequirements2                 vkGetImageMemoryRequirements2;
    PFN_vkBindImageMemory2                            vkBindImageMemory2;
    PFN_vkCreateImageView                             vkCreateImageView;
    PFN_vkDestroyImageView                            vkDestroyImageView;
    PFN_vkCreateCommandPool                           vkCreateCommandPool;
    PFN_vkDestroyCommandPool                          vkDestroyCommandPool;
    PFN_vkAllocateCommandBuffers                      vkAllocateCommandBuffers;
    PFN_vkResetCommandPool                            vkResetCommandPool;
    PFN_vkBeginCommandBuffer                          vkBeginCommandBuffer;
    PFN_vkEndCommandBuffer                            vkEndCommandBuffer;
    PFN_vkCreateFence                                 vkCreateFence;
    PFN_vkDestroyFence                                vkDestroyFence;
    PFN_vkResetFences                                 vkResetFences;
    PFN_vkWaitForFences                               vkWaitForFences;
    PFN_vkQueueSubmit                                 vkQueueSubmit;
    PFN_vkCmdPipelineBarrier                          vkCmdPipelineBarrier;
    PFN_vkCmdCopyImageToBuffer                        vkCmdCopyImageToBuffer;
    PFN_vkCreateVideoSessionKHR                       vkCreateVideoSessionKHR;
    PFN_vkDestroyVideoSessionKHR                      vkDestroyVideoSessionKHR;
    PFN_vkGetVideoSessionMemoryRequirementsKHR        vkGetVideoSessionMemoryRequirementsKHR;
    PFN_vkBindVideoSessionMemoryKHR                   vkBindVideoSessionMemoryKHR;
    PFN_vkCreateVideoSessionParametersKHR             vkCreateVideoSessionParametersKHR;
    PFN_vkDestroyVideoSessionParametersKHR            vkDestroyVideoSessionParametersKHR;
    PFN_vkCmdBeginVideoCodingKHR                      vkCmdBeginVideoCodingKHR;
    PFN_vkCmdEndVideoCodingKHR                        vkCmdEndVideoCodingKHR;
    PFN_vkCmdControlVideoCodingKHR                    vkCmdControlVideoCodingKHR;
    PFN_vkCmdDecodeVideoKHR                           vkCmdDecodeVideoKHR;
} XeVkCtx;

static XeVkCtx g_vk = {
    .init_lock  = PTHREAD_MUTEX_INITIALIZER,
    .vid_q_lock = PTHREAD_MUTEX_INITIALIZER,
    .gfx_q_lock = PTHREAD_MUTEX_INITIALIZER,
};

static uint32_t find_mem_type_exact(uint32_t type_bits, VkMemoryPropertyFlags req) {
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; i++) {
        if ((type_bits & (1U << i)) &&
            (g_vk.mem_props.memoryTypes[i].propertyFlags & req) == req) {
            return i;
        }
    }
    return UINT32_MAX;
}

static uint32_t find_mem_type(uint32_t type_bits, VkMemoryPropertyFlags req) {
    uint32_t idx = find_mem_type_exact(type_bits, req);
    if (idx != UINT32_MAX) return idx;
    for (uint32_t i = 0; i < g_vk.mem_props.memoryTypeCount; i++) {
        if (type_bits & (1U << i)) return i;
    }
    return 0;
}

bool xedec_vk_global_init(void) {
    pthread_mutex_lock(&g_vk.init_lock);
    if (g_vk.inited) {
        bool ok = g_vk.ok;
        pthread_mutex_unlock(&g_vk.init_lock);
        return ok;
    }
    g_vk.inited = true;

    xedec_ensure_xdg_and_cache();

    const char *icd_path = getenv("XEDEC_INTEL_ICD");
    if (!icd_path) icd_path = "/Library/GPUBundles/nvmtl/libvulkan_intel.dylib";
    g_vk.icd_handle = dlopen(icd_path, RTLD_NOW | RTLD_LOCAL);
    if (!g_vk.icd_handle) {
        fprintf(stderr, "xedecvt: dlopen %s failed: %s\n", icd_path, dlerror());
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    g_vk.gipa = (PFN_vkGetInstanceProcAddr)dlsym(g_vk.icd_handle, "vk_icdGetInstanceProcAddr");
    if (!g_vk.gipa) {
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }
    xedec_rebind_import((const void *)g_vk.gipa, "_sysconf", (void *)xedec_sysconf);

    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)g_vk.gipa(NULL, "vkCreateInstance");
    if (!ci) { pthread_mutex_unlock(&g_vk.init_lock); return false; }

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "XeDecVT",
        .apiVersion = VK_API_VERSION_1_3,
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    if (ci(&ici, NULL, &g_vk.inst) != VK_SUCCESS) {
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

#define GIPA(fn) g_vk.fn = (PFN_##fn)g_vk.gipa(g_vk.inst, #fn)
    PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)g_vk.gipa(g_vk.inst, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties gpdp = (PFN_vkGetPhysicalDeviceProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceProperties");
    PFN_vkGetPhysicalDeviceMemoryProperties gmp = (PFN_vkGetPhysicalDeviceMemoryProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceMemoryProperties");
    PFN_vkGetPhysicalDeviceQueueFamilyProperties gqfp = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)g_vk.gipa(g_vk.inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    PFN_vkEnumerateDeviceExtensionProperties edep = (PFN_vkEnumerateDeviceExtensionProperties)g_vk.gipa(g_vk.inst, "vkEnumerateDeviceExtensionProperties");
    PFN_vkCreateDevice cdev = (PFN_vkCreateDevice)g_vk.gipa(g_vk.inst, "vkCreateDevice");
    GIPA(vkGetPhysicalDeviceVideoCapabilitiesKHR);
    GIPA(vkGetPhysicalDeviceVideoFormatPropertiesKHR);

    uint32_t pd_cnt = 0;
    epd(g_vk.inst, &pd_cnt, NULL);
    if (pd_cnt == 0) { pthread_mutex_unlock(&g_vk.init_lock); return false; }
    if (pd_cnt > 8) pd_cnt = 8;
    VkPhysicalDevice pds[8];
    epd(g_vk.inst, &pd_cnt, pds);
    for (uint32_t i = 0; i < pd_cnt; i++) {
        VkPhysicalDeviceProperties p;
        gpdp(pds[i], &p);
        if (p.vendorID == 0x8086) { g_vk.pd = pds[i]; break; }
    }
    if (!g_vk.pd) { pthread_mutex_unlock(&g_vk.init_lock); return false; }
    gmp(g_vk.pd, &g_vk.mem_props);

    uint32_t qfc = 0;
    gqfp(g_vk.pd, &qfc, NULL);
    if (qfc > 16) qfc = 16;
    VkQueueFamilyProperties qfps[16];
    gqfp(g_vk.pd, &qfc, qfps);
    g_vk.qf_gfx = UINT32_MAX;
    g_vk.qf_vid = UINT32_MAX;
    for (uint32_t i = 0; i < qfc; i++) {
        if ((qfps[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && g_vk.qf_gfx == UINT32_MAX) g_vk.qf_gfx = i;
        if ((qfps[i].queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) && g_vk.qf_vid == UINT32_MAX) g_vk.qf_vid = i;
    }
    if (g_vk.qf_gfx == UINT32_MAX || g_vk.qf_vid == UINT32_MAX) {
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    static const char *const k_want_exts[] = {
        "VK_KHR_video_queue",
        "VK_KHR_video_decode_queue",
        "VK_KHR_video_decode_h264",
        "VK_KHR_video_decode_h265",
        "VK_KHR_video_decode_vp9",
        "VK_KHR_video_decode_av1",
        "VK_KHR_video_maintenance1",
        "VK_KHR_sampler_ycbcr_conversion",
    };
    uint32_t ext_cnt = 0;
    edep(g_vk.pd, NULL, &ext_cnt, NULL);
    VkExtensionProperties *avail = (VkExtensionProperties *)calloc(ext_cnt, sizeof(*avail));
    edep(g_vk.pd, NULL, &ext_cnt, avail);
    const char *en_exts[16];
    uint32_t en_cnt = 0;
    for (size_t w = 0; w < sizeof(k_want_exts) / sizeof(k_want_exts[0]); w++) {
        for (uint32_t a = 0; a < ext_cnt; a++) {
            if (strcmp(avail[a].extensionName, k_want_exts[w]) == 0) {
                en_exts[en_cnt++] = k_want_exts[w];
                break;
            }
        }
    }
    free(avail);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qcis[2] = {
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qf_gfx, .queueCount = 1, .pQueuePriorities = &prio },
        { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = g_vk.qf_vid, .queueCount = 1, .pQueuePriorities = &prio },
    };
    uint32_t qci_cnt = (g_vk.qf_gfx == g_vk.qf_vid) ? 1 : 2;
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = qci_cnt,
        .pQueueCreateInfos = qcis,
        .enabledExtensionCount = en_cnt,
        .ppEnabledExtensionNames = en_exts,
    };
    if (cdev(g_vk.pd, &dci, NULL, &g_vk.dev) != VK_SUCCESS) {
        pthread_mutex_unlock(&g_vk.init_lock);
        return false;
    }

    g_vk.gdpa = (PFN_vkGetDeviceProcAddr)g_vk.gipa(g_vk.inst, "vkGetDeviceProcAddr");
    PFN_vkGetDeviceQueue gdq = (PFN_vkGetDeviceQueue)g_vk.gdpa(g_vk.dev, "vkGetDeviceQueue");
    gdq(g_vk.dev, g_vk.qf_gfx, 0, &g_vk.q_gfx);
    gdq(g_vk.dev, g_vk.qf_vid, 0, &g_vk.q_vid);

#define GDPA(fn) g_vk.fn = (PFN_##fn)g_vk.gdpa(g_vk.dev, #fn)
    GDPA(vkCreateBuffer);
    GDPA(vkDestroyBuffer);
    GDPA(vkGetBufferMemoryRequirements);
    GDPA(vkAllocateMemory);
    GDPA(vkFreeMemory);
    GDPA(vkBindBufferMemory);
    GDPA(vkMapMemory);
    GDPA(vkUnmapMemory);
    GDPA(vkCreateImage);
    GDPA(vkDestroyImage);
    GDPA(vkGetImageMemoryRequirements2);
    GDPA(vkBindImageMemory2);
    GDPA(vkCreateImageView);
    GDPA(vkDestroyImageView);
    GDPA(vkCreateCommandPool);
    GDPA(vkDestroyCommandPool);
    GDPA(vkAllocateCommandBuffers);
    GDPA(vkResetCommandPool);
    GDPA(vkBeginCommandBuffer);
    GDPA(vkEndCommandBuffer);
    GDPA(vkCreateFence);
    GDPA(vkDestroyFence);
    GDPA(vkResetFences);
    GDPA(vkWaitForFences);
    GDPA(vkQueueSubmit);
    GDPA(vkCmdPipelineBarrier);
    GDPA(vkCmdCopyImageToBuffer);
    GDPA(vkCreateVideoSessionKHR);
    GDPA(vkDestroyVideoSessionKHR);
    GDPA(vkGetVideoSessionMemoryRequirementsKHR);
    GDPA(vkBindVideoSessionMemoryKHR);
    GDPA(vkCreateVideoSessionParametersKHR);
    GDPA(vkDestroyVideoSessionParametersKHR);
    GDPA(vkCmdBeginVideoCodingKHR);
    GDPA(vkCmdEndVideoCodingKHR);
    GDPA(vkCmdControlVideoCodingKHR);
    GDPA(vkCmdDecodeVideoKHR);
#undef GDPA
#undef GIPA

    g_vk.ok = true;
    pthread_mutex_unlock(&g_vk.init_lock);
    return true;
}

/* Keep single host-mapped buffers <= 12 MB so drmNmxMmap stays well below XNU's ~20 MB per-mapping cliff */
#define XEDEC_RB_CHUNK_MAX (12U * 1024U * 1024U)
#define XEDEC_RB_MAX_CHUNKS 16U
#define XEDEC_RB_SLOTS 2

typedef struct {
    VkBuffer       buf[XEDEC_RB_MAX_CHUNKS];
    VkDeviceMemory mem[XEDEC_RB_MAX_CHUNKS];
    void          *map[XEDEC_RB_MAX_CHUNKS];
    size_t         cap[XEDEC_RB_MAX_CHUNKS];
    uint32_t       row0[XEDEC_RB_MAX_CHUNKS];
    uint32_t       rows[XEDEC_RB_MAX_CHUNKS];
    uint32_t       count;
} XeRbPlane;

struct XeVkSession {
    XeDecCodec          codec;
    uint32_t            std_profile;
    int32_t             bit_depth;
    int32_t             coded_w;
    int32_t             coded_h;
    int32_t             dpb_slots; /* total usable slots + 1 scratch */
    VkFormat            vk_fmt;

    VkVideoSessionKHR           session;
    VkVideoSessionParametersKHR params;
    VkDeviceMemory              sess_mems[64];
    uint32_t                    sess_mem_cnt;

    VkImage             dpb_img;
    VkDeviceMemory      dpb_mem;
    VkImageView         dpb_view;
    bool                dpb_initialized[XEDEC_MAX_DPB_SLOTS + 1];
    VkVideoProfileInfoKHR       prof_info;
    uint8_t                     codec_prof_mem[64];
    VkVideoProfileListInfoKHR   prof_list;

    VkBuffer            bs_buf;
    VkDeviceMemory      bs_mem;
    void               *bs_map;
    size_t              bs_cap;

    XeRbPlane           rb_y[XEDEC_RB_SLOTS];
    XeRbPlane           rb_uv[XEDEC_RB_SLOTS];

    VkCommandPool       vid_cp;
    VkCommandBuffer     vid_cb;
    VkFence             vid_fence;

    VkCommandPool       gfx_cp[XEDEC_RB_SLOTS];
    VkCommandBuffer     gfx_cb[XEDEC_RB_SLOTS];
    VkFence             gfx_fence[XEDEC_RB_SLOTS];

    bool                session_reset_needed;
};

static bool fill_profile(XeDecCodec codec, uint32_t std_prof, int32_t bit_depth,
                         VkVideoProfileInfoKHR *prof, void *codec_prof_mem) {
    memset(prof, 0, sizeof(*prof));
    prof->sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
    prof->chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
    prof->lumaBitDepth = (bit_depth > 8) ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    prof->chromaBitDepth = prof->lumaBitDepth;
    if (codec == XEDEC_CODEC_H264) {
        VkVideoDecodeH264ProfileInfoKHR *p = (VkVideoDecodeH264ProfileInfoKHR *)codec_prof_mem;
        memset(p, 0, sizeof(*p));
        p->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
        p->stdProfileIdc = (StdVideoH264ProfileIdc)(std_prof ? std_prof : STD_VIDEO_H264_PROFILE_IDC_HIGH);
        p->pictureLayout = VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
        prof->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
        prof->pNext = p;
        return true;
    } else if (codec == XEDEC_CODEC_H265) {
        VkVideoDecodeH265ProfileInfoKHR *p = (VkVideoDecodeH265ProfileInfoKHR *)codec_prof_mem;
        memset(p, 0, sizeof(*p));
        p->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR;
        p->stdProfileIdc = (bit_depth > 8) ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN;
        prof->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR;
        prof->pNext = p;
        return true;
    } else if (codec == XEDEC_CODEC_VP9) {
        VkVideoDecodeVP9ProfileInfoKHR *p = (VkVideoDecodeVP9ProfileInfoKHR *)codec_prof_mem;
        memset(p, 0, sizeof(*p));
        p->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR;
        p->stdProfile = (bit_depth > 8) ? STD_VIDEO_VP9_PROFILE_2 : STD_VIDEO_VP9_PROFILE_0;
        prof->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR;
        prof->pNext = p;
        return true;
    } else if (codec == XEDEC_CODEC_AV1) {
        VkVideoDecodeAV1ProfileInfoKHR *p = (VkVideoDecodeAV1ProfileInfoKHR *)codec_prof_mem;
        memset(p, 0, sizeof(*p));
        p->sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR;
        p->stdProfile = (StdVideoAV1Profile)std_prof;
        prof->videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR;
        prof->pNext = p;
        return true;
    }
    return false;
}

static bool alloc_host_buf(size_t size, VkBufferUsageFlags usage, const void *pnext, bool prefer_cached,
                           VkBuffer *out_buf, VkDeviceMemory *out_mem, void **out_map) {
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = pnext,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (g_vk.vkCreateBuffer(g_vk.dev, &bci, NULL, out_buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr;
    g_vk.vkGetBufferMemoryRequirements(g_vk.dev, *out_buf, &mr);
    uint32_t mti = UINT32_MAX;
    if (prefer_cached) {
        mti = find_mem_type_exact(mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
    if (mti == UINT32_MAX) {
        mti = find_mem_type(mr.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    }
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = mr.size,
        .memoryTypeIndex = mti,
    };
    if (g_vk.vkAllocateMemory(g_vk.dev, &mai, NULL, out_mem) != VK_SUCCESS) return false;
    if (g_vk.vkBindBufferMemory(g_vk.dev, *out_buf, *out_mem, 0) != VK_SUCCESS) return false;
    if (g_vk.vkMapMemory(g_vk.dev, *out_mem, 0, size, 0, out_map) != VK_SUCCESS) return false;
    return true;
}

static void free_rb_plane(XeRbPlane *rp) {
    for (uint32_t i = 0; i < XEDEC_RB_MAX_CHUNKS; i++) {
        if (rp->map[i] && rp->mem[i]) g_vk.vkUnmapMemory(g_vk.dev, rp->mem[i]);
        if (rp->buf[i]) g_vk.vkDestroyBuffer(g_vk.dev, rp->buf[i], NULL);
        if (rp->mem[i]) g_vk.vkFreeMemory(g_vk.dev, rp->mem[i], NULL);
        rp->map[i] = NULL; rp->buf[i] = VK_NULL_HANDLE; rp->mem[i] = VK_NULL_HANDLE;
        rp->cap[i] = 0; rp->row0[i] = 0; rp->rows[i] = 0;
    }
    rp->count = 0;
}

static bool alloc_rb_plane(XeRbPlane *rp, uint32_t total_rows, size_t row_bytes) {
    memset(rp, 0, sizeof(*rp));
    if (total_rows == 0 || row_bytes == 0) return false;
    uint32_t max_rows = (uint32_t)(XEDEC_RB_CHUNK_MAX / row_bytes);
    if (max_rows == 0) max_rows = 1;
    uint32_t y = 0;
    while (y < total_rows) {
        if (rp->count >= XEDEC_RB_MAX_CHUNKS) { free_rb_plane(rp); return false; }
        uint32_t rows = total_rows - y;
        if (rows > max_rows) rows = max_rows;
        size_t sz = (size_t)rows * row_bytes + 4096;
        uint32_t idx = rp->count;
        if (!alloc_host_buf(sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT, NULL, true,
                            &rp->buf[idx], &rp->mem[idx], &rp->map[idx])) {
            free_rb_plane(rp);
            return false;
        }
        rp->cap[idx] = (size_t)rows * row_bytes;
        rp->row0[idx] = y;
        rp->rows[idx] = rows;
        rp->count++;
        y += rows;
    }
    return true;
}

XeVkSession *xedec_vk_session_create(XeDecCodec codec, uint32_t std_profile, int32_t bit_depth,
                                     int32_t coded_w, int32_t coded_h, int32_t dpb_slots) {
    if (!xedec_vk_global_init()) return NULL;
    if (dpb_slots < 2) dpb_slots = 4;
    if (dpb_slots > XEDEC_MAX_DPB_SLOTS) dpb_slots = XEDEC_MAX_DPB_SLOTS;

    XeVkSession *s = (XeVkSession *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->codec = codec;
    s->std_profile = std_profile;
    s->bit_depth = bit_depth;
    s->coded_w = (coded_w + 15) & ~15;
    s->coded_h = (coded_h + 15) & ~15;
    s->dpb_slots = dpb_slots;
    s->vk_fmt = (bit_depth > 8) ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
                                : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
    s->session_reset_needed = true;

    if (!fill_profile(codec, std_profile, bit_depth, &s->prof_info, s->codec_prof_mem)) goto fail;
    s->prof_list = (VkVideoProfileListInfoKHR){
        .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR,
        .profileCount = 1,
        .pProfiles = &s->prof_info,
    };
    VkVideoProfileInfoKHR prof = s->prof_info;

    VkExtensionProperties std_hdr = {0};
    if (codec == XEDEC_CODEC_H264) {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_H264_DECODE_SPEC_VERSION;
    } else if (codec == XEDEC_CODEC_H265) {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_H265_DECODE_SPEC_VERSION;
    } else if (codec == XEDEC_CODEC_VP9) {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_VP9_DECODE_SPEC_VERSION;
    } else if (codec == XEDEC_CODEC_AV1) {
        strlcpy(std_hdr.extensionName, VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_EXTENSION_NAME, sizeof(std_hdr.extensionName));
        std_hdr.specVersion = VK_STD_VULKAN_VIDEO_CODEC_AV1_DECODE_SPEC_VERSION;
    }

    uint32_t total_layers = (uint32_t)(dpb_slots + 1);
    VkVideoSessionCreateInfoKHR vsci = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR,
        .queueFamilyIndex = g_vk.qf_vid,
        .pVideoProfile = &prof,
        .pictureFormat = s->vk_fmt,
        .maxCodedExtent = { (uint32_t)s->coded_w, (uint32_t)s->coded_h },
        .referencePictureFormat = s->vk_fmt,
        .maxDpbSlots = total_layers,
        .maxActiveReferencePictures = total_layers,
        .pStdHeaderVersion = &std_hdr,
    };
    if (g_vk.vkCreateVideoSessionKHR(g_vk.dev, &vsci, NULL, &s->session) != VK_SUCCESS) goto fail;

    uint32_t mr_cnt = 0;
    g_vk.vkGetVideoSessionMemoryRequirementsKHR(g_vk.dev, s->session, &mr_cnt, NULL);
    if (mr_cnt > 64) mr_cnt = 64;
    VkVideoSessionMemoryRequirementsKHR mrs[64] = {0};
    for (uint32_t i = 0; i < mr_cnt; i++) mrs[i].sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
    g_vk.vkGetVideoSessionMemoryRequirementsKHR(g_vk.dev, s->session, &mr_cnt, mrs);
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
        binds[i].memoryOffset = 0;
        binds[i].memorySize = mai.allocationSize;
    }
    if (mr_cnt && g_vk.vkBindVideoSessionMemoryKHR(g_vk.dev, s->session, mr_cnt, binds) != VK_SUCCESS) goto fail;

    /* Create multi-layer DPB + DST image (CONCURRENT across gfx + video queues) */
    uint32_t qfs[2] = { g_vk.qf_gfx, g_vk.qf_vid };
    uint32_t qf_cnt = (g_vk.qf_gfx != g_vk.qf_vid) ? 2U : 1U;
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &s->prof_list,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = s->vk_fmt,
        .extent = { (uint32_t)s->coded_w, (uint32_t)s->coded_h, 1 },
        .mipLevels = 1,
        .arrayLayers = total_layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_VIDEO_DECODE_DPB_BIT_KHR | VK_IMAGE_USAGE_VIDEO_DECODE_DST_BIT_KHR | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = (qf_cnt > 1) ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = (qf_cnt > 1) ? qf_cnt : 0,
        .pQueueFamilyIndices = (qf_cnt > 1) ? qfs : NULL,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (g_vk.vkCreateImage(g_vk.dev, &ici, NULL, &s->dpb_img) != VK_SUCCESS) goto fail;

    VkImageMemoryRequirementsInfo2 imri = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = s->dpb_img };
    VkMemoryRequirements2 imr = { .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
    g_vk.vkGetImageMemoryRequirements2(g_vk.dev, &imri, &imr);
    VkMemoryAllocateInfo imai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = imr.memoryRequirements.size,
        .memoryTypeIndex = find_mem_type(imr.memoryRequirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    if (g_vk.vkAllocateMemory(g_vk.dev, &imai, NULL, &s->dpb_mem) != VK_SUCCESS) goto fail;
    VkBindImageMemoryInfo bimi = {
        .sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO,
        .image = s->dpb_img,
        .memory = s->dpb_mem,
        .memoryOffset = 0,
    };
    if (g_vk.vkBindImageMemory2(g_vk.dev, 1, &bimi) != VK_SUCCESS) goto fail;

    VkImageViewCreateInfo ivci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = s->dpb_img,
        .viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
        .format = s->vk_fmt,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, total_layers },
    };
    if (g_vk.vkCreateImageView(g_vk.dev, &ivci, NULL, &s->dpb_view) != VK_SUCCESS) goto fail;

    s->bs_cap = 4 * 1024 * 1024;
    if (!alloc_host_buf(s->bs_cap, VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR, &s->prof_list, false, &s->bs_buf, &s->bs_mem, &s->bs_map)) goto fail;

    size_t px_bytes = (bit_depth > 8) ? 2 : 1;
    size_t row_bytes = (size_t)s->coded_w * px_bytes;
    for (int r = 0; r < XEDEC_RB_SLOTS; r++) {
        if (!alloc_rb_plane(&s->rb_y[r], (uint32_t)s->coded_h, row_bytes)) goto fail;
        if (!alloc_rb_plane(&s->rb_uv[r], (uint32_t)(s->coded_h / 2), row_bytes)) goto fail;
    }

    VkCommandPoolCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = g_vk.qf_vid };
    if (g_vk.vkCreateCommandPool(g_vk.dev, &cpci, NULL, &s->vid_cp) != VK_SUCCESS) goto fail;
    VkCommandBufferAllocateInfo cbai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = s->vid_cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    if (g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &s->vid_cb) != VK_SUCCESS) goto fail;

    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    if (g_vk.vkCreateFence(g_vk.dev, &fci, NULL, &s->vid_fence) != VK_SUCCESS) goto fail;

    cpci.queueFamilyIndex = g_vk.qf_gfx;
    for (int r = 0; r < XEDEC_RB_SLOTS; r++) {
        if (g_vk.vkCreateCommandPool(g_vk.dev, &cpci, NULL, &s->gfx_cp[r]) != VK_SUCCESS) goto fail;
        cbai.commandPool = s->gfx_cp[r];
        if (g_vk.vkAllocateCommandBuffers(g_vk.dev, &cbai, &s->gfx_cb[r]) != VK_SUCCESS) goto fail;
        if (g_vk.vkCreateFence(g_vk.dev, &fci, NULL, &s->gfx_fence[r]) != VK_SUCCESS) goto fail;
    }

    return s;

fail:
    xedec_vk_session_destroy(s);
    return NULL;
}

void xedec_vk_session_destroy(XeVkSession *s) {
    if (!s) return;
    if (s->vid_fence) g_vk.vkDestroyFence(g_vk.dev, s->vid_fence, NULL);
    if (s->vid_cp) g_vk.vkDestroyCommandPool(g_vk.dev, s->vid_cp, NULL);
    for (int r = 0; r < XEDEC_RB_SLOTS; r++) {
        if (s->gfx_fence[r]) g_vk.vkDestroyFence(g_vk.dev, s->gfx_fence[r], NULL);
        if (s->gfx_cp[r]) g_vk.vkDestroyCommandPool(g_vk.dev, s->gfx_cp[r], NULL);
        free_rb_plane(&s->rb_y[r]);
        free_rb_plane(&s->rb_uv[r]);
    }
    if (s->bs_map && s->bs_mem) g_vk.vkUnmapMemory(g_vk.dev, s->bs_mem);
    if (s->bs_buf) g_vk.vkDestroyBuffer(g_vk.dev, s->bs_buf, NULL);
    if (s->bs_mem) g_vk.vkFreeMemory(g_vk.dev, s->bs_mem, NULL);
    if (s->dpb_view) g_vk.vkDestroyImageView(g_vk.dev, s->dpb_view, NULL);
    if (s->dpb_img) g_vk.vkDestroyImage(g_vk.dev, s->dpb_img, NULL);
    if (s->dpb_mem) g_vk.vkFreeMemory(g_vk.dev, s->dpb_mem, NULL);
    if (s->params) g_vk.vkDestroyVideoSessionParametersKHR(g_vk.dev, s->params, NULL);
    if (s->session) g_vk.vkDestroyVideoSessionKHR(g_vk.dev, s->session, NULL);
    for (uint32_t i = 0; i < s->sess_mem_cnt; i++) {
        if (s->sess_mems[i]) g_vk.vkFreeMemory(g_vk.dev, s->sess_mems[i], NULL);
    }
    free(s);
}

bool xedec_vk_session_set_params(XeVkSession *s, const VkVideoSessionParametersCreateInfoKHR *params_ci) {
    if (!s || !s->session) return false;
    if (s->codec == XEDEC_CODEC_VP9) return true;
    if (s->params) {
        g_vk.vkDestroyVideoSessionParametersKHR(g_vk.dev, s->params, NULL);
        s->params = VK_NULL_HANDLE;
    }
    VkVideoSessionParametersCreateInfoKHR ci = *params_ci;
    ci.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
    ci.videoSession = s->session;
    ci.videoSessionParametersTemplate = VK_NULL_HANDLE;
    return g_vk.vkCreateVideoSessionParametersKHR(g_vk.dev, &ci, NULL, &s->params) == VK_SUCCESS;
}

bool xedec_vk_decode_frame(XeVkSession *s, const XeDecParsedFrame *frame, int32_t *out_slot) {
    if (!s || !frame) return false;
    if (frame->skip_decode) {
        if (out_slot) *out_slot = frame->setup_slot;
        return true;
    }
    if (!frame->bs_data || frame->bs_size == 0) return false;
    if (frame->bs_size > s->bs_cap) {
        if (frame->bs_size > SIZE_MAX - 65535u) return false;
        size_t ncap = (frame->bs_size + 65535u) & ~(size_t)65535u;
        VkBuffer nbuf = VK_NULL_HANDLE;
        VkDeviceMemory nmem = VK_NULL_HANDLE;
        void *nmap = NULL;
        if (!alloc_host_buf(ncap, VK_BUFFER_USAGE_VIDEO_DECODE_SRC_BIT_KHR, &s->prof_list, false, &nbuf, &nmem, &nmap)) {
            if (nmap && nmem) g_vk.vkUnmapMemory(g_vk.dev, nmem);
            if (nbuf) g_vk.vkDestroyBuffer(g_vk.dev, nbuf, NULL);
            if (nmem) g_vk.vkFreeMemory(g_vk.dev, nmem, NULL);
            return false;
        }
        if (s->bs_map && s->bs_mem) g_vk.vkUnmapMemory(g_vk.dev, s->bs_mem);
        if (s->bs_buf) g_vk.vkDestroyBuffer(g_vk.dev, s->bs_buf, NULL);
        if (s->bs_mem) g_vk.vkFreeMemory(g_vk.dev, s->bs_mem, NULL);
        s->bs_buf = nbuf; s->bs_mem = nmem; s->bs_map = nmap; s->bs_cap = ncap;
    }
    if (!s->bs_map) return false;
    memcpy(s->bs_map, frame->bs_data, frame->bs_size);
    xedec_clflush_range(s->bs_map, frame->bs_size);

    int32_t dst_slot = (frame->setup_slot >= 0 && frame->setup_slot < s->dpb_slots)
                       ? frame->setup_slot : s->dpb_slots;

    pthread_mutex_lock(&g_vk.vid_q_lock);
    g_vk.vkResetCommandPool(g_vk.dev, s->vid_cp, 0);
    g_vk.vkResetFences(g_vk.dev, 1, &s->vid_fence);

    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    g_vk.vkBeginCommandBuffer(s->vid_cb, &cbbi);

    /* Ensure target layer (and any first-time uninitialized layers) are in VIDEO_DECODE_DPB_KHR */
    if (!s->dpb_initialized[dst_slot]) {
        VkImageMemoryBarrier imb = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = 0,
            .dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = s->dpb_img,
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, (uint32_t)dst_slot, 1 },
        };
        g_vk.vkCmdPipelineBarrier(s->vid_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                                  0, 0, NULL, 0, NULL, 1, &imb);
        s->dpb_initialized[dst_slot] = true;
    }

    /* Assemble active DPB reference slots + optional setup slot */
    VkVideoReferenceSlotInfoKHR slots[XEDEC_MAX_DPB_SLOTS + 1] = {0};
    VkVideoPictureResourceInfoKHR slot_res[XEDEC_MAX_DPB_SLOTS + 1] = {0};
    uint32_t ref_cnt = 0;

    if (frame->codec == XEDEC_CODEC_H264) ref_cnt = frame->u.h264.ref_count;
    else if (frame->codec == XEDEC_CODEC_H265) ref_cnt = frame->u.h265.ref_count;
    else if (frame->codec == XEDEC_CODEC_VP9) ref_cnt = frame->u.vp9.ref_count;
    else if (frame->codec == XEDEC_CODEC_AV1) ref_cnt = frame->u.av1.ref_count;
    if (ref_cnt > (uint32_t)s->dpb_slots) ref_cnt = (uint32_t)s->dpb_slots;

    uint32_t total_begin_slots = 0;
    for (uint32_t i = 0; i < ref_cnt; i++) {
        int32_t rslot = -1;
        const void *pnext = NULL;
        if (frame->codec == XEDEC_CODEC_H264) { rslot = frame->u.h264.ref_slots[i]; pnext = &frame->u.h264.ref_dpb[i]; }
        else if (frame->codec == XEDEC_CODEC_H265) { rslot = frame->u.h265.ref_slots[i]; pnext = &frame->u.h265.ref_dpb[i]; }
        else if (frame->codec == XEDEC_CODEC_VP9) { rslot = frame->u.vp9.ref_slots[i]; }
        else if (frame->codec == XEDEC_CODEC_AV1) { rslot = frame->u.av1.ref_slots[i]; pnext = &frame->u.av1.ref_dpb[i]; }
        if (rslot < 0 || rslot >= s->dpb_slots || !s->dpb_initialized[rslot]) continue;

        slot_res[total_begin_slots] = (VkVideoPictureResourceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
            .codedOffset = { 0, 0 },
            .codedExtent = { (uint32_t)frame->width, (uint32_t)frame->height },
            .baseArrayLayer = (uint32_t)rslot,
            .imageViewBinding = s->dpb_view,
        };
        slots[total_begin_slots] = (VkVideoReferenceSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
            .pNext = pnext,
            .slotIndex = rslot,
            .pPictureResource = &slot_res[total_begin_slots],
        };
        total_begin_slots++;
    }

    uint32_t ref_slot_cnt = total_begin_slots;
    int32_t setup_slot_idx = -1;
    if (frame->setup_slot >= 0 && frame->setup_slot < s->dpb_slots) {
        const void *spnext = NULL;
        if (frame->codec == XEDEC_CODEC_H264) spnext = &frame->u.h264.setup_dpb;
        else if (frame->codec == XEDEC_CODEC_H265) spnext = &frame->u.h265.setup_dpb;
        else if (frame->codec == XEDEC_CODEC_AV1) spnext = &frame->u.av1.setup_dpb;

        slot_res[total_begin_slots] = (VkVideoPictureResourceInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
            .codedOffset = { 0, 0 },
            .codedExtent = { (uint32_t)frame->width, (uint32_t)frame->height },
            .baseArrayLayer = (uint32_t)dst_slot,
            .imageViewBinding = s->dpb_view,
        };
        slots[total_begin_slots] = (VkVideoReferenceSlotInfoKHR){
            .sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR,
            .pNext = spnext,
            .slotIndex = dst_slot,
            .pPictureResource = &slot_res[total_begin_slots],
        };
        setup_slot_idx = (int32_t)total_begin_slots;
        total_begin_slots++;
    }

    /* Setup slot with slotIndex = -1 in BeginCoding tells ANV target slot is being activated */
    VkVideoReferenceSlotInfoKHR begin_slots[XEDEC_MAX_DPB_SLOTS + 1];
    memcpy(begin_slots, slots, total_begin_slots * sizeof(VkVideoReferenceSlotInfoKHR));
    if (setup_slot_idx >= 0) begin_slots[setup_slot_idx].slotIndex = -1;

    VkVideoBeginCodingInfoKHR vbci = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR,
        .videoSession = s->session,
        .videoSessionParameters = s->params,
        .referenceSlotCount = total_begin_slots,
        .pReferenceSlots = total_begin_slots ? begin_slots : NULL,
    };
    g_vk.vkCmdBeginVideoCodingKHR(s->vid_cb, &vbci);

    if (s->session_reset_needed) {
        VkVideoCodingControlInfoKHR vcci = {
            .sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR,
            .flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR,
        };
        g_vk.vkCmdControlVideoCodingKHR(s->vid_cb, &vcci);
        s->session_reset_needed = false;
    }

    VkVideoPictureResourceInfoKHR dst_res = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR,
        .codedOffset = { 0, 0 },
        .codedExtent = { (uint32_t)frame->width, (uint32_t)frame->height },
        .baseArrayLayer = (uint32_t)dst_slot,
        .imageViewBinding = s->dpb_view,
    };
    const void *pic_pnext = NULL;
    if (frame->codec == XEDEC_CODEC_H264) pic_pnext = &frame->u.h264.vk_pic;
    else if (frame->codec == XEDEC_CODEC_H265) pic_pnext = &frame->u.h265.vk_pic;
    else if (frame->codec == XEDEC_CODEC_VP9) pic_pnext = &frame->u.vp9.vk_pic;
    else if (frame->codec == XEDEC_CODEC_AV1) pic_pnext = &frame->u.av1.vk_pic;

    VkVideoDecodeInfoKHR vdi = {
        .sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_INFO_KHR,
        .pNext = pic_pnext,
        .srcBuffer = s->bs_buf,
        .srcBufferOffset = 0,
        .srcBufferRange = frame->bs_size,
        .dstPictureResource = dst_res,
        .pSetupReferenceSlot = (setup_slot_idx >= 0) ? &slots[setup_slot_idx] : NULL,
        .referenceSlotCount = ref_slot_cnt,
        .pReferenceSlots = ref_slot_cnt ? slots : NULL,
    };
    g_vk.vkCmdDecodeVideoKHR(s->vid_cb, &vdi);

    VkVideoEndCodingInfoKHR veci = { .sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR };
    g_vk.vkCmdEndVideoCodingKHR(s->vid_cb, &veci);

    if (g_vk.vkEndCommandBuffer(s->vid_cb) != VK_SUCCESS) {
        pthread_mutex_unlock(&g_vk.vid_q_lock);
        return false;
    }

    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s->vid_cb };
    VkResult sr = g_vk.vkQueueSubmit(g_vk.q_vid, 1, &si, s->vid_fence);
    uint64_t tmo = getenv("XEDEC_DEBUG") ? 1500000000ULL : 5000000000ULL;
    if (sr == VK_SUCCESS) sr = g_vk.vkWaitForFences(g_vk.dev, 1, &s->vid_fence, VK_TRUE, tmo);
    pthread_mutex_unlock(&g_vk.vid_q_lock);

    if (sr != VK_SUCCESS) {
        if (getenv("XEDEC_DEBUG")) fprintf(stderr, "xedec_vk_decode_frame FAILED sr=%d codec=%d slot=%d\n", sr, frame->codec, dst_slot);
        return false;
    }
    if (out_slot) *out_slot = dst_slot;
    return true;
}

bool xedec_vk_readback_to_pixelbuffer(XeVkSession *s, int32_t slot, int32_t bit_depth,
                                      int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                      CVPixelBufferRef dst_pb) {
    return xedec_vk_readback_to_pixelbuffer_idx(s, 0, slot, bit_depth, crop_x, crop_y, crop_w, crop_h, dst_pb);
}

bool xedec_vk_copy_to_rb(XeVkSession *s, int rb_idx, int32_t slot) {
    if (!s || slot < 0 || slot > s->dpb_slots || !s->dpb_initialized[slot]) return false;
    if (rb_idx < 0 || rb_idx >= XEDEC_RB_SLOTS) rb_idx = 0;

    XeRbPlane *rb_y = &s->rb_y[rb_idx];
    XeRbPlane *rb_uv = &s->rb_uv[rb_idx];
    VkCommandPool gfx_cp = s->gfx_cp[rb_idx];
    VkCommandBuffer gfx_cb = s->gfx_cb[rb_idx];
    VkFence gfx_fence = s->gfx_fence[rb_idx];

    uint32_t cw = (uint32_t)s->coded_w;

    pthread_mutex_lock(&g_vk.gfx_q_lock);
    g_vk.vkResetCommandPool(g_vk.dev, gfx_cp, 0);
    g_vk.vkResetFences(g_vk.dev, 1, &gfx_fence);

    VkCommandBufferBeginInfo cbbi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    g_vk.vkBeginCommandBuffer(gfx_cb, &cbbi);

    VkImageMemoryBarrier to_src = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s->dpb_img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, (uint32_t)slot, 1 },
    };
    g_vk.vkCmdPipelineBarrier(gfx_cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                              0, 0, NULL, 0, NULL, 1, &to_src);

    for (uint32_t c = 0; c < rb_y->count; c++) {
        VkBufferImageCopy copy = {
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = { VK_IMAGE_ASPECT_PLANE_0_BIT, 0, (uint32_t)slot, 1 },
            .imageOffset = { 0, (int32_t)rb_y->row0[c], 0 },
            .imageExtent = { cw, rb_y->rows[c], 1 },
        };
        g_vk.vkCmdCopyImageToBuffer(gfx_cb, s->dpb_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_y->buf[c], 1, &copy);
    }
    for (uint32_t c = 0; c < rb_uv->count; c++) {
        VkBufferImageCopy copy = {
            .bufferOffset = 0,
            .bufferRowLength = 0,
            .bufferImageHeight = 0,
            .imageSubresource = { VK_IMAGE_ASPECT_PLANE_1_BIT, 0, (uint32_t)slot, 1 },
            .imageOffset = { 0, (int32_t)rb_uv->row0[c], 0 },
            .imageExtent = { cw / 2, rb_uv->rows[c], 1 },
        };
        g_vk.vkCmdCopyImageToBuffer(gfx_cb, s->dpb_img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb_uv->buf[c], 1, &copy);
    }

    VkImageMemoryBarrier to_dpb = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_VIDEO_DECODE_DPB_KHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = s->dpb_img,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, (uint32_t)slot, 1 },
    };
    g_vk.vkCmdPipelineBarrier(gfx_cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                              0, 0, NULL, 0, NULL, 1, &to_dpb);

    g_vk.vkEndCommandBuffer(gfx_cb);
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &gfx_cb };
    VkResult sr = g_vk.vkQueueSubmit(g_vk.q_gfx, 1, &si, gfx_fence);
    uint64_t tmo = getenv("XEDEC_DEBUG") ? 1500000000ULL : 5000000000ULL;
    if (sr == VK_SUCCESS) sr = g_vk.vkWaitForFences(g_vk.dev, 1, &gfx_fence, VK_TRUE, tmo);
    pthread_mutex_unlock(&g_vk.gfx_q_lock);

    if (sr != VK_SUCCESS) {
        if (getenv("XEDEC_DEBUG")) fprintf(stderr, "xedec_vk_copy_to_rb FAILED sr=%d\n", sr);
        return false;
    }
    return true;
}

bool xedec_vk_rb_to_pixelbuffer(XeVkSession *s, int rb_idx, int32_t bit_depth,
                                int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                CVPixelBufferRef dst_pb) {
    if (!s || !dst_pb) return false;
    if (rb_idx < 0 || rb_idx >= XEDEC_RB_SLOTS) rb_idx = 0;

    XeRbPlane *rb_y = &s->rb_y[rb_idx];
    XeRbPlane *rb_uv = &s->rb_uv[rb_idx];
    (void)bit_depth;
    size_t px_bytes = (s->bit_depth > 8) ? 2 : 1;
    uint32_t cw = (uint32_t)s->coded_w, ch = (uint32_t)s->coded_h;
    size_t src_stride = (size_t)cw * px_bytes;

    if (CVPixelBufferGetPlaneCount(dst_pb) < 2) return false;
    if (CVPixelBufferLockBaseAddress(dst_pb, 0) != kCVReturnSuccess) return false;
    uint8_t *dst_y = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(dst_pb, 0);
    size_t dst_y_stride = CVPixelBufferGetBytesPerRowOfPlane(dst_pb, 0);
    uint8_t *dst_uv = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(dst_pb, 1);
    size_t dst_uv_stride = CVPixelBufferGetBytesPerRowOfPlane(dst_pb, 1);
    size_t dst_y_h = CVPixelBufferGetHeightOfPlane(dst_pb, 0);
    size_t dst_uv_h = CVPixelBufferGetHeightOfPlane(dst_pb, 1);
    if (!dst_y || !dst_uv) { CVPixelBufferUnlockBaseAddress(dst_pb, 0); return false; }

    size_t pb_w = CVPixelBufferGetWidth(dst_pb);
    size_t pb_h = CVPixelBufferGetHeight(dst_pb);
    size_t copy_w = (crop_w > 0 && (size_t)crop_w <= pb_w) ? (size_t)crop_w : pb_w;
    size_t copy_h = (crop_h > 0 && (size_t)crop_h <= pb_h) ? (size_t)crop_h : pb_h;
    if (crop_x < 0) crop_x = 0;
    if (crop_y < 0) crop_y = 0;
    if ((uint32_t)crop_x >= cw || (uint32_t)crop_y >= ch) {
        CVPixelBufferUnlockBaseAddress(dst_pb, 0);
        return false;
    }
    if ((size_t)crop_x + copy_w > cw) copy_w = cw - (size_t)crop_x;
    if ((size_t)crop_y + copy_h > ch) copy_h = ch - (size_t)crop_y;
    if (copy_w * px_bytes > dst_y_stride || copy_h > dst_y_h ||
        ((copy_w + 1) / 2) * 2 * px_bytes > dst_uv_stride || copy_h / 2 > dst_uv_h) {
        CVPixelBufferUnlockBaseAddress(dst_pb, 0);
        return false;
    }

    const bool do_clflush = xedec_rb_clflush_enabled();
    const bool bulk_y = (crop_x == 0 && src_stride == dst_y_stride && copy_w * px_bytes == src_stride);

    for (uint32_t c = 0; c < rb_y->count; c++) {
        uint32_t c0 = rb_y->row0[c], c1 = c0 + rb_y->rows[c];
        uint32_t y0 = (uint32_t)crop_y, y1 = (uint32_t)(crop_y + copy_h);
        if (c1 <= y0 || c0 >= y1) continue;
        uint32_t s0 = c0 > y0 ? c0 : y0;
        uint32_t s1 = c1 < y1 ? c1 : y1;
        const uint8_t *src = (const uint8_t *)rb_y->map[c];
        if (do_clflush) {
            xedec_clflush_range(src + (size_t)(s0 - c0) * src_stride,
                                (size_t)(s1 - s0) * src_stride);
        }
        if (bulk_y) {
            memcpy(dst_y + (size_t)(s0 - y0) * dst_y_stride,
                   src + (size_t)(s0 - c0) * src_stride,
                   (size_t)(s1 - s0) * src_stride);
        } else {
            for (uint32_t y = s0; y < s1; y++) {
                memcpy(dst_y + (size_t)(y - y0) * dst_y_stride,
                       src + (size_t)(y - c0) * src_stride + (size_t)crop_x * px_bytes,
                       copy_w * px_bytes);
            }
        }
    }

    size_t uv_h = copy_h / 2;
    size_t uv_row_bytes = ((copy_w + 1) / 2) * 2 * px_bytes;
    size_t uv_off_x = ((size_t)crop_x / 2) * 2 * px_bytes;
    size_t uv_off_y = (size_t)crop_y / 2;
    const bool bulk_uv = (uv_off_x == 0 && src_stride == dst_uv_stride && uv_row_bytes == src_stride);
    for (uint32_t c = 0; c < rb_uv->count; c++) {
        uint32_t c0 = rb_uv->row0[c], c1 = c0 + rb_uv->rows[c];
        uint32_t y0 = (uint32_t)uv_off_y, y1 = (uint32_t)(uv_off_y + uv_h);
        if (c1 <= y0 || c0 >= y1) continue;
        uint32_t s0 = c0 > y0 ? c0 : y0;
        uint32_t s1 = c1 < y1 ? c1 : y1;
        const uint8_t *src = (const uint8_t *)rb_uv->map[c];
        if (do_clflush) {
            xedec_clflush_range(src + (size_t)(s0 - c0) * src_stride,
                                (size_t)(s1 - s0) * src_stride);
        }
        if (bulk_uv) {
            memcpy(dst_uv + (size_t)(s0 - y0) * dst_uv_stride,
                   src + (size_t)(s0 - c0) * src_stride,
                   (size_t)(s1 - s0) * src_stride);
        } else {
            for (uint32_t y = s0; y < s1; y++) {
                memcpy(dst_uv + (size_t)(y - y0) * dst_uv_stride,
                       src + (size_t)(y - c0) * src_stride + uv_off_x,
                       uv_row_bytes);
            }
        }
    }

    CVPixelBufferUnlockBaseAddress(dst_pb, 0);
    return true;
}

bool xedec_vk_readback_to_pixelbuffer_idx(XeVkSession *s, int rb_idx, int32_t slot, int32_t bit_depth,
                                          int32_t crop_x, int32_t crop_y, int32_t crop_w, int32_t crop_h,
                                          CVPixelBufferRef dst_pb) {
    if (!xedec_vk_copy_to_rb(s, rb_idx, slot)) return false;
    return xedec_vk_rb_to_pixelbuffer(s, rb_idx, bit_depth, crop_x, crop_y, crop_w, crop_h, dst_pb);
}
