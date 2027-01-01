/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

@interface NVMTLQueueReservation : NSObject { @public __weak NVMTLCommandBuffer *buffer; } @end
@implementation NVMTLQueueReservation @end
@interface NVMTLSubmissionPart : NSObject {
@public
    nvk_cmdbuf commands;
    NSSet *resources, *surfaces;
    NSArray *scratch;
    id waitEvent, signalEvent;
    uint64_t value;
    unsigned encoders;
    NSArray *signals;
    nvmtl_inflight *inflight;
    int aheadFailed;
    BOOL waitFolded;
    BOOL aheadEmpty;
    BOOL claimed;
    BOOL submitting;
    NSArray<NVMTLBuffer *> *copyInputs;
    NSArray<NVMTLBuffer *> *hostWriteOutputs;
    BOOL copyInputsPrepared, hasHostCopies, hostCopyInflight;
}
@end
static _Atomic unsigned gsub_inflight;
static BOOL nvmtl_commit_ahead_on(void);
static BOOL nvmtl_gsub_ahead_on(void);
static void nvmtl_ahead_kick(void);
static BOOL nvmtl_hostcopy_conflict(NVMTLSubmissionPart *part) {
    if (!part || !part->hasHostCopies) return NO;
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (!buffer->_hostPtr || buffer->_hostRO) continue;
        if (__atomic_load_n(&buffer->_copyWriteInflight, __ATOMIC_ACQUIRE) > 0) return YES;
        if (__atomic_load_n(&buffer->_copyInflight, __ATOMIC_ACQUIRE) > 0) {
            if (part->hostWriteOutputs && [part->hostWriteOutputs containsObject:buffer]) return YES;
            return YES;
        }
    }
    for (NVMTLBuffer *buffer in part->hostWriteOutputs) {
        if (!buffer->_hostPtr || buffer->_hostRO) continue;
        if (__atomic_load_n(&buffer->_copyInflight, __ATOMIC_ACQUIRE) > 0 ||
            __atomic_load_n(&buffer->_copyWriteInflight, __ATOMIC_ACQUIRE) > 0)
            return YES;
    }
    return NO;
}
static void nvmtl_hostcopy_acquire(NVMTLSubmissionPart *part) {
    if (!part || part->hostCopyInflight || !part->hasHostCopies) return;
    part->hostCopyInflight = YES;
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (buffer->_hostPtr && !buffer->_hostRO)
            __atomic_fetch_add(&buffer->_copyInflight, 1u, __ATOMIC_ACQ_REL);
    }
    for (NVMTLBuffer *buffer in part->hostWriteOutputs) {
        if (buffer->_hostPtr && !buffer->_hostRO)
            __atomic_fetch_add(&buffer->_copyWriteInflight, 1u, __ATOMIC_ACQ_REL);
    }
}
static inline void nvmtl_hostcopy_release(NVMTLSubmissionPart *part) {
    if (part && part->hostCopyInflight) {
        part->hostCopyInflight = NO;
        for (NVMTLBuffer *buffer in part->copyInputs) {
            if (buffer->_hostPtr && !buffer->_hostRO)
                __atomic_fetch_sub(&buffer->_copyInflight, 1u, __ATOMIC_ACQ_REL);
        }
        for (NVMTLBuffer *buffer in part->hostWriteOutputs) {
            if (buffer->_hostPtr && !buffer->_hostRO)
                __atomic_fetch_sub(&buffer->_copyWriteInflight, 1u, __ATOMIC_ACQ_REL);
        }
    }
}
static _Atomic unsigned long long gsub_ahead, gsub_peak;
static NSMutableArray *nvmtl_quarantined_parts;
static pthread_mutex_t nvmtl_ahead_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t nvmtl_sub_wait_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  nvmtl_sub_wait_cv = PTHREAD_COND_INITIALIZER;
static int nvmtl_gsub_finish(NVMTLSubmissionPart *part) {
    nvmtl_inflight *const f = part->inflight;
    part->inflight = NULL;
    const int r = nvmtl_vk_submit_finish(f);
    atomic_fetch_sub(&gsub_inflight, 1);
    if (r == 0) {
        nvmtl_vk_inflight_free(f);
        if (!part->hostCopyInflight && nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
    }
    return r;
}
@interface NVMTLPendingSurfaceWrite : NSObject {
@public __weak NVMTLCommandBuffer *buffer; __weak NVMTLTexture *texture; uint32_t seed;
}
@end
@implementation NVMTLPendingSurfaceWrite @end
// Queue keys and command-buffer references are weak. An abandoned recording is
// never registered; completion removes committed entries without retaining VRAM.
static NSMapTable *nvmtl_surface_writers;
// <wtl>
// surface id and plane in one tagged NSNumber: no allocation on the per-bind path (it was a formatted string)
static id nvmtl_surface_writer_key(NVMTLTexture *t) {
    return @(((unsigned long long)IOSurfaceGetID(t->_surf) << 8) | ((unsigned long long)t->_plane & 0xff));
}
// </wtl>
static BOOL nvmtl_surface_pending_write(NVMTLCommandBuffer *cb, NVMTLTexture *t) {
    if (!cb || !t || !t->_surf) return NO;
    @synchronized ([NVMTLCommandBuffer class]) {
        id key = nvmtl_surface_writer_key(t);   // <wtl>
        for (id queue in nvmtl_surface_writers.keyEnumerator) {
            NSDictionary *writes = [nvmtl_surface_writers objectForKey:queue];
            NVMTLPendingSurfaceWrite *write = writes[key];
            NVMTLCommandBuffer *writer = write ? write->buffer : nil;
            NVMTLTexture *backing = write ? write->texture : nil;
            NVMTLTexture *rb = backing ? (backing->_parent ? backing->_parent : backing) : nil;
            NVMTLTexture *rt = t->_parent ? t->_parent : t;
            const BOOL sameBacking = rb && (rb == rt || (rb->_vramOn && rt->_vramOn));
            if (writer && writer != cb && sameBacking && write->seed == IOSurfaceGetSeed(t->_surf)) return YES;
        }
        return NO;
    }
}
static void nvmtl_surface_register_writes(NVMTLCommandBuffer *cb) {
    // The same lock as pending_write and finish_writes, taken here too: the map is shared with the completion thread, and
    // its one caller holding this (recursive) lock today must not be what keeps WindowServer's heap intact.
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_surface_writers) nvmtl_surface_writers = [NSMapTable weakToStrongObjectsMapTable];
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (NVMTLSubmissionPart *part in cb->_parts) for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            if (!writes) { writes = [NSMutableDictionary new]; [nvmtl_surface_writers setObject:writes forKey:cb->_queue]; }
            NVMTLPendingSurfaceWrite *write = [NVMTLPendingSurfaceWrite new];
            write->buffer = cb; write->texture = t; write->seed = IOSurfaceGetSeed(t->_surf);
            writes[nvmtl_surface_writer_key(t)] = write;
        }
    }
}
// WindowServer frame completion, with NVAccel's nvSurfGpuEscape: each surface a WindowServer command buffer renders is
// marked pending when it commits and ready when the GPU has finished it, and the swap waits for that in the kernel, off
// WindowServer's thread (NVIDIA completes flips on the display's flip event, never in the compositor). The marks go
// through NVK's surface escape because WindowServer's sandbox denies sysctl writes. A mark the kernel does not take (an
// older NVAccel, debug.nvaccel_surface_gpu_on=0) keeps WindowServer's own wait; that answer is re-read every second.
static _Atomic int nvmtl_ws_marks_on = -1;
static _Atomic uint64_t nvmtl_ws_marks_checked;
static BOOL nvmtl_ws_kernel_waits(void) {
    static int ws = -1;
    if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer") && !getenv("NVMTL_WS_WAIT_COMPLETION");
    if (!ws) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_ws_marks_on) < 0 || now - atomic_load(&nvmtl_ws_marks_checked) > 1000000000ull) {
        const int on = nvmtl_vk_surface_gpu_mark(0, 0) == 0;   // surface 0: a probe the kernel answers and ignores
        if (on != atomic_exchange(&nvmtl_ws_marks_on, on))
            nvlog("WindowServer frame completion: %s", on ? "the swap waits in NVAccel (no composite wait here)" : "waiting for each composite here");
        atomic_store(&nvmtl_ws_marks_checked, now);
    }
    return atomic_load(&nvmtl_ws_marks_on) == 1;
}
static const void *const nvmtl_ws_marks_key = &nvmtl_ws_marks_key;
static uint64_t nvmtl_ws_mark_ex(uint32_t sid, BOOL pending, uint32_t compSid) { return nvmtl_vk_surface_gpu_mark_ex(sid, pending, compSid); }
static uint32_t nvmtl_ws_mark(uint32_t sid, BOOL pending) { return (uint32_t)nvmtl_ws_mark_ex(sid, pending, 0); }

#define NVMTL_WS_COMP_SLOTS 4
typedef struct {
    IOSurfaceRef surf;
    uint32_t sid, srcSid, pw, ph, pixFmt, pitch;
    uint8_t dirty;
    uint32_t dx0, dy0, dx1, dy1;
    nvk_buffer buf;
    nvk_image img;
} nvmtl_ws_comp_slot;
static os_unfair_lock g_ws_comp_lk = OS_UNFAIR_LOCK_INIT;
static nvmtl_ws_comp_slot g_ws_comp[NVMTL_WS_COMP_SLOTS];
static uint32_t g_ws_comp_next;
static uint32_t g_ws_comp_last_sw, g_ws_comp_last_sh;
static uint32_t g_ws_comp_seen_sids[8];
static uint32_t g_ws_comp_seen_pos;
static uint32_t g_ws_last_scaled_src;
static uint32_t g_ws_last_scaled_idx;
static BOOL g_ws_last_scaled_was_swap;
typedef struct {
    uint32_t sid;
    __weak NVMTLCommandBuffer *cb;
} nvmtl_ws_scaled_inflight_ent;
static nvmtl_ws_scaled_inflight_ent g_ws_scaled_inflight[16];
static dispatch_semaphore_t nvmtl_ws_scaled_sem(void) {
    static dispatch_semaphore_t sem; static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *e = getenv("NVMTL_WS_MAX_SCALED");
        int n = (e && *e) ? atoi(e) : 3;
        if (n > 0) sem = dispatch_semaphore_create(n > NVMTL_WS_COMP_SLOTS ? NVMTL_WS_COMP_SLOTS : n);
    });
    return sem;
}
static os_unfair_lock g_ws_unscaled_lk = OS_UNFAIR_LOCK_INIT;
static NVMTLTexture *g_ws_unscaled_scanout;
static _Atomic uint32_t g_ws_panel_pw, g_ws_panel_ph;
static _Atomic uint32_t g_ws_panel_scan_w, g_ws_panel_scan_h;
static _Atomic uint32_t g_ws_ext_scan_w, g_ws_ext_scan_h;
static _Atomic uint32_t g_ws_live_scan_w, g_ws_live_scan_h;
static _Atomic uint32_t g_ws_scanout_sids[16];
static _Atomic uint32_t g_ws_scanout_w[16], g_ws_scanout_h[16];
static _Atomic uint32_t g_ws_scanout_pw[16], g_ws_scanout_ph[16];
static _Atomic uint32_t g_ws_panel_ok[16];
static _Atomic uint32_t g_ws_scanout_pos;
static _Atomic uint32_t g_ws_nonscanout_sids[16];
static _Atomic uint32_t g_ws_nonscanout_pos;

static int nvmtl_ws_gpu_scale_on(void) {
    static int mode = -2; // -2 uninit, 0 fixed off, 1 fixed on, 2 poll sysctl
    if (mode == -2) {
        const char *me = getprogname();
        const int isWS = me && !strcmp(me, "WindowServer");
        if (!isWS || nvmtl_vk_vendor() != 0x8086) {
            mode = 0;
        } else {
            const char *e = getenv("NVMTL_XE_GPU_SCALE");
            if (e && *e) {
                mode = (e[0] != '0') ? 1 : 0;
                if (mode) nvlog("WindowServer GPU downscale companion ring: ON (NVMTL_XE_GPU_SCALE=%s)", e);
            } else {
                mode = 2;
            }
        }
    }
    if (mode != 2) return mode;
    static _Atomic uint64_t checked;
    static _Atomic int live;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uint64_t prev = atomic_load_explicit(&checked, memory_order_relaxed);
    if (prev == 0 || now - prev > 250000000ull) {
        if (atomic_compare_exchange_strong(&checked, &prev, now ? now : 1ull)) {
            int v = 0, xf = 0; size_t n = sizeof(v), nxf = sizeof(xf);
            const int cur = (sysctlbyname("debug.nvaccel_xeflip", &xf, &nxf, NULL, 0) == 0 && xf != 0 &&
                             sysctlbyname("debug.nvaccel_xeflip_gpu_scale", &v, &n, NULL, 0) == 0 && v != 0) ? 1 : 0;
            if (cur != atomic_exchange(&live, cur))
                nvlog("WindowServer GPU downscale companion ring: %s (xeflip=%d gpu_scale=%d)", cur ? "ON" : "OFF", xf, v);
        }
    }
    return atomic_load_explicit(&live, memory_order_relaxed);
}
static BOOL nvmtl_ws_is_nonscanout(uint32_t sid) {
    if (!sid) return NO;
    for (unsigned i = 0; i < 16; i++)
        if (atomic_load_explicit(&g_ws_nonscanout_sids[i], memory_order_acquire) == sid) return YES;
    return NO;
}
static void nvmtl_ws_unmark_nonscanout(uint32_t sid) {
    if (!sid) return;
    for (unsigned i = 0; i < 16; i++)
        if (atomic_load_explicit(&g_ws_nonscanout_sids[i], memory_order_acquire) == sid)
            atomic_store_explicit(&g_ws_nonscanout_sids[i], 0u, memory_order_release);
}
static void nvmtl_ws_mark_nonscanout(uint32_t sid) {
    if (!sid) return;
    for (unsigned i = 0; i < 16; i++) {
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire) == sid) {
            atomic_store_explicit(&g_ws_scanout_sids[i], 0u, memory_order_release);
            atomic_store_explicit(&g_ws_panel_ok[i], 0u, memory_order_release);
            atomic_store_explicit(&g_ws_scanout_w[i], 0u, memory_order_release);
            atomic_store_explicit(&g_ws_scanout_h[i], 0u, memory_order_release);
            atomic_store_explicit(&g_ws_scanout_pw[i], 0u, memory_order_release);
            atomic_store_explicit(&g_ws_scanout_ph[i], 0u, memory_order_release);
        }
    }
    os_unfair_lock_lock(&g_ws_unscaled_lk);
    if (g_ws_unscaled_scanout && g_ws_unscaled_scanout->_surf &&
        (uint32_t)IOSurfaceGetID(g_ws_unscaled_scanout->_surf) == sid)
        g_ws_unscaled_scanout = nil;
    os_unfair_lock_unlock(&g_ws_unscaled_lk);
    if (nvmtl_ws_is_nonscanout(sid)) return;
    for (unsigned i = 0; i < 16; i++) {
        uint32_t zero = 0u;
        if (atomic_compare_exchange_strong_explicit(&g_ws_nonscanout_sids[i], &zero, sid,
                                                    memory_order_release, memory_order_relaxed))
            return;
    }
    const uint32_t idx = atomic_fetch_add_explicit(&g_ws_nonscanout_pos, 1u, memory_order_relaxed) & 15u;
    atomic_store_explicit(&g_ws_nonscanout_sids[idx], sid, memory_order_release);
}
static inline BOOL nvmtl_ws_panel_aspect_ok(uint32_t sw, uint32_t sh, uint32_t pw, uint32_t ph) {
    if (sw < 640u || sh < 480u || pw < 640u || ph < 480u) return NO;
    const int64_t lhs = (int64_t)sw * (int64_t)ph;
    const int64_t rhs = (int64_t)sh * (int64_t)pw;
    const int64_t diff = (lhs >= rhs) ? (lhs - rhs) : (rhs - lhs);
    return diff <= (int64_t)(pw > ph ? pw : ph) * 2ll;
}
static void nvmtl_ws_note_scanout(uint32_t sid, uint64_t st, uint32_t sw, uint32_t sh) {
    if (!sid || !(st & 0x2u)) return;
    const uint32_t pw = (uint32_t)((st >> 32) & 0xffffu);
    const uint32_t ph = (uint32_t)((st >> 48) & 0xffffu);
    const BOOL rawPanel = (pw >= 640u && ph >= 480u && pw <= 7680u && ph <= 4320u);
    if (rawPanel && sw >= 640u && sh >= 480u && !nvmtl_ws_panel_aspect_ok(sw, sh, pw, ph)) {
        nvmtl_ws_mark_nonscanout(sid);
        return;
    }
    const uint32_t panelOk = rawPanel ? 1u : 0u;
    const uint32_t prev_hw = atomic_load_explicit(panelOk ? &g_ws_panel_scan_w : &g_ws_ext_scan_w, memory_order_acquire);
    const uint32_t prev_hh = atomic_load_explicit(panelOk ? &g_ws_panel_scan_h : &g_ws_ext_scan_h, memory_order_acquire);
    if (nvmtl_ws_is_nonscanout(sid)) {
        if (!(sw >= 640u && sh >= 480u && prev_hw >= 640u && prev_hh >= 480u && (sw != prev_hw || sh != prev_hh)))
            return;
    }
    if (sw >= 640u && sh >= 480u && prev_hw >= 640u && prev_hh >= 480u && (prev_hw != sw || prev_hh != sh)) {
        for (unsigned i = 0; i < 16; i++)
            atomic_store_explicit(&g_ws_nonscanout_sids[i], 0u, memory_order_release);
    }
    int existingIdx = -1;
    BOOL wasPanelSid = NO;
    for (unsigned i = 0; i < 16; i++) {
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_relaxed) == sid) {
            existingIdx = (int)i;
            wasPanelSid = (atomic_load_explicit(&g_ws_panel_ok[i], memory_order_acquire) != 0u);
            break;
        }
    }
    if (panelOk) {
        atomic_store_explicit(&g_ws_panel_pw, pw, memory_order_release);
        atomic_store_explicit(&g_ws_panel_ph, ph, memory_order_release);
    } else if (wasPanelSid) {
        atomic_store_explicit(&g_ws_panel_pw, 0u, memory_order_release);
        atomic_store_explicit(&g_ws_panel_ph, 0u, memory_order_release);
    }
    if (sw >= 640u && sh >= 480u) {
        if (panelOk) {
            atomic_store_explicit(&g_ws_panel_scan_w, sw, memory_order_release);
            atomic_store_explicit(&g_ws_panel_scan_h, sh, memory_order_release);
        } else {
            atomic_store_explicit(&g_ws_ext_scan_w, sw, memory_order_release);
            atomic_store_explicit(&g_ws_ext_scan_h, sh, memory_order_release);
        }
        atomic_store_explicit(&g_ws_live_scan_w, sw, memory_order_release);
        atomic_store_explicit(&g_ws_live_scan_h, sh, memory_order_release);
        for (unsigned i = 0; i < 16; i++) {
            const uint32_t esid = atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire);
            if (!esid || esid == sid) continue;
            if (atomic_load_explicit(&g_ws_panel_ok[i], memory_order_acquire) != panelOk) continue;
            const uint32_t ew = atomic_load_explicit(&g_ws_scanout_w[i], memory_order_acquire);
            const uint32_t eh = atomic_load_explicit(&g_ws_scanout_h[i], memory_order_acquire);
            if (ew != sw || eh != sh) {
                atomic_store_explicit(&g_ws_scanout_sids[i], 0u, memory_order_release);
                atomic_store_explicit(&g_ws_panel_ok[i], 0u, memory_order_release);
                atomic_store_explicit(&g_ws_scanout_w[i], 0u, memory_order_release);
                atomic_store_explicit(&g_ws_scanout_h[i], 0u, memory_order_release);
                atomic_store_explicit(&g_ws_scanout_pw[i], 0u, memory_order_release);
                atomic_store_explicit(&g_ws_scanout_ph[i], 0u, memory_order_release);
            }
        }
        if (panelOk && sw == pw && sh == ph) {
            os_unfair_lock_lock(&g_ws_unscaled_lk);
            g_ws_unscaled_scanout = nil;
            os_unfair_lock_unlock(&g_ws_unscaled_lk);
        }
    }
    if (existingIdx >= 0) {
        const unsigned i = (unsigned)existingIdx;
        atomic_store_explicit(&g_ws_panel_ok[i], panelOk, memory_order_release);
        atomic_store_explicit(&g_ws_scanout_pw[i], panelOk ? pw : 0u, memory_order_release);
        atomic_store_explicit(&g_ws_scanout_ph[i], panelOk ? ph : 0u, memory_order_release);
        if (sw >= 640u && sh >= 480u) {
            atomic_store_explicit(&g_ws_scanout_w[i], sw, memory_order_release);
            atomic_store_explicit(&g_ws_scanout_h[i], sh, memory_order_release);
        }
        return;
    }
    const uint32_t idx = atomic_fetch_add_explicit(&g_ws_scanout_pos, 1u, memory_order_relaxed) & 15u;
    atomic_store_explicit(&g_ws_panel_ok[idx], panelOk, memory_order_release);
    atomic_store_explicit(&g_ws_scanout_w[idx], sw, memory_order_release);
    atomic_store_explicit(&g_ws_scanout_h[idx], sh, memory_order_release);
    atomic_store_explicit(&g_ws_scanout_pw[idx], panelOk ? pw : 0u, memory_order_release);
    atomic_store_explicit(&g_ws_scanout_ph[idx], panelOk ? ph : 0u, memory_order_release);
    atomic_store_explicit(&g_ws_scanout_sids[idx], sid, memory_order_release);
}
static BOOL nvmtl_ws_panel_target_for_scanout(uint32_t sid, uint32_t w, uint32_t h, uint32_t *outPw, uint32_t *outPh) {
    if (!sid || w < 640u || h < 480u || nvmtl_ws_is_nonscanout(sid)) return NO;
    for (unsigned i = 0; i < 16; i++) {
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire) == sid) {
            if (atomic_load_explicit(&g_ws_panel_ok[i], memory_order_acquire) == 0u) return NO;
            const uint32_t ew = atomic_load_explicit(&g_ws_scanout_w[i], memory_order_acquire);
            const uint32_t eh = atomic_load_explicit(&g_ws_scanout_h[i], memory_order_acquire);
            if (ew && eh && (ew != w || eh != h)) return NO;
            uint32_t epw = atomic_load_explicit(&g_ws_scanout_pw[i], memory_order_acquire);
            uint32_t eph = atomic_load_explicit(&g_ws_scanout_ph[i], memory_order_acquire);
            if (epw < 640u || eph < 480u) {
                epw = atomic_load_explicit(&g_ws_panel_pw, memory_order_acquire);
                eph = atomic_load_explicit(&g_ws_panel_ph, memory_order_acquire);
            }
            const uint32_t psw = atomic_load_explicit(&g_ws_panel_scan_w, memory_order_acquire);
            const uint32_t psh = atomic_load_explicit(&g_ws_panel_scan_h, memory_order_acquire);
            if (psw >= 640u && psh >= 480u && (w != psw || h != psh)) return NO;
            if (epw < 640u || eph < 480u || (w == epw && h == eph)) return NO;
            if (!nvmtl_ws_panel_aspect_ok(w, h, epw, eph)) return NO;
            if (outPw) *outPw = epw;
            if (outPh) *outPh = eph;
            return YES;
        }
    }
    const uint32_t pw = atomic_load_explicit(&g_ws_panel_pw, memory_order_acquire);
    const uint32_t ph = atomic_load_explicit(&g_ws_panel_ph, memory_order_acquire);
    const uint32_t psw = atomic_load_explicit(&g_ws_panel_scan_w, memory_order_acquire);
    const uint32_t psh = atomic_load_explicit(&g_ws_panel_scan_h, memory_order_acquire);
    if (pw >= 640u && ph >= 480u && psw >= 640u && psh >= 480u &&
        w == psw && h == psh && (w != pw || h != ph) &&
        nvmtl_ws_panel_aspect_ok(w, h, pw, ph)) {
        if (outPw) *outPw = pw;
        if (outPh) *outPh = ph;
        return YES;
    }
    return NO;
}
static BOOL nvmtl_ws_can_tile4_scanout(uint32_t sid, uint32_t w, uint32_t h) {
    static int allow = -1;
    if (allow < 0) {
        const char *e = getenv("NVMTL_XE_SCANOUT_TILE4");
        allow = !(e && e[0] == '0') ? 1 : 0;
    }
    if (!sid || !allow || !nvmtl_ws_gpu_scale_on()) return NO;
    BOOL known = NO;
    for (unsigned i = 0; i < 16; i++) {
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire) == sid) { known = YES; break; }
    }
    if (!known) return NO;
    uint32_t pw = 0, ph = 0;
    return nvmtl_ws_panel_target_for_scanout(sid, w, h, &pw, &ph);
}
static BOOL nvmtl_ws_is_scanout(uint32_t sid) {
    if (!sid) return NO;
    for (unsigned i = 0; i < 16; i++)
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire) == sid) return YES;
    return NO;
}
static BOOL nvmtl_ws_is_scanout_size(uint32_t sid, uint32_t w, uint32_t h) {
    if (!sid) return NO;
    for (unsigned i = 0; i < 16; i++) {
        if (atomic_load_explicit(&g_ws_scanout_sids[i], memory_order_acquire) == sid) {
            const uint32_t ew = atomic_load_explicit(&g_ws_scanout_w[i], memory_order_acquire);
            const uint32_t eh = atomic_load_explicit(&g_ws_scanout_h[i], memory_order_acquire);
            return ew == 0u || (ew == w && eh == h);
        }
    }
    return NO;
}
static int nvmtl_ws_defer_scale_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("NVMTL_XE_DEFER_SCALE");
        on = (e && e[0] == '1') ? 1 : 0;
    }
    return on;
}
static int nvmtl_ws_scale_dirty_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("NVMTL_XE_SCALE_DIRTY");
        on = !(e && e[0] == '0') ? 1 : 0;
    }
    return on;
}
static void nvmtl_ws_comp_mark_dirty_locked(BOOL full, uint32_t px0, uint32_t py0, uint32_t px1, uint32_t py1) {
    for (unsigned i = 0; i < NVMTL_WS_COMP_SLOTS; i++) {
        nvmtl_ws_comp_slot *s = &g_ws_comp[i];
        if (full || s->dirty == 2) {
            s->dirty = 2;
            s->dx0 = s->dy0 = s->dx1 = s->dy1 = 0;
        } else if (s->dirty == 0) {
            s->dirty = 1;
            s->dx0 = px0; s->dy0 = py0; s->dx1 = px1; s->dy1 = py1;
        } else {
            if (px0 < s->dx0) s->dx0 = px0;
            if (py0 < s->dy0) s->dy0 = py0;
            if (px1 > s->dx1) s->dx1 = px1;
            if (py1 > s->dy1) s->dy1 = py1;
        }
    }
}
static void nvmtl_ws_comp_free_slot(nvmtl_ws_comp_slot *sl) {
    if (sl->img.img) nvmtl_vk_image_destroy(&sl->img);
    if (sl->buf.buf) nvmtl_vk_buffer_destroy(&sl->buf);
    if (sl->surf) CFRelease(sl->surf);
    memset(sl, 0, sizeof(*sl));
}
static nvmtl_ws_comp_slot *nvmtl_ws_comp_acquire(uint32_t srcSid, uint32_t sw, uint32_t sh, uint32_t pw, uint32_t ph,
                                                 uint32_t pixFmt, uint32_t vkfmt, BOOL isSwap,
                                                 BOOL cbFull, uint32_t px0, uint32_t py0, uint32_t px1, uint32_t py1,
                                                 uint32_t *outSid, BOOL *outSameFrame,
                                                 uint32_t *outRx0, uint32_t *outRy0, uint32_t *outRx1, uint32_t *outRy1) {
    const uint32_t pitch = (pw * 4u + 63u) & ~63u;
    const size_t alloc = (size_t)pitch * ph;
    os_unfair_lock_lock(&g_ws_comp_lk);
    BOOL seenSid = NO;
    for (unsigned i = 0; i < 8; i++) {
        if (g_ws_comp_seen_sids[i] == srcSid && srcSid != 0u) { seenSid = YES; break; }
    }
    if (sw != g_ws_comp_last_sw || sh != g_ws_comp_last_sh || !seenSid) {
        g_ws_comp_last_sw = sw;
        g_ws_comp_last_sh = sh;
        if (!seenSid && srcSid != 0u) {
            g_ws_comp_seen_sids[g_ws_comp_seen_pos & 7u] = srcSid;
            g_ws_comp_seen_pos++;
        }
        cbFull = YES;
    }
    if (!nvmtl_ws_scale_dirty_on() || px1 <= px0 || py1 <= py0) cbFull = YES;
    nvmtl_ws_comp_mark_dirty_locked(cbFull, px0, py0, px1, py1);
    BOOL sameFrame = NO;
    if (isSwap && !g_ws_last_scaled_was_swap && g_ws_last_scaled_src == srcSid) {
        for (unsigned i = 0; i < 16; i++) {
            if (g_ws_scaled_inflight[i].sid == srcSid) {
                NVMTLCommandBuffer *p = g_ws_scaled_inflight[i].cb;
                if (p && !p->_executionDone) sameFrame = YES;
                break;
            }
        }
    }
    unsigned idx;
    if (sameFrame) {
        idx = g_ws_last_scaled_idx;
        g_ws_last_scaled_was_swap = YES;
    } else {
        idx = (g_ws_comp_next++) % NVMTL_WS_COMP_SLOTS;
        g_ws_last_scaled_src = srcSid;
        g_ws_last_scaled_idx = idx;
        g_ws_last_scaled_was_swap = isSwap;
    }
    if (outSameFrame) *outSameFrame = sameFrame;
    nvmtl_ws_comp_slot *sl = &g_ws_comp[idx];
    if (!sl->surf || sl->pw != pw || sl->ph != ph || sl->pixFmt != pixFmt) {
        nvmtl_ws_comp_free_slot(sl);
        NSDictionary *props = @{
            (id)kIOSurfaceWidth: @(pw),
            (id)kIOSurfaceHeight: @(ph),
            (id)kIOSurfaceBytesPerElement: @4,
            (id)kIOSurfaceBytesPerRow: @(pitch),
            (id)kIOSurfacePixelFormat: @(pixFmt),
        };
        IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)props);
        if (!s) { os_unfair_lock_unlock(&g_ws_comp_lk); return NULL; }
        void *base = IOSurfaceGetBaseAddress(s);
        size_t sz = IOSurfaceGetAllocSize(s);
        nvk_buffer buf = {0}; nvk_image img = {0};
        if (!base || sz < alloc ||
            nvmtl_vk_surface_host_import(base, sz, &buf) != 0 ||
            nvmtl_vk_image_create_buffer_alias(pw, ph, vkfmt, 4, 0, 0, 1, &buf, 0, pitch, &img) != 0) {
            if (buf.buf) nvmtl_vk_buffer_destroy(&buf);
            CFRelease(s);
            os_unfair_lock_unlock(&g_ws_comp_lk);
            return NULL;
        }
        sl->surf = s; sl->sid = (uint32_t)IOSurfaceGetID(s);
        sl->pw = pw; sl->ph = ph; sl->pixFmt = pixFmt; sl->pitch = pitch;
        sl->buf = buf; sl->img = img;
        sl->dirty = 2;
    }
    uint32_t rx0 = 0, ry0 = 0, rx1 = pw, ry1 = ph;
    if (sl->dirty == 1 && sl->dx1 > sl->dx0 && sl->dy1 > sl->dy0 && sl->dx1 <= pw && sl->dy1 <= ph) {
        rx0 = sl->dx0 & ~3u;
        ry0 = sl->dy0;
        rx1 = sl->dx1;
        ry1 = sl->dy1;
    }
    sl->dirty = 0;
    sl->dx0 = sl->dy0 = sl->dx1 = sl->dy1 = 0;
    if (outRx0) *outRx0 = rx0;
    if (outRy0) *outRy0 = ry0;
    if (outRx1) *outRx1 = rx1;
    if (outRy1) *outRy1 = ry1;
    sl->srcSid = srcSid;
    *outSid = sl->sid;
    nvmtl_ws_comp_slot *ret = sl;
    os_unfair_lock_unlock(&g_ws_comp_lk);
    return ret;
}
// Marking WindowServer's surfaces newest in VRAM at commit is only safe when NVAccel's page-off waits for a pending
// surface (NVAccelSurfaceWait). Without that wait a CPU lock or a copied present pages the surface off while the GPU
// is still drawing it: blank window panes, a torn band, a Dock without its icons. Such an accelerator (a package that
// pairs this plugin with an older one) keeps the ordering it was built for: the surface is marked newest after the GPU
// has finished, and the pending marks are released when the whole command buffer has. Read once per process.
static BOOL nvmtl_ws_surface_wait(void) {
    static int on = -1;
    if (on < 0) {
        on = nvmtl_vk_accel_surface_wait() ? 1 : 0;
        nvlog("WindowServer surfaces: %s", on ? "marked newest in VRAM at commit (NVAccel's page-off waits for the GPU)"
                                              : "marked newest after the GPU finishes (NVAccel's page-off does not wait)");
    }
    return on == 1;
}
// What one WindowServer command buffer holds: the surfaces it marked pending in the kernel, and the textures whose shared
// VRAM its commit marked newest. early is fixed at commit (nvmtl_ws_surface_wait): the marks are released part by part.
@interface NVMTLSurfaceHolds : NSObject { @public NSMutableSet *ids; NSSet *dirtied; BOOL early; uint64_t t0; } @end
@implementation NVMTLSurfaceHolds @end
// A texture whose part has landed while its surface is still held, published by the holder that releases it last.
// dirtied: the commit marked its VRAM newest, so publication is bookkeeping only (nvmtlSurfaceOutDirtied:).
@interface NVMTLDeferredPublication : NSObject { @public NVMTLTexture *texture; BOOL dirtied; __weak NVMTLCommandBuffer *owner; } @end
@implementation NVMTLDeferredPublication @end
// The kernel keeps one pending bit per surface, with no owner. WindowServer commits overlapping command buffers that
// write the same surface, so the holders are counted here and the kernel mark is released only when the last of them has
// finished with it; an older command buffer finishing first would otherwise release a surface the newer one still writes.
// With the early ordering nothing is published while its surface is still held. A dirtied texture's bookkeeping would
// call the surface current with another write in flight; a full publication (a private copy, or a texture whose commit
// mark was refused) locks the surface, and that lock's page-off would wait for a mark only this completion thread can
// release. Those textures wait in nvmtl_ws_deferred for the holder that releases the surface last.
// The lock is its own, never the command-buffer class lock, and nothing that can wait for the accelerator runs under it:
// a page-off waiting for a mark holds the accelerator lock, and the release it waits for must always get through.
static NSCountedSet *nvmtl_ws_pending_holds;
static NSMutableDictionary<NSNumber *, NSMutableArray<NVMTLDeferredPublication *> *> *nvmtl_ws_deferred;
static NSObject *nvmtl_ws_lock(void) {
    static NSObject *lock; static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [NSObject new]; });
    return lock;
}
static void nvmtl_ws_defer(NVMTLCommandBuffer *owner, NVMTLTexture *t, BOOL dirtied, uint32_t sid) {
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_deferred) nvmtl_ws_deferred = [NSMutableDictionary new];
        NSMutableArray *waiting = nvmtl_ws_deferred[@(sid)];
        if (!waiting) nvmtl_ws_deferred[@(sid)] = waiting = [NSMutableArray new];
        // a texture written again keeps only its latest place in the order: published at its earlier place, a private
        // copy written between the two would be copied out after it and leave the older pixels current
        for (NSUInteger i = 0; i < waiting.count; i++) if (((NVMTLDeferredPublication *)waiting[i])->texture == t) { [waiting removeObjectAtIndex:i]; break; }
        NVMTLDeferredPublication *d = [NVMTLDeferredPublication new];
        d->texture = t; d->dirtied = dirtied; d->owner = owner;
        [waiting addObject:d];
    }
}
// One holder lets go of a surface. The last one releases the kernel mark and moves the textures waiting for it to settled.
static void nvmtl_ws_release(NVMTLSurfaceHolds *holds, uint32_t sid, NSMutableArray *settled) {
    NSNumber *n = @(sid);
    @synchronized (nvmtl_ws_lock()) {
        if (![holds->ids containsObject:n]) return;
        [holds->ids removeObject:n];
        [nvmtl_ws_pending_holds removeObject:n];
        if ([nvmtl_ws_pending_holds countForObject:n]) return;
        nvmtl_ws_mark(sid, NO);
        NSArray *waiting = nvmtl_ws_deferred[n];
        if (waiting) { [settled addObjectsFromArray:waiting]; [nvmtl_ws_deferred removeObjectForKey:n]; }
    }
}
// Publishes what was waiting, after the marks are released. Returns NO when one of cb's own textures could not be
// published (its command buffer fails, as before); another command buffer's has already completed, so that is logged.
static BOOL nvmtl_ws_publish_settled(NSArray *settled, NVMTLCommandBuffer *cb) {
    BOOL ok = YES;
    for (NVMTLDeferredPublication *d in settled) {
        if (d->dirtied ? [d->texture nvmtlSurfaceOutDirtied:YES] : [d->texture nvmtlSurfaceOut]) continue;
        if (cb && d->owner == cb) ok = NO;
        else nvlog("WindowServer surface %u: publication after its last write refused", (unsigned)IOSurfaceGetID(d->texture->_surf));
    }
    return ok;
}
// Commit, OUTSIDE the command-buffer class lock and before the pending-write records are stamped: the surfaces this
// command buffer writes are marked pending in the kernel before commit returns, so WindowServer's swap that follows finds
// the marks; with the early ordering their shared VRAM is first marked newest.
// A normal IOSurfaceLock waits for GPU work still in flight on the surface (only kIOSurfaceLockAvoidSync skips that),
// and WindowServer relies on it: a window capture locks the surface it is still drawing (SkyLight's
// do_finish_and_clear_capture_state). The VRAM copy was marked newest only after the GPU finished, so a lock that came
// first found the system copy current and read zeros (black screenshots, blank Dock thumbnails, black lock screen).
// Marked here, the lock pages the surface off, and the page-off waits for the pending mark to clear.
// The VRAM mark takes the accelerator lock, which a page-off waiting for a pending surface holds until the completion
// thread releases that surface. So it runs outside the class lock (the completion thread takes that one between command
// buffers), and before this command buffer's own pending marks: with those in first, a page-off of a surface this
// command buffer writes would wait for it, and it cannot complete while its commit waits here. Either way only the
// kernel's 100 ms bound would end the wait, and the page-off would then copy unfinished pixels.
// The VRAM mark moves the IOSurface seed, so the pending-write records are stamped after it
// (nvmtl_surface_register_writes): a record stamped before the move matched nothing, every frame's read of the surface
// still in flight took the CPU path (page-off, wait, 8 MB upload) on the compositor's thread, and a 144 Hz desktop ran
// at 90 frames a second.
static void nvmtl_ws_mark_pending(NVMTLCommandBuffer *cb) {
    if (!nvmtl_ws_kernel_waits()) return;
    const uint32_t scaledSid = cb->_wsScaledSrcSid;
    if (scaledSid) {
        if (!cb->_wsScaledSameFrame) {
            dispatch_semaphore_t s = nvmtl_ws_scaled_sem();
            if (s && dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, 150ull * NSEC_PER_MSEC)) == 0)
                __atomic_store_n(&cb->_wsScaledHeld, YES, __ATOMIC_RELEASE);
            NVMTLCommandBuffer *prev = nil;
            os_unfair_lock_lock(&g_ws_comp_lk);
            for (unsigned i = 0; i < 16; i++) {
                if (g_ws_scaled_inflight[i].sid == scaledSid) {
                    prev = g_ws_scaled_inflight[i].cb;
                    break;
                }
            }
            os_unfair_lock_unlock(&g_ws_comp_lk);
            if (prev && prev != cb) {
                [prev nvmtlWaitExecutionDone:150];
                prev = nil;
            }
        }
        os_unfair_lock_lock(&g_ws_comp_lk);
        int slot = -1;
        for (unsigned i = 0; i < 16; i++) {
            if (g_ws_scaled_inflight[i].sid == scaledSid) { slot = (int)i; break; }
            if (slot < 0 && (!g_ws_scaled_inflight[i].sid || !g_ws_scaled_inflight[i].cb)) slot = (int)i;
        }
        if (slot < 0) slot = 0;
        g_ws_scaled_inflight[slot].sid = scaledSid;
        g_ws_scaled_inflight[slot].cb = cb;
        os_unfair_lock_unlock(&g_ws_comp_lk);
    }
    NSMutableSet *ids = nil;
    NSMutableSet *nonTileIds = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) if (t->_surf) {
            if (!ids) ids = [NSMutableSet new];
            NSNumber *num = @(IOSurfaceGetID(t->_surf));
            [ids addObject:num];
            NVMTLTexture *r = t->_parent ?: t;
            if (r->_wsCapture || (!r->_vramOn && !r->_gpuOnlyTile4 && !r->_hostShadow && !r->_wantTile4 && !r->_wsScanout)) {
                if (!nonTileIds) nonTileIds = [NSMutableSet new];
                [nonTileIds addObject:num];
            }
        }
    }
    if (!ids) { [cb nvmtlReleaseWsScaled]; return; }
    NVMTLSurfaceHolds *holds = [NVMTLSurfaceHolds new];
    holds->ids = ids; holds->early = nvmtl_ws_surface_wait();
    holds->t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);   // <wsmark> commit time, for the diagnostics in mark_ready
    if (holds->early) {
        NSMutableSet *dirtied = [NSMutableSet new];
        for (NVMTLSubmissionPart *part in cb->_parts) {
            if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *t in part->surfaces)
                if (t->_surf && t->_vramOn && !nvmtl_vk_surface_dirty((uint32_t)IOSurfaceGetID(t->_surf), (uint32_t)t->_plane)) [dirtied addObject:t];
        }
        holds->dirtied = dirtied;
    }
    BOOL offscreen = NO, anyScanout = NO;
    const BOOL isIntel = (nvmtl_vk_vendor() == 0x8086);
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_pending_holds) nvmtl_ws_pending_holds = [NSCountedSet new];
        for (NSNumber *n in ids) {
            [nvmtl_ws_pending_holds addObject:n];
            const uint32_t sid = n.unsignedIntValue;
            const uint32_t compSid = (cb->_wsScaledSrcSid && cb->_wsScaledSrcSid == sid) ? cb->_wsScaledCompSid : 0u;
            const uint64_t st64 = nvmtl_ws_mark_ex(sid, YES, compSid);
            const uint32_t st = (uint32_t)st64;
            if (isIntel && !(st & 0x80000000u) && (st & 0x2u) && !nvmtl_ws_is_nonscanout(sid)) {
                uint32_t sw = 0, sh = 0;
                for (NVMTLSubmissionPart *part in cb->_parts) {
                    if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
                    for (NVMTLTexture *t in part->surfaces) {
                        NVMTLTexture *r = t->_parent ?: t;
                        if (r->_surf && (uint32_t)IOSurfaceGetID(r->_surf) == sid) {
                            sw = r->_i.w; sh = r->_i.h; break;
                        }
                    }
                    if (sw && sh) break;
                }
                nvmtl_ws_note_scanout(sid, st64, sw, sh);
                anyScanout = YES;
                for (NVMTLSubmissionPart *part in cb->_parts) {
                    if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
                    for (NVMTLTexture *t in part->surfaces) {
                        NVMTLTexture *r = t->_parent ?: t;
                        if (r->_surf && (uint32_t)IOSurfaceGetID(r->_surf) == sid &&
                            r->_gpuOnlyTile4 && !nvmtl_ws_can_tile4_scanout(sid, r->_i.w, r->_i.h)) {
                            r->_wsScanout = YES;
                            r->_gpuOnlyTile4 = NO;
                            r->_hostShadowNeedFull = YES;
                            r->_wantTile4 = NO;
                            nvlog("surface %u demoted from GPU-only Tile4 (live kernel scanout st=0x%x)", (unsigned)sid, (unsigned)st);
                        }
                    }
                }
            }
            else if (nvmtl_ws_is_scanout(sid)) anyScanout = YES;
            if (isIntel && !(st & 0x80000000u) && !(st & 0x2u) && [nonTileIds containsObject:n])
                offscreen = YES;
        }
    }
    if (offscreen && !anyScanout) cb->_wsOffscreenWait = YES;
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, holds, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
// The GPU has finished part index of cb. Without the early ordering, returns every texture of the part for nvmtlSurfaceOut
// and keeps the marks until the end of the command buffer (nvmtl_ws_mark_ready), as before. With it, returns nothing:
// this command buffer's mark on a surface is released after the last of its parts that writes the surface, and settled
// receives what the releases freed, to be published after them (a CPU lock waiting in the page-off for a mark holds the
// surface's lock, which publication takes). Released earlier, the swap or a capture would read the surface with a later
// part's write still in flight.
static NSArray *nvmtl_ws_part_landed(NVMTLCommandBuffer *cb, NSUInteger index, NSMutableArray *settled) {
    NVMTLSubmissionPart *part = cb->_parts[index];
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    NSMutableArray *publish = [NSMutableArray new];
    if (!holds || !holds->early) {
        for (NVMTLTexture *t in part->surfaces) {
            if (t->_surf) {
                NVMTLTexture *rt = t->_parent ?: t;
                BOOL later = NO;
                for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
                    NVMTLSubmissionPart *next = cb->_parts[i];
                    if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
                    for (NVMTLTexture *other in next->surfaces)
                        if (other->_surf && (other->_parent ?: other) == rt) { later = YES; break; }
                }
                if (later) continue;
            }
            [publish addObject:t];
        }
        return publish;
    }
    NSMutableArray *last = [NSMutableArray new];
    for (NVMTLTexture *t in part->surfaces) {
        if (!t->_surf) { [publish addObject:t]; continue; }
        const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf);
        // deferred before the release below, so the release that turns out to be the last one publishes it
        nvmtl_ws_defer(cb, t, [holds->dirtied containsObject:t], sid);
        BOOL later = NO;
        for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
            NVMTLSubmissionPart *next = cb->_parts[i];
            if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *other in next->surfaces) if (other->_surf && (uint32_t)IOSurfaceGetID(other->_surf) == sid) { later = YES; break; }
        }
        if (!later) [last addObject:@(sid)];
    }
    for (NSNumber *n in last) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    return publish;
}
// <wsmark> 2026-11-03 14:55, Intel: 305 swaps timed out (100 ms) waiting for a ready mark and the Dock vanished. How long
// a composite takes from commit to its release here, and how many holds stay open: a late completion shows as slow
// releases, a leaked hold as a count that only grows. One summary line every 5 s, the first 16 slow ones in full.
static void nvmtl_ws_mark_diag(NVMTLSurfaceHolds *holds) {
    static _Atomic uint64_t last, n, slow, worst;
    static _Atomic unsigned slowLogged;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), dt = holds->t0 && now > holds->t0 ? now - holds->t0 : 0;
    atomic_fetch_add(&n, 1);
    for (uint64_t w = atomic_load(&worst); dt > w && !atomic_compare_exchange_weak(&worst, &w, dt); ) ;
    if (dt > 50000000ull) {
        atomic_fetch_add(&slow, 1);
        if (atomic_fetch_add(&slowLogged, 1) < 16) {
            NSArray *ids; @synchronized (nvmtl_ws_lock()) { ids = holds->ids.allObjects; }
            nvlog("WindowServer marks: composite released %llu ms after its commit, surfaces %s", dt / 1000000ull,
                  [[ids componentsJoinedByString:@","] UTF8String] ?: "?");
        }
    }
    uint64_t l = atomic_load(&last);
    if (now - l < 5000000000ull || !atomic_compare_exchange_strong(&last, &l, now)) return;
    unsigned open = 0, distinct = 0, top = 0; uint32_t topId = 0;
    @synchronized (nvmtl_ws_lock()) {
        for (NSNumber *k in nvmtl_ws_pending_holds) {
            const unsigned c = (unsigned)[nvmtl_ws_pending_holds countForObject:k];
            distinct++; open += c;
            if (c > top) { top = c; topId = k.unsignedIntValue; }
        }
    }
    nvlog("WindowServer marks: %llu composites, %llu over 50 ms, worst %llu ms; open holds %u on %u surface(s), most %u on %#x",
          (unsigned long long)atomic_load(&n), (unsigned long long)atomic_load(&slow), (unsigned long long)(atomic_load(&worst) / 1000000ull),
          open, distinct, top, topId);
}
// <wsmark> Where a WindowServer composite's time goes (2026-11-03 15:44: ~34 ms each, the ~30 frames/s cap): commit ->
// the GPU starts (the plugin's own work and the queue ahead), the GPU's span over all parts (device timestamps on
// CLOCK_UPTIME_RAW), the GPU's end -> this completion. A summary every 5 s, the first 8 composites over 50 ms in full.
static void nvmtl_ws_frame_diag(NVMTLCommandBuffer *cb, double gs, double ge, NSUInteger parts, BOOL failed) {
    static int ws = -1; if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer");
    if (!ws || failed || !cb->_wsCommitNs) return;
    static _Atomic uint64_t n, untimed, qSum, gSum, dSum, tSum, pSum, qMax, gMax, dMax, tMax, last;
    static _Atomic unsigned logged;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), c = cb->_wsCommitNs;
    const uint64_t total = now > c ? (now - c) / 1000 : 0;   // us
    atomic_fetch_add(&n, 1); atomic_fetch_add(&tSum, total); atomic_fetch_add(&pSum, parts);
    for (uint64_t m = atomic_load(&tMax); total > m && !atomic_compare_exchange_weak(&tMax, &m, total); ) ;
    uint64_t q = 0, g = 0, dn = 0;
    if (gs > 0 && ge >= gs) {
        const uint64_t a = (uint64_t)(gs * 1e9), b = (uint64_t)(ge * 1e9);
        q = a > c ? (a - c) / 1000 : 0; g = (b - a) / 1000; dn = now > b ? (now - b) / 1000 : 0;
        atomic_fetch_add(&qSum, q); atomic_fetch_add(&gSum, g); atomic_fetch_add(&dSum, dn);
        for (uint64_t m = atomic_load(&qMax); q > m && !atomic_compare_exchange_weak(&qMax, &m, q); ) ;
        for (uint64_t m = atomic_load(&gMax); g > m && !atomic_compare_exchange_weak(&gMax, &m, g); ) ;
        for (uint64_t m = atomic_load(&dMax); dn > m && !atomic_compare_exchange_weak(&dMax, &m, dn); ) ;
    } else atomic_fetch_add(&untimed, 1);
    // <framelog> every composite on its own line while /Library/GPUBundles/framelog-on exists (checked once a second):
    // total, commit->GPU, GPU, end->done in us, parts, and what the main thread did since the previous composite: surface
    // textures asked for (count, us), host imports (count, us), texture-barrier snapshot refreshes, textures really made.
    {
        extern uint64_t nvmtl_fl[12]; void nvlog_raw(const char *fmt, ...);
        static _Atomic uint64_t chk; static _Atomic int on;
        const uint64_t last_chk = atomic_load(&chk);
        if (now - last_chk > 1000000000ull && atomic_compare_exchange_strong(&chk, &(uint64_t){last_chk}, now))
            atomic_store(&on, access("/Library/GPUBundles/framelog-on", F_OK) == 0);
        if (atomic_load(&on)) {
            uint64_t f[11]; for (int i = 0; i < 11; i++) f[i] = __atomic_exchange_n(&nvmtl_fl[i], 0, __ATOMIC_RELAXED);
            const uint64_t hb = cb->_gpuTimingSeen ? cb->_gpuTiming.host_before_ns : 0;
            const uint64_t qcpu = (hb > c) ? (hb - c) / 1000 : 0;
            const uint64_t qgpu = (gs > 0 && hb > 0 && (uint64_t)(gs * 1e9) > hb) ? ((uint64_t)(gs * 1e9) - hb) / 1000 : 0;
            uint64_t mp[4] = {0}; nvmtl_vk_mpark_stats(mp);
            nvlog_raw("WSFRAME t=%llu total=%llu q=%llu g=%llu dn=%llu parts=%lu tex=%llu/%lluus imp=%llu/%lluus bar=%llu made=%llu barpx=%llu/%llu skipped=%llu passcopy=%llu offwait=%llu qcpu=%llu qgpu=%llu mp=%llu/%llu/%llu/%llu",
                      (unsigned long long)(now / 1000000ull), (unsigned long long)total, (unsigned long long)q, (unsigned long long)g,
                      (unsigned long long)dn, (unsigned long)parts, (unsigned long long)f[0], (unsigned long long)(f[1] / 1000),
                      (unsigned long long)f[2], (unsigned long long)(f[3] / 1000), (unsigned long long)f[4], (unsigned long long)f[5],
                      (unsigned long long)f[6], (unsigned long long)f[7], (unsigned long long)f[8], (unsigned long long)f[9],
                      (unsigned long long)f[10], (unsigned long long)qcpu, (unsigned long long)qgpu,
                      (unsigned long long)mp[0], (unsigned long long)mp[1], (unsigned long long)mp[2], (unsigned long long)mp[3]);
        }
    }
    if (total > 50000 && atomic_fetch_add(&logged, 1) < 8)
        nvlog("WindowServer frame: %llu ms = commit->GPU start %llu ms + GPU %llu ms + GPU end->done %llu ms, %lu part(s)%s",
              total / 1000, q / 1000, g / 1000, dn / 1000, (unsigned long)parts, gs > 0 ? "" : " (no GPU timing)");
    uint64_t l = atomic_load(&last);
    if (!l) { atomic_compare_exchange_strong(&last, &l, now); return; }
    if (now - l < 5000000000ull || !atomic_compare_exchange_strong(&last, &l, now)) return;
    const uint64_t k = atomic_exchange(&n, 0), u = atomic_exchange(&untimed, 0), t = k > u ? k - u : 0;
    const uint64_t ts = atomic_exchange(&tSum, 0), qs = atomic_exchange(&qSum, 0), gsu = atomic_exchange(&gSum, 0),
                   ds = atomic_exchange(&dSum, 0), ps = atomic_exchange(&pSum, 0);
    const uint64_t tm = atomic_exchange(&tMax, 0), qm = atomic_exchange(&qMax, 0), gm = atomic_exchange(&gMax, 0), dm = atomic_exchange(&dMax, 0);
    if (!k) return;
    nvlog("WindowServer frames (5 s): %llu, avg %.1f ms (max %.1f) = commit->GPU %.1f (max %.1f) + GPU %.1f (max %.1f) + "
          "end->done %.1f (max %.1f) ms; %.1f parts each; %llu without GPU timing",
          k, ts / 1000.0 / k, tm / 1000.0, t ? qs / 1000.0 / t : 0, qm / 1000.0, t ? gsu / 1000.0 / t : 0, gm / 1000.0,
          t ? ds / 1000.0 / t : 0, dm / 1000.0, (double)ps / k, u);
}
// The command buffer has finished (or failed): every hold it still has is released, and what was waiting is published.
static void nvmtl_ws_mark_ready(NVMTLCommandBuffer *cb) {
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    if (!holds) return;
    nvmtl_ws_mark_diag(holds);   // <wsmark>
    NSArray *ids; @synchronized (nvmtl_ws_lock()) { ids = holds->ids.allObjects; }
    NSMutableArray *settled = [NSMutableArray new];
    for (NSNumber *n in ids) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    (void)nvmtl_ws_publish_settled(settled, nil);
}
static _Atomic int nvmtl_app_marks_on = -1;
static _Atomic uint64_t nvmtl_app_marks_checked;
static const void *const nvmtl_app_marks_key = &nvmtl_app_marks_key;
@interface NVMTLAppSurfaceHolds : NSObject { @public NSMutableSet<NSNumber *> *ids; } @end
@implementation NVMTLAppSurfaceHolds @end
static BOOL nvmtl_app_surf_sync_on(void) {
    static int eligible = -1;
    if (eligible < 0) {
        const char *me = getprogname();
        const int isWS = me && !strcmp(me, "WindowServer");
        const char *e = getenv("NVMTL_APP_SURF_SYNC");
        const char *sa = getenv("NVMTL_SCHEDULE_AFTER_SURFACE_WRITES");
        eligible = (!isWS && nvmtl_vk_vendor() == 0x8086 && !(e && e[0] == '0') && !(sa && sa[0] == '1')) ? 1 : 0;
    }
    if (!eligible) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_app_marks_on) < 0 || now - atomic_load(&nvmtl_app_marks_checked) > 1000000000ull) {
        const int on = nvmtl_vk_app_surf_mark(0, 0) == 0;
        if (on != atomic_exchange(&nvmtl_app_marks_on, on))
            nvlog("app surface sync: %s", on ? "cross-process XGDR sel 6/7 (scheduled releases at submit)" : "fallback (_scheduleAfterPublish waits for GPU)");
        atomic_store(&nvmtl_app_marks_checked, now);
    }
    return atomic_load(&nvmtl_app_marks_on) == 1;
}
static BOOL nvmtl_ws_app_sync_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *me = getprogname();
        const int isWS = me && !strcmp(me, "WindowServer");
        const char *e = getenv("NVMTL_APP_SURF_SYNC");
        on = (isWS && nvmtl_vk_vendor() == 0x8086 && !(e && e[0] == '0')) ? 1 : 0;
    }
    return on == 1;
}
static void nvmtl_app_mark_pending(NVMTLCommandBuffer *cb) {
    if (!nvmtl_app_surf_sync_on()) return;
    NSMutableArray<NVMTLTexture *> *texs = nil;
    NSMutableArray<NSNumber *> *ids = nil;
    NSMutableSet<NSNumber *> *seen = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) {
            NVMTLTexture *r = t->_parent ?: t;
            if (!r->_surf) continue;
            NSNumber *n = @(IOSurfaceGetID(r->_surf));
            if (!seen) { seen = [NSMutableSet new]; texs = [NSMutableArray new]; ids = [NSMutableArray new]; }
            if ([seen containsObject:n]) continue;
            [seen addObject:n];
            [texs addObject:r];
            [ids addObject:n];
        }
    }
    if (!ids.count) return;
    NSMutableSet<NSNumber *> *marked = [NSMutableSet setWithCapacity:ids.count];
    for (NSNumber *n in ids) {
        if (nvmtl_vk_app_surf_mark(n.unsignedIntValue, 1) != 0) {
            for (NSNumber *m in marked) (void)nvmtl_vk_app_surf_mark(m.unsignedIntValue, 0);
            return;
        }
        [marked addObject:n];
    }
    for (NVMTLTexture *r in texs) {
        if (r->_hostImg || (r->_hostShadow && !r->_gpuOnlyTile4)) {
            @synchronized (nvmtl_surface_sync(r)) {
                uint32_t seed = 0;
                if (!nvmtl_noseed() && IOSurfaceLock(r->_surf, kIOSurfaceLockAvoidSync, NULL) == kIOReturnSuccess)
                    IOSurfaceUnlock(r->_surf, kIOSurfaceLockAvoidSync, &seed);
                r->_surfSeed = seed ? seed : IOSurfaceGetSeed(r->_surf);
                r->_surfSynced = YES;
            }
        }
    }
    NVMTLAppSurfaceHolds *holds = [NVMTLAppSurfaceHolds new];
    holds->ids = marked;
    objc_setAssociatedObject(cb, nvmtl_app_marks_key, holds, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    cb->_scheduleAfterPublish = NO;
}
static BOOL nvmtl_app_part_landed(NVMTLCommandBuffer *cb, NSUInteger index) {
    NVMTLAppSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_app_marks_key);
    if (!holds) return NO;
    if (!holds->ids.count || index >= cb->_parts.count) return YES;
    NVMTLSubmissionPart *part = cb->_parts[index];
    if (![part isKindOfClass:[NVMTLSubmissionPart class]] || !part->surfaces.count) return YES;
    for (NVMTLTexture *t in part->surfaces) {
        NVMTLTexture *r = t->_parent ?: t;
        if (!r->_surf || (!r->_hostImg && !r->_hostShadow)) continue;
        const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
        NSNumber *n = @(sid);
        if (![holds->ids containsObject:n]) continue;
        BOOL later = NO;
        for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
            NVMTLSubmissionPart *next = cb->_parts[i];
            if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *other in next->surfaces) {
                NVMTLTexture *oroot = other->_parent ?: other;
                if (oroot->_surf && (uint32_t)IOSurfaceGetID(oroot->_surf) == sid) { later = YES; break; }
            }
        }
        if (!later) {
            [holds->ids removeObject:n];
            (void)nvmtl_vk_app_surf_mark(sid, 0);
        }
    }
    return YES;
}
static void nvmtl_app_mark_ready(NVMTLCommandBuffer *cb) {
    NVMTLAppSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_app_marks_key);
    if (!holds) return;
    objc_setAssociatedObject(cb, nvmtl_app_marks_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    for (NSNumber *n in holds->ids) (void)nvmtl_vk_app_surf_mark(n.unsignedIntValue, 0);
}
static void nvmtl_ws_wait_app_surfaces(NVMTLSubmissionPart *part) {
    if (!nvmtl_ws_app_sync_on() || !part || !part->resources) return;
    uint32_t sids[64];
    uint32_t nsids = 0;
    for (id o in part->resources) {
        if (![o isKindOfClass:[NVMTLTexture class]]) continue;
        NVMTLTexture *t = (NVMTLTexture *)o;
        NVMTLTexture *r = t->_parent ?: t;
        if (!r->_surf || r->_wsScanout) continue;
        if (part->surfaces && ([part->surfaces containsObject:t] || [part->surfaces containsObject:r])) continue;
        const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
        if (!sid) continue;
        BOOL dup = NO;
        for (uint32_t k = 0; k < nsids; k++) if (sids[k] == sid) { dup = YES; break; }
        if (!dup && nsids < 64u) sids[nsids++] = sid;
    }
    if (nsids) (void)nvmtl_vk_app_surf_wait(sids, nsids);
}
static void nvmtl_surface_finish_writes(NVMTLCommandBuffer *cb) {
    nvmtl_ws_mark_ready(cb);
    nvmtl_app_mark_ready(cb);
    @synchronized ([NVMTLCommandBuffer class]) {
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (id key in [writes.allKeys copy]) {   // <wtl>
            NVMTLPendingSurfaceWrite *write = writes[key];
            if (!write->buffer || write->buffer == cb) [writes removeObjectForKey:key];
        }
        if (!writes.count) [nvmtl_surface_writers removeObjectForKey:cb->_queue];
    }
}

@implementation NVMTLSubmissionPart
- (void)dealloc {
    if (inflight) {
        nvlog("commit: G-SUB BUG - a part submitted ahead reached dealloc unfinished; finishing it now");
        if (nvmtl_gsub_finish(self) != 0) {
            (void)CFBridgingRetain(resources); (void)CFBridgingRetain(surfaces); (void)CFBridgingRetain(scratch);
            memset(&commands, 0, sizeof commands);
            return;
        }
    }
    if (commands.cb) nvmtl_vk_cmd_abandon(&commands);
}
@end

static NSMutableArray<NVMTLCommandBuffer *> *nvmtl_pending_buffers;
static BOOL nvmtl_pumping;
static void nvmtl_pump_buffers(void);
static BOOL nvmtl_async_commit_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_ASYNC_COMMIT"); on = !(e && e[0] == '0');
        nvlog("commit: %s (NVMTL_ASYNC_COMMIT=%s)", on ? "ASYNC (default) - execution worker, submit ahead, queue capacity enforced" : "synchronous (NVMTL_ASYNC_COMMIT=0)", e ? e : "unset"); }
    return on;
}
static _Atomic unsigned long long gSkipEmpty;
static int nvmtl_skip_empty_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SKIP_EMPTY"); on = !(e && e[0] == '0');
        nvlog("commit: empty submission parts %s (NVMTL_SKIP_EMPTY=%s)", on ? "are NOT submitted" : "are submitted as before b78", e ? e : "unset"); }
    return on;
}

@implementation NVMTLCommandBuffer (EventSubmission)
- (void)nvmtlReserveQueue {
    if (_reservation) return;
    NVMTLQueueReservation *r = [NVMTLQueueReservation new]; r->buffer = self;
    _reservation = r;
    if (!_queue->_reservations) _queue->_reservations = [NSMutableArray new];
    [_queue->_reservations addObject:r];
}
- (void)nvmtlReleaseReservation {
    if (_reservation) [_queue->_reservations removeObjectIdenticalTo:_reservation];
    _reservation = nil;
}
- (void)nvmtlSealPartWithSignal:(id)event value:(uint64_t)value restart:(BOOL)restart {
    if (!_parts) _parts = [NSMutableArray new];
    nvmtl_g79_flush(self);
    if (_c.cb && _surfDirty.count) {
        for (NVMTLTexture *s in _surfDirty) {
            NVMTLTexture *r = s->_parent ? s->_parent : s;
            if (r->_hostShadow && !r->_gpuOnlyTile4 && r->_hostState > 0 && r->_hostBuf.buf) {
                uint32_t fx = 0, fy = 0, fw = r->_i.w, fh = r->_i.h;
                BOOL flush = YES;
                if (r->_hostShadowNeedFull) {
                    r->_hostShadowNeedFull = NO;
                } else if (!_shadowMulti && _shadowTex == r) {
                    if (_shadowDirty == 0) flush = NO;
                    else if (_shadowDirty == 1) {
                        int32_t x0 = _shadowDx0, y0 = _shadowDy0, x1 = _shadowDx1, y1 = _shadowDy1;
                        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
                        if (x1 > (int32_t)r->_i.w) x1 = (int32_t)r->_i.w;
                        if (y1 > (int32_t)r->_i.h) y1 = (int32_t)r->_i.h;
                        if (x1 <= x0 || y1 <= y0) flush = NO;
                        else { fx = (uint32_t)x0; fy = (uint32_t)y0; fw = (uint32_t)(x1 - x0); fh = (uint32_t)(y1 - y0); }
                    }
                }
                if (flush) nvmtl_vk_cmd_flush_host_shadow(&_c, &r->_i, &r->_hostLin, &r->_hostBuf, r->_hostOff, (uint32_t)r->_hostRow, fx, fy, fw, fh);
            }
        }
    }
    if (!restart && _c.cb) {
        if (nvmtl_ws_gpu_scale_on()) {
            const uint32_t gpw = atomic_load_explicit(&g_ws_panel_pw, memory_order_acquire);
            const uint32_t gph = atomic_load_explicit(&g_ws_panel_ph, memory_order_acquire);
            const uint32_t psw = atomic_load_explicit(&g_ws_panel_scan_w, memory_order_acquire);
            const uint32_t psh = atomic_load_explicit(&g_ws_panel_scan_h, memory_order_acquire);
            if (gpw >= 640u && gph >= 480u && psw == gpw && psh == gph) {
                if (g_ws_unscaled_scanout) {
                    os_unfair_lock_lock(&g_ws_unscaled_lk);
                    g_ws_unscaled_scanout = nil;
                    os_unfair_lock_unlock(&g_ws_unscaled_lk);
                }
            } else {
                NVMTLTexture *found = nil;
                uint32_t pw = 0, ph = 0;
                for (NVMTLTexture *s in _surfDirty) {
                    NVMTLTexture *r = s->_parent ? s->_parent : s;
                    if (!r->_surf) continue;
                    const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
                    if (!r->_wsScanout && !nvmtl_ws_is_scanout_size(sid, r->_i.w, r->_i.h)) continue;
                    const uint32_t pf = (uint32_t)IOSurfaceGetPixelFormat(r->_surf);
                    if (pf != 0x42475241u && pf != 0x6c313072u) continue;
                    if (nvmtl_ws_panel_target_for_scanout(sid, r->_i.w, r->_i.h, &pw, &ph)) { found = r; break; }
                }
                for (NSInteger pi = (NSInteger)_parts.count - 1; !found && pi >= 0; pi--) {
                    NVMTLSubmissionPart *prev = _parts[(NSUInteger)pi];
                    if (![prev isKindOfClass:[NVMTLSubmissionPart class]]) continue;
                    for (NVMTLTexture *s in prev->surfaces) {
                        NVMTLTexture *r = s->_parent ? s->_parent : s;
                        if (!r->_surf) continue;
                        const uint32_t sid = (uint32_t)IOSurfaceGetID(r->_surf);
                        if (!r->_wsScanout && !nvmtl_ws_is_scanout_size(sid, r->_i.w, r->_i.h)) continue;
                        const uint32_t pf = (uint32_t)IOSurfaceGetPixelFormat(r->_surf);
                        if (pf != 0x42475241u && pf != 0x6c313072u) continue;
                        if (nvmtl_ws_panel_target_for_scanout(sid, r->_i.w, r->_i.h, &pw, &ph)) { found = r; break; }
                    }
                }
                if (!_wsDisplaySwap && nvmtl_ws_defer_scale_on()) {
                    if (found) {
                        os_unfair_lock_lock(&g_ws_unscaled_lk);
                        g_ws_unscaled_scanout = found;
                        os_unfair_lock_unlock(&g_ws_unscaled_lk);
                    }
                } else {
                    NVMTLTexture *pendingScan = nil;
                    if (!found && _wsDisplaySwap && !_surfDirty.count && nvmtl_ws_defer_scale_on()) {
                        os_unfair_lock_lock(&g_ws_unscaled_lk);
                        pendingScan = g_ws_unscaled_scanout;
                        g_ws_unscaled_scanout = nil;
                        os_unfair_lock_unlock(&g_ws_unscaled_lk);
                    } else if (found) {
                        os_unfair_lock_lock(&g_ws_unscaled_lk);
                        if (g_ws_unscaled_scanout == found) g_ws_unscaled_scanout = nil;
                        os_unfair_lock_unlock(&g_ws_unscaled_lk);
                    }
                    if (!found && pendingScan && pendingScan->_surf) {
                        const uint32_t psid = (uint32_t)IOSurfaceGetID(pendingScan->_surf);
                        const uint32_t ppf = (uint32_t)IOSurfaceGetPixelFormat(pendingScan->_surf);
                        if ((pendingScan->_wsScanout || nvmtl_ws_is_scanout_size(psid, pendingScan->_i.w, pendingScan->_i.h)) &&
                            (ppf == 0x42475241u || ppf == 0x6c313072u) &&
                            nvmtl_ws_panel_target_for_scanout(psid, pendingScan->_i.w, pendingScan->_i.h, &pw, &ph)) {
                            found = pendingScan;
                            if (!_resources) _resources = [NVMTLResSet new];
                            [(NVMTLResSet *)_resources addObject:found];
                            if (!_surfDirty) _surfDirty = [NSMutableSet new];
                            [_surfDirty addObject:found];
                        }
                    }
                    if (found && pw >= 640u && ph >= 480u) {
                        const uint32_t sid = (uint32_t)IOSurfaceGetID(found->_surf);
                        const uint32_t pf = (uint32_t)IOSurfaceGetPixelFormat(found->_surf);
                        BOOL cbFull = YES;
                        uint32_t px0 = 0, py0 = 0, px1 = pw, py1 = ph;
                        if (nvmtl_ws_scale_dirty_on() && found->_hostShadow && !_shadowMulti &&
                            _shadowTex == found && _shadowDirty == 1 && found->_i.w > 0 && found->_i.h > 0) {
                            int32_t sx0 = _shadowDx0 - 2; if (sx0 < 0) sx0 = 0;
                            int32_t sy0 = _shadowDy0 - 2; if (sy0 < 0) sy0 = 0;
                            int32_t sx1 = _shadowDx1 + 2; if (sx1 > (int32_t)found->_i.w) sx1 = (int32_t)found->_i.w;
                            int32_t sy1 = _shadowDy1 + 2; if (sy1 > (int32_t)found->_i.h) sy1 = (int32_t)found->_i.h;
                            if (sx1 > sx0 && sy1 > sy0) {
                                uint32_t tx0 = (uint32_t)(((uint64_t)sx0 * pw) / found->_i.w);
                                uint32_t ty0 = (uint32_t)(((uint64_t)sy0 * ph) / found->_i.h);
                                uint32_t tx1 = (uint32_t)((((uint64_t)sx1 * pw) + found->_i.w - 1u) / found->_i.w) + 1u;
                                uint32_t ty1 = (uint32_t)((((uint64_t)sy1 * ph) + found->_i.h - 1u) / found->_i.h) + 1u;
                                if (tx0 > 0) tx0--;
                                if (ty0 > 0) ty0--;
                                tx0 &= ~3u;
                                if (tx1 > pw) tx1 = pw;
                                if (ty1 > ph) ty1 = ph;
                                if (tx1 > tx0 && ty1 > ty0 && !(tx0 == 0 && ty0 == 0 && tx1 == pw && ty1 == ph)) {
                                    cbFull = NO;
                                    px0 = tx0; py0 = ty0; px1 = tx1; py1 = ty1;
                                }
                            }
                        }
                        uint32_t compSid = 0;
                        BOOL sameFrame = NO;
                        uint32_t rx0 = 0, ry0 = 0, rx1 = pw, ry1 = ph;
                        nvmtl_ws_comp_slot *compSlot = nvmtl_ws_comp_acquire(
                            sid, found->_i.w, found->_i.h, pw, ph, pf, found->_i.fmt, _wsDisplaySwap,
                            cbFull, px0, py0, px1, py1, &compSid, &sameFrame, &rx0, &ry0, &rx1, &ry1);
                        if (compSlot) {
                            if (nvmtl_vk_cmd_compute_scale_rect_to_host(&_c, &found->_i, &compSlot->buf, pw, ph, compSlot->pitch, pf, rx0, ry0, rx1, ry1) == 0 ||
                                nvmtl_vk_cmd_blit_scale_to_host(&_c, &found->_i, &compSlot->img) == 0) {
                                _wsScaledSrcSid = sid;
                                _wsScaledCompSid = compSid;
                                _wsScaledSameFrame = sameFrame;
                            } else {
                                os_unfair_lock_lock(&g_ws_comp_lk);
                                compSlot->dirty = 2;
                                compSlot->dx0 = compSlot->dy0 = compSlot->dx1 = compSlot->dy1 = 0;
                                os_unfair_lock_unlock(&g_ws_comp_lk);
                            }
                        }
                    }
                }
            }
        } else if (g_ws_unscaled_scanout) {
            os_unfair_lock_lock(&g_ws_unscaled_lk);
            g_ws_unscaled_scanout = nil;
            os_unfair_lock_unlock(&g_ws_unscaled_lk);
        }
    }
    _shadowTex = nil; _shadowDirty = 0; _shadowMulti = NO;
    for (uint8_t k = 0; k < _roTile4PendN; k++) { _roTile4Pend[k] = nil; _roTile4PendSeed[k] = 0; _roTile4PendGen[k] = 0; }
    _roTile4PendN = 0;
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->commands = _c;
    memset(&_c, 0, sizeof(_c));
    part->resources = [(NVMTLResSet *)_resources nvmtlTakeAll]; part->surfaces = [_surfDirty copy];
    // Another process may read an IOSurface once its writer is scheduled, and nothing orders its queue after ours.
    // On Intel Xe (userptr, no cross-process dma_resv), default ON for non-WindowServer processes so WindowServer
    // never samples a half-written app/browser/SecurityAgent IOSurface; WindowServer uses nvSurfWaitReady instead.
    static int after = -1;
    if (after < 0) {
        const char *e = getenv("NVMTL_SCHEDULE_AFTER_SURFACE_WRITES");
        if (e && *e) after = (e[0] == '1') ? 1 : 0;
        else {
            const int isWS = getprogname() && !strcmp(getprogname(), "WindowServer");
            after = (!isWS && nvmtl_vk_vendor() == 0x8086) ? 1 : 0;
        }
    }
    const BOOL isIntel = (nvmtl_vk_vendor() == 0x8086);
    NVMTLTexture *drawable = _present ? (_present->_parent ?: _present) : nil;
    for (NVMTLTexture *s in part->surfaces) if (after && (isIntel || s != drawable)) _scheduleAfterPublish = YES;
    part->scratch = [_scratch copy]; part->signalEvent = event; part->value = value;
    part->encoders = _nEnc - _nEncSealed; _nEncSealed = _nEnc;
    if (_g79Sig.count) { part->signals = [_g79Sig copy]; [_g79Sig removeAllObjects]; }
    [_parts addObject:part];
    [_surfDirty removeAllObjects]; [_scratch removeAllObjects];
    _e78Ring = nil; _e78RingOff = 0;
    _surfInDoneCount = 0;
    memset(_g79BRing, 0, sizeof _g79BRing); memset(_g79BLen, 0, sizeof _g79BLen);
    if (restart) {
        if (!_resources && ([(NVMTLResSet *)part->resources count] || part->scratch.count)) _resources = [NVMTLResSet new];
        for (id o in (NVMTLResSet *)part->resources) [(NVMTLResSet *)_resources addObject:o];
        for (id o in part->scratch) [(NVMTLResSet *)_resources addObject:o];
    }
    if (restart && nvmtl_vk_cmd_begin(&_queue->_q, &_c)) {
        _cbError = [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorOutOfMemory
            userInfo:@{NSLocalizedDescriptionKey:@"Could not allocate recording after event boundary"}];
    }
}
- (void)nvmtlMaybeAutoSplitPart { [self nvmtlMaybeAutoSplitPartLarge:NO]; }
- (void)nvmtlMaybeAutoSplitPartLarge:(BOOL)large {
    static int splitN = -1, explicitEnv = 0;
    if (splitN < 0) {
        const char *e = getenv("NVMTL_XE_APP_SPLIT");
        if (e && *e) { splitN = atoi(e); explicitEnv = 1; }
        else splitN = 0;
        if (splitN < 0) splitN = 0;
        if (splitN > 0) nvlog("commit: auto-split CBs every %d encoders (NVMTL_XE_APP_SPLIT=%s)", splitN, e);
    }
    if (!splitN || _committed || _cbError || !_c.cb || _c.in_rp || _stTwins.count) return;
    const NSUInteger need = (!explicitEnv && large) ? 2 : (NSUInteger)splitN;
    if ((_nEnc - _nEncSealed) < need) return;
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!_committed && !_cbError && _c.cb && !_c.in_rp && !_stTwins.count && (_nEnc - _nEncSealed) >= need)
            [self nvmtlSealPartWithSignal:nil value:0 restart:YES];
    }
}
- (void)nvmtlRecordWait:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        BOOL self_ = NO;
        for (NSArray *p in _g79Promised) if (p[0] == event && [p[1] unsignedLongLongValue] >= value) { self_ = YES; break; }
        BOOL held = !self_ && [event respondsToSelector:@selector(signaledValue)]
            && ((uint64_t(*)(id,SEL))objc_msgSend)(event, @selector(signaledValue)) >= value;
        if (self_ || held) {
            if (_g79C2C && nvmtl_g79_on(NVMTL_G79_WFOLD)) { _g79Owed = YES; nvmtl_g79_count(G79C_WAITFOLD); }
            else if (_c.cb) { nvmtl_vk_cmd_barrier(&_c); _g79Owed = NO; _g79C2C = NO; }
            nvmtl_g79_count(self_ ? G79C_WAITSELF : G79C_WAITHELD);
            return;
        }
        nvmtl_g79_count(G79C_WAITSPLIT);
    }
    const BOOL hasWork = (_nEnc != _nEncSealed) || _surfDirty.count || _scratch.count || _g79Sig.count
        || _stTwins.count || [(NVMTLResSet *)_resources count] > 0;
    if (hasWork) [self nvmtlSealPartWithSignal:nil value:0 restart:YES];
    else if (!_parts) _parts = [NSMutableArray new];
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->waitEvent = event; part->value = value; [_parts addObject:part];
}
- (void)nvmtlRecordSignal:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        if (!_g79Sig) _g79Sig = [NSMutableArray new];
        if (!_g79Promised) _g79Promised = [NSMutableArray new];
        [_g79Sig addObject:@[event, @(value)]]; [_g79Promised addObject:@[event, @(value)]];
        nvmtl_g79_count(G79C_SIGRIDE);
        return;
    }
    [self nvmtlSealPartWithSignal:event value:value restart:YES];
}
- (void)nvmtlDispatchHandlers:(NSArray *)handlers scheduled:(BOOL)scheduled {
    if (!handlers.count) return;
    dispatch_queue_t order;
    dispatch_queue_t target;
    // the class, not the queue: apps may hold @synchronized(queue) while they wait for this command buffer
    @synchronized ([NVMTLCommandQueue class]) {
        if (!_queue->_callbackOrderQueue) {
            dispatch_queue_attr_t qa = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
            _queue->_callbackOrderQueue = dispatch_queue_create("com.nvmtl.command-callbacks", qa);
        }
        order = _queue->_callbackOrderQueue;
        target = _queue->_completionQueue ?: dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0);
    }
    for (NSUInteger i = 0; i < handlers.count; ++i) {
        dispatch_group_enter(_callbackGroup);
        if (scheduled) dispatch_group_enter(_scheduledGroup);
    }
    dispatch_async(order, ^{
        dispatch_sync(target, ^{
            for (MTLCommandBufferHandler handler in handlers) {
                handler(self);
                if (scheduled) dispatch_group_leave(self->_scheduledGroup);
                dispatch_group_leave(self->_callbackGroup);
            }
        });
    });
}
- (void)nvmtlMarkScheduled {
    if (_scheduleAfterPublish) return;
    [_completionCondition lock];
    if (!_wasScheduled) {
        _wasScheduled = YES; _cbstatus = MTLCommandBufferStatusScheduled;
        NSArray *handlers = [_scheduledHandlers copy]; [_scheduledHandlers removeAllObjects];
        [self nvmtlDispatchHandlers:handlers scheduled:YES];
        [_completionCondition broadcast];
    }
    [_completionCondition unlock];
}
- (void)nvmtlCollectDeviceTiming:(nvk_cmdbuf *)commands {
    if (!commands->timing.valid) { _gpuTimingInvalid = YES; return; }
    if (!_gpuTimingSeen) { _gpuTiming = commands->timing; _gpuTimingSeen = YES; }
    else {
        _gpuTiming.end_tick = commands->timing.end_tick;
        _gpuTiming.host_after_ns = commands->timing.host_after_ns;
    }
}
- (void)nvmtlFinishExecution:(NSError *)error {
    // <wtl>
    // The ahead pass can run on another thread (nvmtl_ahead_kick). Close the parts to it first, so it cannot submit a
    // part this loop has already passed: that part's fence and its in-flight slot would never come back.
    @synchronized ([NVMTLCommandBuffer class]) { _partsRetiring = YES; }
    // </wtl>
    if (_scheduleAfterPublish) { _scheduleAfterPublish = NO; [self nvmtlMarkScheduled]; }
    for (NSUInteger i = _nextPart; i < _parts.count; i++) {
        NVMTLSubmissionPart *p = _parts[i];
        if (![p isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        if (__atomic_load_n(&p->submitting, __ATOMIC_ACQUIRE)) {
            pthread_mutex_lock(&nvmtl_sub_wait_mu);
            while (__atomic_load_n(&p->submitting, __ATOMIC_ACQUIRE))
                pthread_cond_wait(&nvmtl_sub_wait_cv, &nvmtl_sub_wait_mu);
            pthread_mutex_unlock(&nvmtl_sub_wait_mu);
        }
        if (!p->inflight) continue;
        int result = nvmtl_gsub_finish(p);
        nvmtl_hostcopy_release(p);
        if (!result) [self nvmtlCollectDeviceTiming:&p->commands];
        else _gpuTimingInvalid = YES;
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:p];
        }
    }
    if (!error) {
        for (dispatch_block_t action in _presentations) action();
    }
    [_presentations removeAllObjects]; _present = nil;
    double deviceStart = 0, deviceEnd = 0;
    if (!error && _gpuTimingSeen && !_gpuTimingInvalid)
        (void)nvmtl_vk_interval_seconds(&_gpuTiming, &deviceStart, &deviceEnd);
    nvmtl_ws_frame_diag(self, deviceStart, deviceEnd, _parts.count, error != nil);   // <wsmark>
    nvmtl_surface_finish_writes(self);
    [self nvmtlReleaseWsSwap];
    [_completionCondition lock];
    _gpuStart = deviceStart; _gpuEnd = deviceEnd;
    _legacyKernelEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    _cbError = error; _cbstatus = error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    _executionDone = YES;
    [_completionCondition broadcast];
    [_completionCondition unlock];
    @synchronized ([NVMTLCommandBuffer class]) { [_parts removeAllObjects]; }   // <wtl>
    // A finished command buffer lets go of everything only its GPU work needed: the setBytes ring and the scratch
    // buffers it filled, and any resources still listed on it. Apple's command buffers do the same. An app's
    // autorelease pool can keep thousands of finished command buffers alive during a long loop (Geekbench 7 does),
    // and holding these until the command buffer itself died filled VRAM until allocations were refused.
    [_scratch removeAllObjects]; _e78Ring = nil; _e78RingOff = 0; memset(_g79BRing, 0, sizeof _g79BRing);
    [(NVMTLResSet *)_resources removeAllObjects]; [_stTwins removeAllObjects];
    // Applications may retain completed command buffers. Pending overwrite
    // bookkeeping must not keep their IOSurfaces and VRAM alive indefinitely.
    [_surfOverwrites removeAllObjects]; _surfOverwrites = nil;
    if (!error) nvmtl_res2_cb_done(self);
    [self nvmtlReleaseCapacity];
    [self nvmtlReleaseWsScaled];
}
- (void)nvmtlFinishCallbacks {
    [_completionCondition lock];
    NSArray *handlers = [_handlers copy]; [_handlers removeAllObjects];
    [self nvmtlDispatchHandlers:handlers scheduled:NO];
    _completionReady = YES;
    [_completionCondition broadcast]; [_completionCondition unlock];
}
static unsigned nvmtl_gsub_cap(void) {
    static int cap = -1;
    if (cap < 0) {
        const char *e = getenv("NVMTL_GSUB_INFLIGHT");
        const int isIntel = (nvmtl_vk_vendor() == 0x8086);
        const int isIntelWS = (isIntel && getprogname() && !strcmp(getprogname(), "WindowServer"));
        int v = (e && *e) ? atoi(e) : (isIntelWS ? 8 : (isIntel ? 4 : 16));
        cap = v < 1 ? 1 : v > 32 ? 32 : v;
        nvlog("commit: G-SUB submit-ahead %s, at most %d parts in flight (NVMTL_GSUB_INFLIGHT=%s)",
              nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) ? "ON" : "off", cap, e ? e : "unset");
    }
    return (unsigned)cap;
}
static BOOL nvmtl_gsub_ahead_on(void) { return nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) && nvmtl_gsub_cap(); }
static NSMapTable *nvmtl_evfold_submitted;
static _Atomic unsigned long long gEvFold, gEvFoldEmpty;
static BOOL nvmtl_evfold_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_EVFOLD"); on = !(e && e[0] == '0');
        nvlog("commit: sub1 EVFOLD %s - an event wait whose signal is already in the channel %s (NVMTL_EVFOLD=%s)",
              on ? "ON" : "off", on ? "is ordered by the channel, no CPU hold" : "is held until the CPU reads the signal", e ? e : "unset"); }
    return on;
}
static uint64_t nvmtl_evfold_promised(id event) {
    return event ? [[nvmtl_evfold_submitted objectForKey:event] unsignedLongLongValue] : 0;
}
static void nvmtl_evfold_promise(id event, uint64_t value) {
    if (!event || !nvmtl_evfold_on()) return;
    if (!nvmtl_evfold_submitted) nvmtl_evfold_submitted = [NSMapTable weakToStrongObjectsMapTable];
    if (value > nvmtl_evfold_promised(event)) [nvmtl_evfold_submitted setObject:@(value) forKey:event];
}
static void nvmtl_evfold_promise_part(NVMTLSubmissionPart *part) {
    if (part->signalEvent) nvmtl_evfold_promise(part->signalEvent, part->value);
    for (NSArray *s in part->signals) nvmtl_evfold_promise(s[0], [s[1] unsignedLongLongValue]);
}
static void nvmtl_evfold_census(_Atomic unsigned long long *c, const char *what) {
    const unsigned long long k = atomic_fetch_add(c, 1) + 1;
    if (!(k & (k - 1))) nvlog("commit: sub1 EVFOLD %llu %s", k, what);
}
static void nvmtl_gsub_census(void) {
    const unsigned long long k = atomic_load(&gsub_ahead);
    if (k & (k - 1)) return;
    uint64_t s[9]; nvmtl_vk_gsub_nvk_stats(s, 9);
    nvlog("commit: G-SUB %llu parts submitted ahead, peak %llu in flight | NVK %s submits %llu acquires %llu cpuwaits %llu slotwaits %llu fifowaits %llu deferred %llu reaped %llu waits %llu",
          k, (unsigned long long)atomic_load(&gsub_peak), s[0] == ~0ull ? "G-SUB ABSENT" : s[0] ? "async" : "SYNC (NVRM_ASYNC=0)",
          (unsigned long long)s[1], (unsigned long long)s[2], (unsigned long long)s[3], (unsigned long long)s[4],
          (unsigned long long)s[5], (unsigned long long)s[6], (unsigned long long)s[7], (unsigned long long)s[8]);
}
// A texture over a copy-backed buffer must refresh the same bytes as a direct
// buffer binding. Keep direct managed-buffer writeback and copy each backing once.
static NSArray<NVMTLBuffer *> *nvmtl_submission_copies(NSSet *resources, BOOL writtenOnly) {
    NSMutableSet<NVMTLBuffer *> *copies = nil;
    for (id resource in resources) {
        NVMTLBuffer *buffer = nil;
        if ([resource isKindOfClass:[NVMTLBuffer class]]) buffer = resource;
        else if ([resource isKindOfClass:[NVMTLTexture class]]) {
            NVMTLTexture *texture = resource;
            if (writtenOnly && texture->_usage != MTLTextureUsageUnknown &&
                !(texture->_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget))) continue;
            buffer = texture->_backBuf ?: (texture->_parent ? texture->_parent->_backBuf : nil);
        }
        if (buffer && buffer->_hostPtr && !buffer->_hostRO && !writtenOnly) (void)nvmtl_buffer_is_host_ro(buffer);
        if (!buffer || ((!buffer->_hostPtr || buffer->_hostRO) && !buffer->_shadow.map)) continue;
        if (!copies) copies = [NSMutableSet new];
        [copies addObject:buffer];
    }
    return copies.allObjects;
}
static void nvmtl_prepare_submission_copies(NVMTLSubmissionPart *part) {
    if (part->copyInputsPrepared) return;
    // A sealed part's membership and its buffers' backing modes do not change.
    // The ahead pass can retry a held part many times: discover its upload
    // backings once, but refresh their bytes only when it actually submits.
    part->copyInputs = nvmtl_submission_copies(part->resources, NO);
    part->hostWriteOutputs = nvmtl_submission_copies(part->resources, YES);
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (buffer->_hostPtr && !buffer->_hostRO) { part->hasHostCopies = YES; break; }
    }
    if (!part->hasHostCopies) {
        for (NVMTLBuffer *buffer in part->hostWriteOutputs) {
            if (buffer->_hostPtr && !buffer->_hostRO) { part->hasHostCopies = YES; break; }
        }
    }
    part->copyInputsPrepared = YES;
}
static void nvmtl_gsub_ahead_pass(BOOL onlyIfPumping, BOOL tryLock) {
    if (tryLock) {
        if (pthread_mutex_trylock(&nvmtl_ahead_mutex) != 0) { nvmtl_ahead_kick(); return; }
    } else {
        pthread_mutex_lock(&nvmtl_ahead_mutex);
    }
    for (int round = 0; round < 64; round++) {
        const unsigned long long evBefore = atomic_load(&gEvFold);
        NSMutableSet *blockedQueues = nil;
        BOOL stopPass = NO;
        for (;;) {
            NVMTLCommandBuffer *subCb = nil;
            NVMTLSubmissionPart *subPart = nil;
            nvmtl_inflight *f = NULL;
            @synchronized ([NVMTLCommandBuffer class]) {
                if (onlyIfPumping && !nvmtl_pumping) { stopPass = YES; break; }
                BOOL roundDone = NO;
                for (NVMTLCommandBuffer *cb in nvmtl_pending_buffers) {
                    id q = cb->_queue;
                    if (!q) continue;
                    if (blockedQueues && [blockedQueues containsObject:q]) continue;
                    BOOL headReady = YES;
                    for (NVMTLQueueReservation *r in cb->_queue->_reservations) {
                        NVMTLCommandBuffer *b = r->buffer;
                        if (!b) continue;
                        if (b == cb) break;
                        if (!b->_committed || b->_commitMarking) { headReady = NO; break; }
                    }
                    if (!headReady) { roundDone = YES; break; }
                    if (cb->_executionDone || cb->_partsRetiring || cb->_cbError) continue;
                    // a commit still putting its kernel marks in (nvmtlSubmitWithEvents) must not reach the GPU before them
                    if (!cb->_committed || cb->_commitMarking) { roundDone = YES; break; }   // <wtl>
                    if (cb->_nextSubmit < cb->_nextPart) cb->_nextSubmit = cb->_nextPart;
                    while (cb->_nextSubmit < cb->_parts.count) {
                        if (atomic_load(&gsub_inflight) >= nvmtl_gsub_cap()) { roundDone = YES; break; }
                        NVMTLSubmissionPart *part = cb->_parts[cb->_nextSubmit];
                        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) break;
                        if (part->claimed || __atomic_load_n(&part->submitting, __ATOMIC_RELAXED)) { roundDone = YES; break; }
                        if (part->waitEvent) {
                            if (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value) {
                                if (!blockedQueues) blockedQueues = [NSMutableSet new];
                                [blockedQueues addObject:q];
                                break;
                            }
                            part->waitFolded = YES; cb->_nextSubmit++;
                            nvmtl_evfold_census(&gEvFold, "event waits ordered by the channel (no CPU hold)");
                            continue;
                        }
                        if (!part->commands.cb) {
                            if (!blockedQueues) blockedQueues = [NSMutableSet new];
                            [blockedQueues addObject:q];
                            break;
                        }
                        if (!part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
                            if (!nvmtl_evfold_on() || cb->_nextSubmit + 1 >= cb->_parts.count) {
                                if (!blockedQueues) blockedQueues = [NSMutableSet new];
                                [blockedQueues addObject:q];
                                break;
                            }
                            [cb nvmtlMarkScheduled];
                            if (!cb->_legacyKernelStart) cb->_legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
                            nvmtl_vk_cmd_abandon(&part->commands);
                            part->aheadEmpty = YES; cb->_nextSubmit++;
                            nvmtl_evfold_promise_part(part);
                            nvmtl_evfold_census(&gEvFoldEmpty, "empty split parts retired by the ahead pass");
                            continue;
                        }
                        nvmtl_prepare_submission_copies(part);
                        if (part->hasHostCopies) {
                            static int hold = -1;
                            if (hold < 0) { const char *e = getenv("NVMTL_GSUB_HOSTPTR_LIFT"); hold = (e && *e && *e != '0') ? 0 : 1; }
                            if (hold && nvmtl_hostcopy_conflict(part)) {
                                if (!blockedQueues) blockedQueues = [NSMutableSet new];
                                [blockedQueues addObject:q];
                                break;
                            }
                        }
                        f = nvmtl_vk_inflight_new();
                        if (!f) { roundDone = YES; break; }
                        nvmtl_hostcopy_acquire(part);
                        __atomic_store_n(&part->submitting, YES, __ATOMIC_RELEASE);
                        subCb = cb;
                        subPart = part;
                        break;
                    }
                    if (subPart || roundDone) break;
                }
            }
            if (!subPart) break;
            for (NVMTLBuffer *buffer in subPart->copyInputs) nvmtl_buffer_sync_in(buffer);
            if (!subCb->_legacyKernelStart) subCb->_legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            if (nvmtl_ws_app_sync_on() && nvmtl_ws_kernel_waits() && !subCb->_wsOffscreenWait)
                [subCb nvmtlMarkScheduled];
            nvmtl_ws_wait_app_surfaces(subPart);
            const int r = nvmtl_vk_submit_begin(&subPart->commands, f);
            if (!r) [subCb nvmtlMarkScheduled];
            @synchronized ([NVMTLCommandBuffer class]) {
                subCb->_nextSubmit++;
                if (r) {
                    nvmtl_hostcopy_release(subPart);
                    nvmtl_vk_inflight_free(f);
                    subPart->aheadFailed = r;
                } else {
                    subPart->inflight = f;
                    nvmtl_evfold_promise_part(subPart);
                    const unsigned long long n = atomic_fetch_add(&gsub_inflight, 1) + 1;
                    if (n > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, n);
                    atomic_fetch_add(&gsub_ahead, 1);
                }
            }
            pthread_mutex_lock(&nvmtl_sub_wait_mu);
            __atomic_store_n(&subPart->submitting, NO, __ATOMIC_RELEASE);
            pthread_cond_broadcast(&nvmtl_sub_wait_cv);
            pthread_mutex_unlock(&nvmtl_sub_wait_mu);
            if (!r) nvmtl_gsub_census();
            else { stopPass = YES; break; }
        }
        if (stopPass || atomic_load(&gEvFold) == evBefore) break;
    }
    pthread_mutex_unlock(&nvmtl_ahead_mutex);
}
- (BOOL)nvmtlAdvancePart {
    if (_executionDone) return NO;
    if (_cbError) { [self nvmtlFinishExecution:_cbError]; return YES; }
    if (_nextPart >= _parts.count) { [self nvmtlFinishExecution:nil]; return YES; }
    NVMTLSubmissionPart *part = _parts[_nextPart];
    BOOL ahead;   // claimed under the class lock: the commit-time pass stops at a claimed part
    for (;;) {
        BOOL waitSub = NO;
        @synchronized ([NVMTLCommandBuffer class]) {
            if (__atomic_load_n(&part->submitting, __ATOMIC_ACQUIRE)) {
                waitSub = YES;
            } else {
                ahead = part->inflight || part->aheadFailed;
                part->claimed = YES;
            }
        }
        if (!waitSub) break;
        pthread_mutex_lock(&nvmtl_sub_wait_mu);
        while (__atomic_load_n(&part->submitting, __ATOMIC_ACQUIRE))
            pthread_cond_wait(&nvmtl_sub_wait_cv, &nvmtl_sub_wait_mu);
        pthread_mutex_unlock(&nvmtl_sub_wait_mu);
    }
    if (part->waitEvent && !ahead && !part->waitFolded) {
        if (![part->waitEvent respondsToSelector:@selector(signaledValue)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot wait on an event from another backend"}]];
            return YES;
        }
        uint64_t have = ((uint64_t(*)(id,SEL))objc_msgSend)(part->waitEvent,@selector(signaledValue));
        if (have < part->value) { @synchronized ([NVMTLCommandBuffer class]) { part->claimed = NO; } return NO; }
    }
    if (!ahead && part->commands.cb && !part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_vk_cmd_abandon(&part->commands);
        const unsigned long long k = atomic_fetch_add(&gSkipEmpty, 1);
        if (!k || ((k + 1) & 0xFFF) == 0) nvlog("commit: %llu empty submission parts NOT submitted (no encoder, no resources) - each WAS a full submit + wait", k + 1);
    }
    if (part->commands.cb || ahead) {
        const BOOL hadHostCopy = part->hostCopyInflight;
        int result;
        if (!part->inflight && !part->aheadFailed) {
            if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            nvmtl_prepare_submission_copies(part);
            for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
            nvmtl_inflight *f = nvmtl_vk_inflight_new();
            if (f) {
                if (nvmtl_ws_app_sync_on() && nvmtl_ws_kernel_waits() && !self->_wsOffscreenWait)
                    [self nvmtlMarkScheduled];
                nvmtl_ws_wait_app_surfaces(part);
                result = nvmtl_vk_submit_begin(&part->commands, f);
                if (!result) {
                    [self nvmtlMarkScheduled];
                    result = nvmtl_vk_submit_finish(f);
                } else {
                    [self nvmtlMarkScheduled];
                }
                nvmtl_vk_inflight_free(f);
            } else {
                [self nvmtlMarkScheduled];
                result = nvmtl_vk_submit_wait(&part->commands);
            }
        } else {
            [self nvmtlMarkScheduled];
            if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            result = part->inflight ? nvmtl_gsub_finish(part) : part->aheadFailed;
        }
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:part];
        }
        if (result == 0) [self nvmtlCollectDeviceTiming:&part->commands];
        BOOL published = result == 0;
        if (published) {
            const BOOL appSynced = nvmtl_app_part_landed(self, _nextPart);
            // the GPU has finished this part: its surfaces' kernel marks are released (nvmtl_ws_part_landed) before the
            // surface work below, which takes the surface's own lock
            NSMutableArray *settled = [NSMutableArray new];
            for (NVMTLTexture *texture in nvmtl_ws_part_landed(self, _nextPart, settled)) {
                NVMTLTexture *rt = texture->_parent ?: texture;
                const BOOL skipSeed = appSynced && (rt->_hostImg || (rt->_hostShadow && !rt->_gpuOnlyTile4));
                if (!(skipSeed ? [texture nvmtlSurfaceOutDirtied:YES] : [texture nvmtlSurfaceOut])) published = NO;
            }
            if (!nvmtl_ws_publish_settled(settled, self)) published = NO;
            for (NVMTLBuffer *buffer in nvmtl_submission_copies(part->resources, YES)) nvmtl_buffer_sync_out(buffer);
        }
        nvmtl_hostcopy_release(part);
        if (hadHostCopy && nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
        if (!published) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:result ? @"GPU event segment submission failed" : @"Could not publish event segment writes"}]];
            return YES;
        }
    }
    if (part->signalEvent) {
        if (![part->signalEvent respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(part->signalEvent,@selector(setSignaledValue:),part->value);
    }
    for (NSArray *s in part->signals) {
        id event = s[0];
        if (![event respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(event, @selector(setSignaledValue:), [s[1] unsignedLongLongValue]);
    }
    @synchronized ([NVMTLCommandBuffer class]) { _parts[_nextPart++] = [NSNull null]; }   // <wtl>
    if (_nextPart == _parts.count) { nvtrace("COMPLETE cb %p t=%llu", (__bridge void *)self, (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000));
        [self nvmtlFinishExecution:nil]; }
    return YES;
}
- (void)nvmtlSubmitWithEvents {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (_committed) return;
        [self nvmtlReserveQueue];
        _committed = YES; _commitMarking = YES;
        _wsCommitNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);   // <wsmark>
        if (!__atomic_load_n(&_rep, __ATOMIC_ACQUIRE)) __atomic_store_n(&_rep, nvmtl_ep_enter(), __ATOMIC_RELEASE);
        [_completionCondition lock]; _cbstatus = MTLCommandBufferStatusCommitted; [_completionCondition unlock];
        [self nvmtlSealPartWithSignal:nil value:0 restart:NO];
    }
    // the commit's kernel marks can wait for the accelerator lock, so they go in outside the class lock (see
    // nvmtl_ws_mark_pending). This command buffer is committed and holds its queue reservation, but nothing submits it
    // (_commitMarking stops the submit-ahead pass) or completes it (it is not pending yet) before its marks are in.
    nvmtl_ws_mark_pending(self);
    nvmtl_app_mark_pending(self);
    @synchronized ([NVMTLCommandBuffer class]) {
        _commitMarking = NO;
        nvmtl_surface_register_writes(self);
        if (!nvmtl_pending_buffers) nvmtl_pending_buffers = [NSMutableArray new];
        [nvmtl_pending_buffers addObject:self];
        nvmtl_pump_buffers();
    }
}
@end

static void nvmtl_pump_buffers_sync(void) {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (nvmtl_pumping) return;
        nvmtl_pumping = YES;
        BOOL progress;
        do {
            progress = NO;
            for (NVMTLCommandBuffer *cb in [nvmtl_pending_buffers copy]) {
                NSMutableArray *reservations = cb->_queue->_reservations;
                while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                    [reservations removeObjectAtIndex:0];
                if (reservations.firstObject != cb->_reservation) continue;
                if ([cb nvmtlAdvancePart]) progress = YES;
                if (cb->_executionDone) {
                    [cb nvmtlReleaseReservation];
                    [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                    [cb nvmtlFinishCallbacks];
                }
            }
        } while (progress);
        nvmtl_pumping = NO;
    }
}

static uint64_t nvmtl_pump_generation;
static BOOL nvmtl_commit_ahead_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_COMMIT_AHEAD"); on = !(e && e[0] == '0');
        nvlog("commit: submit-ahead %s (NVMTL_COMMIT_AHEAD=%s)", on ? "also runs at commit while the worker waits" : "runs on the worker only", e ? e : "unset"); }
    return on;
}
// <wtl>
// The commit-time ahead pass submits (host copies in, vkQueueSubmit) with the class lock held. On the committing thread
// that stalled WindowServer's window drags on the 2.3.6 kexts within a few thousand flips, so a commit only asks for a
// pass and returns; one pass at a time runs on nvmtl.ahead. A request that arrives while a
// pass runs makes it run once more, so no commit is left waiting for the worker.
static atomic_int nvmtl_ahead_state; // 0 idle, 1 running, 2 running and asked again
static void nvmtl_ahead_kick(void) {
    static dispatch_once_t once; static dispatch_queue_t ahead;
    dispatch_once(&once, ^{ ahead = dispatch_queue_create("nvmtl.ahead", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
    if (atomic_exchange(&nvmtl_ahead_state, 2) != 0) return;
    dispatch_async(ahead, ^{
        do {
            atomic_store(&nvmtl_ahead_state, 1);
            @autoreleasepool { nvmtl_gsub_ahead_pass(YES, NO); }
            int running = 1;
            if (atomic_compare_exchange_strong(&nvmtl_ahead_state, &running, 0)) break;
        } while (1);
    });
}
// </wtl>
static void nvmtl_pump_buffers(void) {
    static dispatch_once_t once; static dispatch_queue_t worker;
    const BOOL async = nvmtl_async_commit_on();
    if (async) dispatch_once(&once, ^{
        dispatch_queue_attr_t qa = dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0);
        worker = dispatch_queue_create("nvmtl.execution", qa);
    });
    if (!async) { nvmtl_vk_clock_refresh(); nvmtl_pump_buffers_sync(); return; }
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_pending_buffers.count) return;
        ++nvmtl_pump_generation;
        if (nvmtl_pumping) {
            // the worker may be blocked on an earlier part; without this the commit is scheduled only after that wait
            if (nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();   // <wtl>
            return;
        }
        nvmtl_pumping = YES;
        if (nvmtl_ws_app_sync_on() && nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
        dispatch_async(worker, ^{
            for (;;) { @autoreleasepool {
                nvmtl_vk_clock_refresh();
                if (nvmtl_gsub_ahead_on()) {
                    if (nvmtl_ws_app_sync_on() && nvmtl_commit_ahead_on()) nvmtl_ahead_kick();
                    else nvmtl_gsub_ahead_pass(NO, YES);
                }
                NSArray *batch; uint64_t generation;
                @synchronized ([NVMTLCommandBuffer class]) {
                    batch = [nvmtl_pending_buffers copy]; generation = nvmtl_pump_generation;
                }
                BOOL progress = NO;
                for (NVMTLCommandBuffer *cb in batch) {
                    BOOL eligible;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        NSMutableArray *reservations = cb->_queue->_reservations;
                        while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                            [reservations removeObjectAtIndex:0];
                        eligible = reservations.firstObject == cb->_reservation;
                    }
                    if (!eligible) continue;
                    if ([cb nvmtlAdvancePart]) progress = YES;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        if (cb->_executionDone) {
                            [cb nvmtlReleaseReservation];
                            [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                            [cb nvmtlFinishCallbacks];
                        }
                    }
                }
                @synchronized ([NVMTLCommandBuffer class]) {
                    if (!progress && generation == nvmtl_pump_generation) {
                        nvmtl_pumping = NO; return;
                    }
                }
            } }
        });
    }
}

static uint64_t nvmtl_event_read(NSCondition *condition, uint64_t *storage) {
    [condition lock]; uint64_t value = *storage; [condition unlock]; return value;
}
static void nvmtl_event_signal(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, uint64_t value) {
    NSMutableArray *ready = [NSMutableArray new];
    [condition lock];
    if (value > *storage) *storage = value;
    value = *storage;
    for (NSArray *notification in notifications)
        if ([notification[1] unsignedLongLongValue] <= value) [ready addObject:notification];
    [notifications removeObjectsInArray:ready];
    [condition broadcast]; [condition unlock];
    for (NSArray *notification in ready) {
        MTLSharedEventListener *listener = notification[0];
        MTLSharedEventNotificationBlock block = notification[2];
        dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
    }
    nvmtl_pump_buffers();
}
static void nvmtl_event_notify(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, MTLSharedEventListener *listener,
                              uint64_t wanted, MTLSharedEventNotificationBlock block) {
    if (!listener || !block) return;
    [condition lock]; uint64_t value = *storage;
    if (value < wanted) [notifications addObject:@[listener, @(wanted), [block copy]]];
    [condition unlock];
    if (value >= wanted) dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
}
static BOOL nvmtl_event_wait(NSCondition *condition, uint64_t *storage, uint64_t wanted, uint64_t milliseconds) {
    NSDate *deadline = milliseconds == UINT64_MAX ? nil : [NSDate dateWithTimeIntervalSinceNow:(double)milliseconds / 1000.0];
    [condition lock];
    while (*storage < wanted) {
        if (!milliseconds) break;
        if (deadline) { if (![condition waitUntilDate:deadline]) break; }
        else [condition wait];
    }
    BOOL done = *storage >= wanted; [condition unlock]; return done;
}
