# Changelog

Versions are the kext's `CFBundleVersion`. "Booted" means the version ran on the test laptop (Legion 5 15IAX10, Arrow Lake iGPU `8086:7D67`); "built" means it compiled and has not been run. Prereleases with a binary: v0.0.27, v0.0.35, v0.0.36, v0.0.38, v0.0.45, v0.0.46 and v0.0.47.

## v0.12 (2026-12-29, fork on 137618a -- cross-process app IOSurface sync, userptr hold batching & MSAA/depth ipark)

- `XeGfxAccel` (`kexts/XeGfxAccel/accel/nvrm-accel.cpp`): added isolated `gAppSurfPend[64]` table, `XGDR` selector `6` (`nvXeAppSurfMark`, non-WS only) and selector `7` (`nvXeAppSurfWait`, batch up to 16 SIDs, `debug.xegfx_app_surf_wait_ms` default `40 ms`), crash-safe `nvAppSurfClearPid(fPid)` in `IOAccelXeGfxDRMClient::{stop,free,clientClose}`, and sysctls `debug.xegfx_app_surf_{sync,wait_ms,marks,waits,timeouts,wait_max_us}`.
- `XeGfx` (`shim/src/xnu/xg_vm.cpp`, `shim/src/fbsd/xg_vm.c`): `xg_vm_x_hold_user` advances across physically contiguous `getPhysicalSegment` runs; `vm_fault_quick_hold_pages` batches `xg_vm_mtx` lookups/inserts in 64-page chunks and allocates `h->slab` lazily (skipping slab allocation when pages are already held by another process).
- `XeMTLDriver` (`plugin/{NVMTLDevice.m,NVMTLEventSync.m,NVMTLObjects.m,nvmtl_vk.c,nvmtl_vk.h}`): replaced blocking `_scheduleAfterPublish` on app `IOSurface` writes with cross-process `XGDR` sel `6`/`7` sync (`NVMTL_APP_SURF_SYNC=0` disables) releasing `scheduled` at submit, releasing GPU-backed app marks per-part via `nvmtl_app_part_landed` while skipping the second `IOSurfaceLock/Unlock` in `nvmtlSurfaceOutDirtied:`, keeping `WindowServer` ahead submission strictly on `nvmtl.ahead` (`nvmtl_ahead_kick()` from `nvmtl.execution`) and signaling `nvmtlMarkScheduled` after `copyInputs` sync before `nvmtl_ws_wait_app_surfaces` on scanout composites; lowered default non-WS Intel `nvmtl_gsub_cap` `6 -> 4`; skipped sealing empty parts before `MTLSharedEvent` waits in `nvmtlRecordWait:`; broadened `nvmtl_app_is_tile4_surface` to `w >= 64 && h >= 64 && w * h >= 65536` (covering Chromium strip tiles such as `1600x248`, `1532x194`, `1536x192`, `3392x480`), retired `_hostShadow` Tile4 images to `ipark`, and marked `_resolve` shadow dirty in `nvmtlEndRenderEncoding`; extended `ipark` (`NVMTL_IMGPARK_MAX1` `64 -> 128 MiB`, `NVMTL_IMGPARK_BYTES` `256 -> 384 MiB`) via `ipark_take_ex` to pool MSAA and depth-stencil textures.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `SLPC=1850 MHz`, `debug.xegfx_app_surf_sync=1`, `app_surf_timeouts=0`, `surface_gpu_timeouts=0`, `iop_async_drop=0`, `0` new `.ips` crashes): `WindowServer` `userptr` import (`imp=`) med `44-58 us` (max `299 us` over 1,550 frames, #2 worst `80 us`); `DRAG_AGY` `136.5-145.3 -> 155.2 FPS` (`238` flips / `1.533 s`, `drop=0`); `AGY_GPU` `EVFOLD` empty split parts `64+ -> 0`, `G-SUB` peak `4`, `multisample ShaderWrite` `128+ -> 4`, `__ulock_wait2` `15 -> 7`; `WindowServer` `nvmtl_ahead_mutex` waits `89 -> 0 ms` and `nvmtl.execution` app-surface waits `70 -> 0 ms`; with `DynamicNotch` closed (removing its `407 ms` `AXUIElementSetAttributeValue` `y=30<->43` interference), `Antigravity` Fill (`1100x760 -> 1680x954`) reached `46.3 steps/s` (`15` steps / `323.7 ms`, max gap `53.5 ms`, `y_revs=0`; cold first fill `365.4 ms`, `y_revs=0`, vs `v0.11` `23.2 steps/s` / `622 ms`), `Antigravity` Unfill `30.3-30.4 steps/s` (`11` steps / `362 ms`, max gap `69.6-72.3 ms`, `y_revs=0`, vs `v0.11` `15.7 steps/s` / `446 ms` / max `142 ms`), and `System Settings` Fill `80.3 steps/s` (`23` steps / `286.3 ms`, max gap `17.8 ms`).

## v0.11 (2026-12-29, fork on 137618a -- WS GuC HIGH priority, VM batch alloc, app Tile4 & Fill fluency)

- `XeGfx` (`shim/include/xg_fd.h`, `shim/src/xnu/xg_fd.cpp`, `shim/src/fbsd/xg_fd.c`, `shim/src/fbsd/xg_vm.c`, `shim/src/xnu/xg_kext.cpp`): allowed `_windowserver` (`euid == 88`) `PRIV_SCHED_SETPRIORITY` in `priv_check` so `WindowServer` receives `GUC_CLIENT_PRIORITY_HIGH (512)` while non-WS apps stay on `LOW (128)`; added contiguous `OBJT_SWAP` batch page allocation in `xg_vm_alloc_obj` controlled by `debug.xegfx_vm_batch` (default `64`, `1..64`, single `memset` across `r->kva` when `VM_ALLOC_ZERO` is set).
- `XeMTLDriver` (`plugin/{NVMTLDevice.m,NVMTLEventSync.m,NVMTLObjects.m,nvmtl_vk.c}`): raised `NVMTL_HOSTBUF_REAP_MAX` `64 -> 256`; enabled `g_mpark` for all Intel (`0x8086`) processes (`NVMTL_NO_MEMPARK=1` disables, non-WS cap `64` slots / `320 MiB`, `NVMTL_MPARK_APP_MB` `16..1024`, `NVMTL_MPARK_MAX1` `64 -> 128 MiB` with `80/96/112/128 MiB` buckets); applied `nvmtl_vk_maybe_apply_xe_fmtlist` on MSAA `PixelFormatView` textures; raised non-WS Intel `nvmtl_gsub_cap` `2 -> 6`; promoted non-WS Intel single-plane `BGRA`/`RGBA` `IOSurface` render targets (`>=256x256`, `Unknown` or `RenderTarget`, `NVMTL_XE_APP_TILE4=0` or `/Library/GPUBundles/noapptile4` disables) to `Tile4` + `CCS_E` (`wantSt` drops non-WS `Unknown` storage bit, dirty-rect host flush kept active, `nvmtl_host_shadow_cpu_mirror` syncs `replaceRegion:`); disabled default non-WS `NVMTL_XE_APP_SPLIT` (`splitN=0`, env override kept) and set `nvmtl.execution` and `com.nvmtl.command-callbacks` to `QOS_CLASS_USER_INTERACTIVE`.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `WindowServer` logs `vk: queue global priority=512 (ws=1 sysui=0)`; `debug.xegfx_vm_batch` `5 x 24 MiB` map median `191.77 ms` (`batch=1`) -> `101.04 ms` (`batch=16`) -> `99.10 ms` (`batch=64`, min `84.83 ms`); 10-scenario warm runs: `DOCK_MAG_OPEN` `163.2 / 163.7 FPS`, `DRAG_MAIN_SET` `160.7 / 163.3 FPS`, `DOCK_MAG_AGY_OPEN` `163.9 / 165.0 FPS`, `DRAG_AGY` `136.5 / 145.3 FPS`, `ZOOM_SETTINGS_R2` `82.0 / 82.0 FPS` (`DIAG` `84.2 FPS`), `ZOOM_LEGION_R2` `77.7 / 77.7 FPS`, `ZOOM_AGY_R2` `73.3 / 73.2 FPS` (`DIAG` `78.8 FPS`), `DOCK_MAG_IDLE` `152.7 / 163.0 FPS`; `WSFRAME` `dn` med/p95/max `64 / 150 / 1426 us` (was `4942 us`), `qgpu >30 ms = 2` / max `30.3 ms`, `delete_image` `seq_done` waits `109 -> 0` (`602` on `com.nvmtl.hostbuf-reap`). `Antigravity` Fill (`1120x760 -> 1680x941`): real Fill window `18.8-21.2 FPS` (335-361 ms stalls) -> `49.3-63.0 FPS`; `AGY_GPU` `PASSTIME` total `721.9 -> 294.2-364.5 ms` (`3360x1882` med `10.6 -> 2.37-3.43 ms`, max single pass `42.0 -> 7.8-9.1 ms`); `CrGpuMain` `__ulock_wait2` `70 -> 15` (`anv_AllocateMemory` `30 -> 0`), `waitUntilScheduled` `17 -> 6`, `nvmtl.ahead` `execbuf` `67 -> 23`, `AGY_GPU` RSS `460 -> 253 MB`; `System Settings` Fill `78.1 FPS` (max gap `23.6 ms`) and Unfill `81.7` bounds steps/s (`293 ms`).

## v0.10 (2026-12-29, fork on 137618a -- ANV 16/64-bit SSBO blockify, ro-tile4 LRU, mpark & async reap)

- Mesa ANV (`userland/patches/mesa-xegfx.patch`): extended `intel_nir_blockify_uniform_loads.c` (`__APPLE__` + `has_lsc`, `ANV_XE_NO_SSBO_BLOCKIFY=1` disables) to blockify 16-bit and 64-bit uniform read-only (`ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER`) SSBO/UBO loads to 32-bit `load_{ubo,ssbo}_uniform_block_intel` and extended 64B cacheline rebasing to read-only 32-bit SSBO uniform block loads; added `nir_var_mem_ssbo` to post-rebase `nir_opt_load_store_vectorize` in `brw_nir.c`. `spv_anv_stats` / `dump_isa` (`13/13` hot `WindowServer` SPIR-V shaders `rc=0`): `552baab9` (`512b6240`) SIMD32 SENDs `71 -> 16`, cycles `9712 -> 6416` (`0` `send.ugm (16)` gathers); `883e6393` (`10180731`) SIMD32 SENDs `66 -> 12`, cycles `7680 -> 3892`; `a04eec3d` (`6a4c50a3`) SIMD8 SENDs `897 -> 840`, spills `8 -> 7`, fills `19 -> 18`, max live `171 -> 169`.
- `XeMTLDriver` (`plugin/{NVMTLObjects.h,NVMTLObjects.m,nvmtl_vk.c}`): expanded `ro-tile4` from 4 slots / 128 MiB to 16 slots / 192 MiB LRU (`_roTile4UseNs`, 50 ms grace window, lock-free destroy outside `g_ro_tile4_lk`, SRGB formats added, `_roTile4Pend[8]`, `nvlog_raw` -> `nvlog`); raised `NVMTL_MPARK_N` `128 -> 256`, `NVMTL_MPARK_BYTES` `384 -> 640 MiB`, and `mpark_max_fit` to `MIN(bucket * 2, 64 MiB)` while keeping `1.5x`-stepped buckets up to `64 MiB`; offloaded `NVMTLTexture->_hostBuf` and imported (`from_host_ptr`) `NVMTLBuffer` teardown (`nvmtl_vk_buffer_destroy` -> `mach_vm_deallocate` -> `_hostDealloc`) onto serial `com.nvmtl.hostbuf-reap` (cap `64`, `NVMTL_XE_SYNC_HOSTBUF_FREE=1` disables), capturing `(dptr, dlen)` before zeroing `_b`/`_shadow`.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `PASSTIME` `0db6a4d9` (`2942x1882`) p90/max `3184.6/3199.8 -> 1463.5/1485.3 us`, `883e6393` (`3360x2100`) `4957.6 -> 3909-3945 us`; 2 warm 10-scenario runs: `DOCK_MAG_IDLE` `164.5 / 164.4 FPS`, `DOCK_MAG_OPEN` `162.4 / 164.8 FPS`, `DRAG_MAIN_SET` `163.0 / 163.5 FPS`, `DOCK_MAG_AGY_OPEN` `162.3 / 161.5 FPS`, `DRAG_AGY` `135.2 / 139.2 FPS`, `ZOOM_SETTINGS_R2` `82.1 / 85.5 FPS`, `ZOOM_LEGION_R2` `76.5 / 78.8 FPS`, `ZOOM_AGY_R2` `72.2 / 69.9 FPS` (`DIAG` `74.1 FPS`), `REV_RESTORE` (`1660,60`) `77.4 / 73.0 FPS`; `WSFRAME` (`n=2488`) `dn` med `65 us` / p95 `141 us` / max `4.9 ms` (`>10 ms = 0`, down from `51.6 ms`), `qgpu >30 ms = 3` / max `34.6 ms` (down from `93.9 ms`), `mpark` `+281 hits / +39 steals / +1 miss`; 2 s CPU sample moved `372` `anv_xe_queue_seq_done` samples onto `com.nvmtl.hostbuf-reap` (`109` remaining on `delete_image` when bursts exceed the 64-item cap).

## v0.9 (2026-12-29, fork on 137618a -- HiDPI 1680x1050 @ 165 Hz fluency)

- Mesa ANV (`userland/patches/mesa-xegfx.patch`): replaced per-queue `xe_last_syncobj` with a 16-slot `xe_sync_ring` (`ANV_XE_SYNC_RING_SIZE`) and atomic `xe_submit_seq`/`xe_completed_seq`; added per-device `xe_retire_list` (`xe_retire_mutex`, 128 BO / 256 MiB cap, non-blocking `timeout_nsec=0` reap) and released `bo_cache.mutex` before `DRM_IOCTL_SYNCOBJ_WAIT` (synchronous fallback for `from_host_ptr`, external, and imported BOs); cleared `device->queues = NULL; device->queue_count = 0` in `anv_DestroyDevice`, wired `anv_device_xe_retire_drain`/`finish` into destroy and error unwind, and added OOM drain-and-retry after `gem_create`.
- `XeMTLDriver` (`plugin/{NVMTLEventSync.m,NVMTLObjects.h,NVMTLObjects.m,nvmtl_vk.c,nvmtl_vk.h,nvmtl_ws_scale_spv.h}`): raised `NVMTL_WS_MAX_SCALED` default `2 -> 3`, added `g_ws_nonscanout_sids[16]` to evict stale recycled SIDs, kept `NVMTL_XE_DEFER_SCALE` default at `0`, raised `NVMTL_MPARK_N` `64 -> 128` and lowered `NVMTL_MPARK_MIN1` `512 KiB -> 64 KiB`; regenerated `nvmtl_ws_scale_spv.h` as an `8x8` 4px/thread `uvec4` coalesced BDA dirty-rect compute shader with 4-slot dirty-rect tracking (`NVMTL_XE_SCALE_DIRTY`, default `1`) and `ViewportToNDC` `vb0`/`vb2` bbox extraction; enabled `VkImageFormatListCreateInfo` + `VK_IMAGE_CREATE_EXTENDED_USAGE_BIT` for `WindowServer` 4-Bpp `storage` images (`CCS_E`); gated `fbloop` pass splits and `nvmtl_self_tex_barrier` on `nvmtl_vk_pipeline_uses_frag_tex`; added static-seed read-only `Tile4` cache `ro-tile4` (`NVMTL_XE_RO_TILE4`, default `1`, 4 slots / 128 MiB cap, `>=4` unchanged `IOSurfaceGetSeed()` hits, deferred copy via `_roTile4Pend[4]` after `nvmtl_vk_cmd_end_render`).
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `DOCK_MAG_IDLE` `163.1 -> 165.2 FPS`, `DOCK_MAG_OPEN` `136.9 -> 163.3 FPS`, `DRAG_MAIN_SET` `149.0 -> 163.2 FPS`, `DOCK_MAG_AGY_OPEN` `157.1 -> 159.4 FPS`, `DRAG_AGY` `132.4 -> 135.7 FPS`, `ZOOM_SETTINGS_R2` `66.6 -> 68.6 FPS`, `ZOOM_LEGION_R2` `65.3 -> 67.7 FPS`, `ZOOM_AGY_R2` `54.3 -> 55.4-61.1 FPS`, `REV_RESTORE` `43.1 -> 57.6-68.9 FPS` (`REV_HIDE` finished in 0.4 s, last 0.5 s idle at 0 frames); `WSFRAME` (`n=1106`) `total avg 4492 -> 3902.5 us` (`med 4053.0 us`), `g med 726 -> 559.0 us`, `qcpu avg 754.5 -> 247.9 us`; `fmt=9999` `88` vs `b3d3117a` `47` (0 missed scales), full-screen `compute_scale` `670.8 -> 557.3-562.6 us`, partial rects `251x250 = 10 us`, `251x249 = 21 us`, `251x7 = 8 us`, `1780x853 = 210 us`; `b3d3117a` median `1374 -> 617.1 us` on `DRAG_SET+ZOOM_AGY` (`1227.7 us` in `REVEAL`); `ro-tile4` cached `3360x2100` surface `21` and `2944x480` surfaces `123/124/129/130/131/132`; CPU sample `__ulock_wait2` `504 -> 43`, `ResetCommandPool` `253 -> 0`, `nvmtlWaitExecutionDone:` `176 -> 0` (`anv_device_release_bo -> anv_xe_queue_seq_done=439` on background `delete_image` queue).

## v0.8 (2026-12-29, fork on 137618a -- native 2560x1600 @ 165 Hz fluency)

- Mesa ANV (`userland/patches/mesa-xegfx.patch`): added persistent `slab_parent` mapping on macOS so slab children skip per-alloc `drmNmxMmap`/`drmNmxMunmap` and coherent `clflushopt`; added `ANV_XE_RESIDENT_MEM` (default on, `=0` disables) with `xe_unbound_memory_objects` / `xe_unbound_image_private_objects` lists and per-queue `xe_last_syncobj` wait before `gem_close`; throttled `DRM_IOCTL_I915_GET_RESET_STATS` in `anv_i915_device_check_status` to `100 ms` (`ANV_XE_CHECK_STATUS_MS=0` disables); synced the `PAT 0` `writeback_incoherent` rule for unmapped GPU-only BOs (`ANV_XE_FORCE_SNOOP=1` overrides).
- `XeMTLDriver` (`plugin/NVMTLEventSync.m`, `plugin/NVMTLObjects.m`, `plugin/nvmtl_vk.c`): tracked live scanout `(w, h)` in `g_ws_scanout_sids` and evicted stale recycled SIDs so native `2560x1600` skips `nvmtl_vk_cmd_compute_scale_to_host` (`fmt=9999` count `0`); cleared `_wsScanout` on `GPUPass` input textures with live `st & 0x2u` demotion in `nvmtl_ws_mark_pending`; added a 1-element `VK_FORMAT_R16G16B16A16_SFLOAT` format list so 64-bit storage images keep `CCS_E`; filtered `DescriptorSet >= 2` in `nvmtl_spirv_bmask`, enabled `VkCopyDescriptorSet` on `was` and `STORAGE_BUFFER` slots (marking `chg` on buffer size/address change), hoisted `dummy_addr`, and bounded `nvmtl_address_snapshot` texture scanning by `hi_tex`.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, native `2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `vk_sub_bench` `N=300 devlocal` `sub med 137 -> 14 us`, `N=600 userptr` `390 -> 20 us`; `DOCK_MAG_OPEN` (System Settings) `83.6 -> 155.3 FPS`, `DOCK_MAG_AGY_OPEN` `132.9 -> 156.0 FPS`, `DOCK_MAG_IDLE` `151.9 FPS` (`16-17` flips/100ms steady), `DRAG_MAIN` (System Settings) `90.0 -> 153.7 FPS`, `ZOOM_AGY_R2` `87.5 -> 122.0 FPS` (`16-17` flips/100ms at end), `ZOOM_SETTINGS_R2` `62.5 -> 90.5 FPS`, `ZOOM_LEGION_R2` `53.3 -> 77.2 FPS`, `REV_RESTORE` `16-17` flips/100ms during the 300 ms animation, `DRAG_AGY` `110.9 FPS`.

## v0.7 (2026-12-29, fork on 137618a -- iGPU HiDPI & Stage Manager fluency)

- `XeGfx` (`xkpi/src/i915/xg_i915_exec.c`, `shim/src/xnu/xg_kext.cpp`, `xkpi/src/i915/i915_request.c`, `xkpi/src/i915/xg_display_s3.c`, `xkpi/src/i915/xg_display_extdp.c`, `shim/include/xg_{extdp,i915}.h`, `shim/src/xnu/xg_extdp_xnu.cpp`): added read-only `debug.xegfx_slpc` (`xg_i915_slpc_diag`, reports GuC SLPC waitboost and GT frequency, `1850 MHz` max / `1650 MHz` active), i915-reserved GGTT slots for display flips, and S3/extDP wake sync updates.
- `XeGfxAccel` / `XeGfxIntelFB` / `XeGfxExtFB` (`kexts/XeGfxAccel/accel/{nvrm-accel.cpp,xeflip_core.h,xeflip_glue.inc}`, `kexts/XeGfxIntelFB/intelfb.cpp`, `kexts/XeGfxExtFB/extfb.cpp`): added `debug.nvaccel_xeflip_gpu_scale` (default `1`, flips GPU-downscaled companion `IOSurface` instead of CPU SWAR scaling) and `debug.nvaccel_xeflip_panel_park` (`1` parks internal Pipe A `xeflip` while keeping external Pipe C active).
- `XeMTLDriver` (`plugin/{NVMTLDevice.m,NVMTLEventSync.m,NVMTLObjects.h,NVMTLObjects.m,nvmtl_vk.c,nvmtl_vk.h,nvmtl_ws_scale_spv.h}`): added 4-slot GPU compute downscale ring with `_wsScaledSameFrame`, `Tile4`/`CCS_E` write-target promotion with `_wsCapture` exclusion, per-command-buffer `_e78Ring` lifetime cleanup, `WSFRAME` `mp=` counters, `WindowServer`-only `g_mpark` (`>=512 KiB`, `NVMTL_MEMPARK=1` opt-in for other processes, `NVMTL_NO_MEMPARK=1` disables) with `ipark_steal_mem`, removed `VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT` from image allocations (`dev_addr=0` on image park/destroy so `<512 KiB` stays on ANV slab allocator), fixed `nvmtl_vk_budget_charge` double-charge on pool hits (`reused_out`), and page-rounded `buftex_room` to 4096 bytes.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`, `1680x1050` HiDPI = `3360x2100 -> 2560x1600`, `165 Hz`, `rtd3_state=3`, `stage=7`, `SLPC=1850 MHz`): `DOCK_MAG` (250 Hz, 350 steps x 4 ms) `162.2 FPS` with app open and `154.8 FPS` idle (`zeroBins=0`, `d_maps=0`); `ZOOM_AGY` went from `15 FPS` (`qgpu_max 52.3-81 ms`, worker `sys 374.6 ms` / `6.81 ms/CB`) to `55.4-68.5 FPS` (`zeroBins=0`, `qgpu_max 20.05 ms`, `d_mp=28/17/0`, worker `sys 135.43 ms` / `0.71 ms/CB`, `17.2 ms`/frame GPU time); `ZOOM_LEGION` `18 -> 44.2 FPS` (`qgpu_max 7.11 ms`); `ZOOM_SETTINGS` `59.7 FPS` (`qgpu_max 12.93 ms`); `REV_HIDE` `qgpu_max 69.6 -> 15.74 ms`; `REV_RESTORE` `60.8 FPS` (`qgpu_max 20.32 ms`).

## v0.6 (2026-12-20, fork on 137618a -- Display 14 external DP)

- `XeGfx` (`xkpi/src/i915/xg_display_extdp.c`, `shim/include/xg_extdp{,_core}.h`, `shim/src/xnu/xg_extdp_xnu.cpp`, `shim/src/xnu/xg_kext.cpp`): added Arrow Lake Display 14 (`XELPDP`) TC/C20/TBT/Pipe C external DP driver behind `xegfxextdp=probe|arm|desktop` (`xegfxextport=<0..3>`, `xegfxextmode=<idx>`), 36 MiB scanout buffer, I2C-over-DP-AUX (DDC/CI), and Pipe C DP audio (36 B ELD v2); `probe` performs 0 MMIO writes and 0 PCODE calls.
- `XeGfxExtFB 0.1.0` (`kexts/XeGfxExtFB/{extfb.cpp,Info.plist}`, `build/build_xegfxextfb.sh`): added standalone `IOFramebuffer` for Pipe C (`IOFBDependentIndex=1`, no `IONDRVSupport` dependency, `-xegfxextfboff` disables), `IOFramebufferI2CInterface` power-state gating, 120 s NVRAM boot guard (`xegfxextfb-starts`), lock-free `pmSleepWakeHandler`, and `sleepTap` / `familyDidWake` restoring `kIOFBNotifyDidWake`, `DidPowerOn`, and `pagingState`.
- `XeGfxIntelFB 0.10.25` / `XeGfxAGDC 0.1.2` / `XeGfxAccel 0.9.20`: under `xegfxextdp=desktop`, `XeGfxIntelFB` waits up to 4000 ms for `XeGfxExtFB` and sets `xegfx-intelfb-vram-ready` before `XeGfxAGDC` registers both heads (`idx >= 1` returns 8 bpc); `XeGfxAccel` registers head 4 (Pipe A) and head 1 (Pipe C) with `xf_place_avoid` separating dual `xeflip` GGTT slots; `tools/kpi_check.py` updated for the new KPI symbols.
- `tools/xegfx-extdp.c` & `tools/test_extdp_core.c`: added userspace CLI (`probe`, `status`, `bars`, `enable`, `disable`, `retrain`) and host register-model unit tests (`ALL PASSED (12/12 test suites)`).
- S3 sleep/wake (`xeintelfbsleep=1`): added `xg_extdp_on_suspend`, `xg_extdp_on_resume`, and `xg_i915_extdp_restore_ggtt` (rewrites 9216 scanout PTEs at GGTT `0x80fa0000`, calls `audio_wake(1)`, retries `enable()` up to 12x after 200 ms); removed `ddcSetPowered` from `pmSleepWakeHandler` on the PM root thread to avoid lock inversion.
- Verified on Legion Pro 5 `16IAX10` (`8086:7D67`) + `LG ULTRAGEAR`: TC1 and TC2 drive `2560x1440@143.973Hz` (`link=540000KHz x4`, `cr=1 eq=1`, `iir=00000000`, `debug.nvaccel_xeflip=1`), `extfb handoff: waited 550 ms (started=1 done=0)`, internal `1920x1200@165.00Hz` (`unit=0`) and external `2560x1440@144.00Hz` (`unit=1`) persist across reboot, `ddc(0x10): ok cur=54 max=100`, `aud: en=1 eld=36B`, boot guards `%00`, and 68 s S3 sleep + 4.468 s manual wake restored Pipe C (`attempt=1`), `DidWake true + 1 x false (0x0/0x0)`, DDC, and audio.

## v0.5 (2026-12-09..18, fork on 137618a -- Intel iGPU only)

- `XeGfx` (`shim/src/fbsd/xg_mem.c`, 2026-12-18): raised `xg_nw` atomic reserve to `XG_NW_CAP=4096` / `XG_NW_LOW=1024` with a double-check refill loop and routed only non-preemptible/atomic (`!irqs || at_irq || td_critnest || md_spinlock_count`) `M_NOWAIT` allocations to `xg_nw` (sleepable `M_NOWAIT` calls go directly to `IOMalloc`), fixing `_i915_active_add_request + 0x1d4` NULL-deref panic under `local_bh_disable()` and dropping `debug.xegfx_mem` `misses` from `9781` in 5 min to `0` across 3 S3 cycles.
- `XeGfx` / `XeGfxIntelFB` / `XeGfxAccel` (`xkpi/src/i915/xg_display_s3.c`, `shim/src/xnu/xg_kext.cpp`, `xkpi/src/i915/xg_i915_exec.c`, `kexts/XeGfxIntelFB/intelfb.cpp`, `kexts/XeGfxAccel/accel/{nvrm-accel.cpp,xeflip_glue.inc}`, 2026-12-18): added `xeintelfbsleep=1` ACPI S3 suspend/resume (`XeGfxResident` joined to `GFX0` PM tree, ioctl PM gate, `i915_pm_ops` + PCI Memory/BusMaster restore, Display 14 eDP 1.4 OLED cold bring-up + 4000 GOP GGTT PTE + Plane 1A/Cursor DDB/WM + TCON nits restore, 250 ms post-wake cursor slot/PTE + AUX restore in `XeGfxIntelFB`, 1000 ms `xeflip` re-arm + read-only `debug.xegfx_c10_vdr` in `XeGfxAccel`); 3 S3 cycles passed on `8086:7D67` + `ATNA60HS01-0` (`pw=00000c0f cdclk=003803be/c0000019 pclk=f0008401 cr=1 eq=1 dp=77/77/81 tr=0a tconf=c0000000 frm=6->9 surf=80000000`, `exec=6/6`, `WindowServer` preserved, `0` timeouts).
- `XeGfxIntelFB 0.10.25` (2026-12-14, `I-119`): cleared intermittent horizontal noise bands on the internal display path.
- `XeGfxAccel 0.9.20` (`kexts/XeGfxAccel/accel/xeflip_core.h`, 2026-12-17): fixed Display 14 `xf_scaler_phase()` (`PS_UV_RGB_PHASE` u2.13 + `PS_PHASE_TRIP`), scaled `PLANE_WM` / cleared `WM1..5` + SAGV watermarks, and added `PIPE_DSL` vblank evasion + `PS_WIN_POS=0` restore (default `debug.nvaccel_xeflip_scaler` stays `0`). Live MMIO check (`CDCLK_CTL 0x46000 = 0x003803be`, `480.0 MHz`, `2x = 960 MHz`; Display 14 silicon max `652.8 MHz`, `2x = 1,305.6 MHz`) confirmed `3840x2400 -> 2560x1600 @ 165 Hz` (`743.2 MHz * 2.25 = 1,672.2 MHz`, `CDCLK >= 836.1 MHz`) exceeds Display 14 hardware scaler bandwidth, so `xf_scaler_cdclk_ok()` keeps `1920x1200` HiDPI on the 16-thread CPU SWAR path (`~1.0 ms`/frame).
- `XeEncVT` (`plugin/xeencvt/xeenc_vk.c`) + `XeGfxAccel` (`nvrm-accel.cpp`) + `XeMTLDriver` (`plugin/NVMTLLibraryLoad.m`, `plugin/nvmtl_vk.c`) (2026-12-15): added GT1 RC6/`Wa_22016122933` encode fixes, sandbox `_sysconf` handling, `'XGDR'` selector `5` (`nvXeSurfWait`, fallback selector `2`), and AQP bitrate-drop QP compensation (`6 * log2(old/new)`, high-res min QP `22.0`, idle floor `24.5`), bringing wireless Sidecar `tier=xe-h264` (`22 Mbps`, `MaxKeyInt=0`) to ~55 fps (`CGDS_RATE`, `Enc_time 8-10 ms`, `drop_fps=0.00`, `Uplink PLR=0.00%`, `RTT 4-5 ms`). Isolated Intel shader cache into `spvcache-xe` and rebound `_getuid`/`_getgid` in `WindowServer` for ANV and delayed-load NVK (`nvmtl-mesa`); `WindowServer` boot CPU dropped `182.80 s -> 76.41 s -> 42.58 s` (cold `620` files; warm `1,110` files in `nvmtl-mesa`, `395` files / `6.4 MiB` / `0` misses in `spvcache-xe`).

- Removed `tools/hybrid/` dual-GPU/dGPU scripts and withheld hybrid hotplug/RTD3 code from this repository (moving to a separate `LegionHybrid` repository).
- `XeGfxIntelFB 0.10.25` (`kexts/XeGfxIntelFB/intelfb.cpp`): added Pipe A hardware LRR switching (`TRANS_VTOTAL_A`, `TRANS_VRR_VMAX_A` / `TRANS_VRR_FLIPLINE_A` / `TRANS_PUSH_A`, `DPCD[0x107]=0x80`) exposing native `ProMotion` (`165 <-> 60 Hz`, `verticalBlankingExtension=2856`) alongside fixed `120 Hz` and `60 Hz` modes (`debug.xeintelfb_promotion`, `debug.xeintelfb_rr_hw`, `debug.xeintelfb_hw_hz`, `debug.xeintelfb_10bit`).
- `XeGfxIntelFB 0.10.25`: expanded hardware cursor to 3 GGTT slots (`0xfffa0000`, `0xfef80000`, `0xfef40000`) with `CUR_SURFLIVE` avoidance, `512x512` `convertCursorImage` decoding, `clflushopt + mfence` cache-line flushes before `CUR_BASE` arming, `CUR_CTL -> CUR_POS -> CUR_BASE` write order, and frame-synced commits (`debug.xeintelfb_cur_sync=2`), eliminating Shake-to-Locate shrink tearing and ghosting; widened `measureHwHz100` wait to 25 ms (`59.90 Hz` in `60 Hz` lock, `165.16-165.70 Hz` active).
- `XeGfxAccel 0.9.20` (`kexts/XeGfxAccel/accel/`): enabled 1-frame async `xeflip` pipelining (`debug.nvaccel_xeflip_pipeline=1`), lowered `XF_PLACE_LO` to `0x08000000u`, and switched 16-thread SWAR 3:2 scaling to 32-row atomic chunks (`xfScaleRunChunks`); `drag_bench` `1920x1200` HiDPI at `ProMotion 165 Hz` measured `159.8-161.9 FPS` opaque and `163.4 FPS` blur (`98.2%` intervals at `6.06 ms`), `114.3 FPS` at `120 Hz`, and `58.0 / 59.4 FPS` at `60 Hz`.
- `XeMTLDriver` (`plugin/`, `build/build_plugin.sh`): added `xemtl_sidecar_shim_autoload()` constructor (`dlopen` `libxevencvt.dylib` in `avconferenced`, `SidecarDisplayAgent`, and `vcp*` for `SidecarFix-Xe`), expanded per-CB descriptor cache (`NVMTL_SCACHE_CAP=64`, `NVMTL_SCACHE_SLOTS=32`), exported only `_OBJC_*` symbols, fixed `NVMTLEventSync.m` `submitAhead` mutex/condvar synchronization and `_wsDisplaySwap` pacing, and made `nvmtl_vk_init()` retryable.
- `XeGfx.kext` / `XeGfxAGDC` / `XeGfxAccel` / `XeGfxIntelFB` (2026-12-13): switched `IOResourceMatch` to `IOKit` with `xegfx=1` auto-boot (`xegfx-auto-starts >= 2` NVRAM guard), skipped 30 s AuxKC `OSKextRequestResource` waits when embedded firmware matches, fixed `fbr_run()` (`(u64)surf + size > GUC_GGTT_TOP`) for Arrow Lake Media GT1 GuC/HuC overlap, added GT PM wake + `clflush` in `xg_i915_exec.c` and FreeBSD `hrtimer`/`idr` LKPI files, auto-armed AGDC+K5 and `NVAccel` on `xegfx=1` while skipping `deliverModeChange()` until `fbOpened`, and gated `xifbIopArmed()` on `xegfx-iop-live`.

## v0.4 (2026-12-08, fork on 137618a)

- `plugin/XeMTLPrefix.h`, `plugin/NVMTLDevice.m`, `kexts/XeGfxAccel/accel/xe/Info.plist`, `build/build_plugin.sh`: split the Metal bundle into `XeMTLDriver.bundle` (`XeMTL*`, 67 ObjC classes, Intel `0x8086` ANV) and `NVMTLDriver.bundle` (`NVMTL*`, NVIDIA `0x10de` NVK) with 0 class collisions so `WindowServer` and multi-GPU apps load both drivers in one process; kept `/Library/GPUBundles/nvmtl-ws-off` kill-switch for `WindowServer` on NVIDIA.
- `plugin/nvmtl_vk.c` & `plugin/NVMTLObjects.m`: enabled `VK_EXT_attachment_feedback_loop_layout` (`g_feedback_loop_ws`) for all processes (`NVMTL_NO_FBLOOP=1` disables), combined feedback-loop and input-attachment render-pass barriers on `VK_IMAGE_LAYOUT_GENERAL`, tracked self-reads across all `col[0..NVMTL_NCOL-1]` color slots, and preserved `_refl`/`_fc`/`_airNames`/`_arguments`/`_embedded` across `nvmtlSamplerPipeline` and `A8` clones; fixed macOS 26 `RenderBox` 2-MRT (`RGBA16Float` + `RG16Float` + `Stencil8`) layered icon alpha-0 holes (42/42 RGB+A sample points within +-1/255 of Apple M1 Pro, 10/10 system apps 1024/1024 center pixels `alpha >= 245`).
- `plugin/NVMTLDevice.m`: exposed both GPUs (`isLowPower=NO` on `0x10de`, `isLowPower=YES` on `0x8086`) to user/third-party apps and OpenGL-linked binaries when both displays are online (`debug.nvaccel_headless=0`), fixing `AppleMetalOpenGLRenderer` `gldChoosePixelFormat +767` NULL dereference (`0x80244`) in OBS and OpenGL apps while keeping `/System` and `/usr/libexec` daemons on Intel `0x8086`; added IOKit registry fallback (`NMXAccel` + `XeGfxIntelFramebuffer` + `NVAccel` + `NVRMNVDAFramebuffer`) when App Sandboxes block `sysctlbyname("debug.*")` with `EPERM`, and skipped duplicate `NVDEC`/`NVENC` registration in `XeMTLDriver` when `NVMTLDriver` is active in the same process.
- `plugin/NVMTLObjects.m`, `plugin/nvmtl_vk.{c,h}`, `plugin/nvmtl_a8_swiz_spv.h`, `plugin/NVMTLEventSync.m`: added 256B-aligned buffer-texture row repack view, `RGBA16F` storage twin for non-storage/sRGB surface writes and compute-swizzled `RGBA8`+`R8` twin for `A8Unorm`, routed Intel `'XGDR'` surface marks to `NMXAccel` (`debug.xegfx_surface_gpu_marks`), and gated offscreen Intel `WindowServer` waits.
- `kexts/XeGfxAccel` (`0.9.18`), `kexts/XeGfxIntelFB` (`0.10.20`), `kexts/XeGfxAGDC` (`0.1.2`): added 10-bit `L10R` unpack/narrow paths in `xeflip`, 300 ms `gSurfGpuWaitMs` login shader timeout, kernel scanout surface tracking (`debug.xegfx_scanout_sids`), `pmSleepWakeHandler` + `nvXeFlipShutdown`, HiDPI hardware cursor image scaling (`debug.xeintelfb_cursor_scale`), OLED 0-nit panel blanking (`debug.xeintelfb_blank`), and 10-bpc capability reporting (`debug.xegfx_agdc_bpc`).
- `tools/hybrid/`: added `legion-dgpu`, `xegfx-desktop-on` (restarts early `iconservicesagent` after opening `nvmtl-allow.txt`), `autostart-boot.sh` (`xeflip` +8s dGPU bring-up at ~66s uptime + `loginwindow` `marks=0` `WindowServer` auto-refresh), and `shutdown-quiesce.sh` (`org.local.xegfx-shutdown`, disarms `nvaccel_iop_flip` and `nvaccel_xeflip` on `SIGTERM`).
- Dual-display cold-boot & reboot test (internal `1920x1200 @ 165 Hz` HiDPI on Intel `xeflip` + external `LG ULTRAGEAR 2560x1440 @ 200 Hz` main display on RTX 5070 `iop_flip`, `xeflip_copied=0`, `xeflip_flip_us=2 us`): 5/5 consecutive `shutdown -r now` runs completed in `9.26 s`, `2.63 s`, `10.30 s`, `12.09 s`, `13.61 s` (`ssh` back in `44.14-55.37 s`, `0` panics, `0` new `.shutdownStall`, `0` `WindowServer` crashes); OBS 33.0.3 launched directly from Finder onto RTX 5070 OpenGL (`4.1 Metal - 90.5`, `virtualScreens=3`) with `NVENC` H.264/HEVC active.

## v0.3 (2026-12-07, fork on 137618a)

- `plugin/nvmtl_vk.{c,h}` & `plugin/NVMTLDevice.m`: split `nvmtl_vk_probe_accelerator()` from `nvmtl_vk_set_accelerator()`, moved vendor allow-list and headless checks (`nvmtl_process_is_allowed(uint16_t)`) before setting `g_vendor` so rejected accelerators cannot lock the process onto the wrong GPU.
- `plugin/NVMTLDevice.m` & `plugin/NVMTLObjects.m`: added `/Library/GPUBundles/nvmtl-dgpu.txt` per-app routing (`WindowServer` and unlisted apps stay on Intel `0x8086`, listed apps route to NVIDIA `0x10de` when `debug.nmxaccel_headless=0 && debug.nvaccel_headless=1`) and `NVMTL_GPU=` per-launch override exempted from the `NVMTL_RELEASE` `unsetenv` scrub.
- `plugin/NVMTLDevice.m`: added `nvmtl_nvencvt_register()` call on the Intel `0x8086` path when `debug.nvaccel_headless=1`, so OpenGL-on-Metal apps using the display-backed iGPU (e.g. OBS) keep hardware OpenGL (`4.1 Metal - 90.5`) instead of falling back to `Apple Software Renderer` while registering `org.nvenc.videoencoder.{avc,hevc,av1}`.
- Cold-boot Hybrid dual-GPU check (RTX 5070 PCIe Gen5 x8, `NVRM 3.0` + headless `NVAccel 3.0`, `WindowServer` continuous on Intel iGPU): `bench_mtl` default Intel `ws_quads 215.50 ms` (`iosurface_churn 250.24 ms`) vs dGPU-listed RTX 5070 `ws_quads 56.56 ms` (`iosurface_churn 280.50 ms`); default Swift check confirmed Intel OpenGL `Intel Arrow Lake Xe-LPG` (`4.1 Metal - 90.5`) + `org.nvenc.videoencoder.avc` encoding 3/3 720p H.264 frames (`status=0`) without env overrides.

## v0.2 (2026-12-06, fork on 137618a)

- `plugin/nvmtl_vk.c`: added 32-entry per-CB descriptor set cache `scache[2][32]` (`NVMTL_NO_SET_CACHE=1` to disable) and `{VkCommandPool, VkCommandBuffer}` warm reuse via `vkResetCommandPool` (`NVMTL_NO_POOL_RESET=1` to disable); 0 new compiler warnings, `codesign -v` ok.
- `drag_bench` 8s run (middle 5s steady-state window, `dl_hz=164.85`, `scaler=0`, `async_worker=1`, `threads=16`): opaque `161.5 FPS` (809 flips in 5.009 s, `scale_us=1238`), blur `153.5 FPS` (769 flips in 5.008 s, `scale_us=1213`), `drop=0`, `timeouts=0`.
- `drag_bench` 3s full-process wall clock (includes ~0.5 s startup, background `/usr/bin/log` at 72%-79% CPU): opaque 472 (`134.3 FPS`) / 523 (`142.3 FPS`) flips, blur 479 (`133.5 FPS`) / 481 (`135.1 FPS`) flips, `drop=0`, `timeouts=0`, `iop_fail=0`.
- `bench_mtl` (CPU < 2%): `iosurface_churn` `303.28` / `287.52 ms` (v0.1 baseline `299.85` / `291.14 ms`), `ws_quads` `218.54` / `218.39 ms` (`1821.2` / `1819.9 us/frame`).

## v0.1 (2026-12-06, fork on 137618a)

- `XeGfxAccel 0.9.13`: switched async flip to one persistent kernel thread (`nvXeFlipAsyncWorkerMain`, `async_worker=1`) with lock-free refcount release and `gXfLock`-serialized `iopMapSurface()`; tuned SWAR 3:2 downscaler with `movntiq` (`threads=16`); expanded GGTT slot stride to 40 MiB (`0x02800000u`).
- `XeGfxIntelFB 0.10.16`: ported `samwu07` ThinkBook `bootvram` onto `0.10` for Legion 5 Pro `8086:7D67` + Samsung OLED `ATNA60HS01-0`, skipped PWM backlight matching, added DPCD AUX brightness (`0x340`-`0x357`, `4-500 nits`, `APP0002`), 16:10 HiDPI modes, cursor scaling, and Pipe A ~165 Hz VBL.
- `NVMTLDriver`: ordered cross-queue `submitAhead` and single-in-flight `hostCopy` in `NVMTLEventSync.m` (fixed lock-screen dot lag and drag ghosting); added `_hostRO` fast-skip for read-only `newBufferWithBytesNoCopy:`; moved `xe-live` polling to commit; added `__builtin_ctzll` descriptor scan, 64-entry IOSurface format cache, `g_mutable=0` for `WindowServer`, 2048-set `g_set_freelist`, and `-O2` build.
- `drag_bench` 3s idle (`scaler=0`): opaque `104.5 FPS` (314 flips) with `async_worker=1` vs `82.9 FPS` (249 flips) with `async_worker=0`; blur `88.9 FPS` (267 flips); `drop=0`, `timeouts=0`, `iop_fail=0` across 125,882 daily flips.
- `debug.nvaccel_xeflip_scaler=1` A/B (`3840x2400 -> 2560x1600 @ 165 Hz`): opaque `93.3 FPS` (280 flips, `copied=0`, `flip_us=3 us`), blur `89.5 FPS` (269 flips) vs `94.9`/`88.9 FPS` at `scaler=0`; triggers black screens on window move and blurry fonts, kept at `0`.
- `WindowServer` 2s CPU sample: lock-screen CPU fell from `28.1%` to `8.4%` (`anv_AllocateDescriptorSets` / `_platform_bzero` / `anv_descriptor_set_write.cold.1` dropped to 0); active drag CPU still `66.9%` on descriptor writes and batch allocation.

---
## Unreleased (plugin, booted: N-384, 2026-11-26)

- Metal plugin: a texture barrier now refreshes the self-read snapshot. The finding is jxy333967's
  (samwu07/xegfx-thinkbook14plus-mtl issue 2), and a tester's rendering faults on a Core Ultra 5 225H went away with
  the same change. Writing 8192 to `/Library/GPUBundles/nvmtl/xe-live` turns it off for an A/B test. The test laptop
  showed no such fault before, and shows none with it: this boot proves only that it does no harm here.
- First WindowServer run on macOS 26.7.3 beta 25G416, with XeGfx 0.0.48, XeGfxAccel 0.9, XeGfxAGDC 0.1.1 and
  XeGfxIntelFB 0.10: stages 1 to 7, the Vulkan and Metal probes, then 300 s with WindowServer on the Intel GPU
  (12 accelerator clients). The plugin ran against the shader translator of NullMoth's 2.9 package.
- What the accelerated desktop is worth on this laptop at idle, 150 s each within the same half hour: composited in
  software the package averaged 93.5 C at 50.6 W with WindowServer at 70 to 220 % CPU; accelerated it averaged
  56.4 C at 17.0 W with WindowServer near 2 %. The laptop's cooler is weak, so the temperatures are high for this
  model; the power figures carry over better.

## XeGfxIntelFB 0.10 (booted: N-383, 2026-11-26)

XeGfx.kext itself is unchanged (0.0.48). This is the framebuffer kext for the built-in panel.

- The hardware cursor works with the firmware framebuffer at any GGTT base. 0.9 only took a framebuffer at
  `0xFF000000`, where the Legion's firmware puts it. 0.10 reads the base, stride and height of plane 1A, works out
  where the framebuffer ends and keeps the cursor's 64 pages above it; a framebuffer that reaches past `0xFFFA0000`,
  a tiled plane or a busy cursor plane still turns the hardware cursor off. The kernel log says which:
  `XeGfxIntelFB: hw cursor ready: 256x256 ARGB at GGTT fffa0000, firmware framebuffer ff000000-fffa0000`, or a
  "hw cursor off" line with the register values. Tested only on the Legion, where the base is the old fixed one;
  other bases are checked by reading the code, not on hardware.
- Boot guard fix. Every start of the kext counts in the NVRAM variable `xeintelfb-starts` and clears it 120 s later;
  two counted starts turn the kext off so a hanging panel driver cannot loop. Only the first clear of a boot ran, so
  a second start in the same boot stayed counted, and with one more leftover the kext stayed off for good while the
  panel ran on Apple's IONDRVFramebuffer without anything on screen saying so. Each start now arms its own clear.
  If the panel is on IONDRVFramebuffer and `nvram 7C436110-AB2A-4BBB-A880-FE41995C9F82:xeintelfb-starts` reads 2,
  delete the variable and restart.
- 0.9 (2026-10-31, not listed here before): hardware cursor on pipe A's cursor plane, 256x256 ARGB.
- Release `xeintelfb-0.10`: the kext with `install.sh` and `uninstall.sh` (they rebuild the auxiliary kernel
  collection; run them only with XeGfx not loaded).

## 0.0.48 (booted: N-372)

- Stage 4 moves the boot framebuffer out of the GuC area before i915 starts (WTLIntelGfx issue #13). When the GOP's
  GGTT mapping crosses `0xFEE00000`, its entries are copied to a free range below it and PLANE_SURF follows at the
  next vblank; a surface that ends below the top (including one at GGTT 0), or starts at or above it, is left alone. A
  reclaimed target is kept clear of every enabled plane and cursor. If the move is refused and the framebuffer still
  crosses the top, stage 4 stops before i915 starts, so the GuC image is not drawn over the panel. Replaces the
  separate XgFbMove kext for stages run by XeGfx.
  Written and tested by samwu07 on a ThinkBook whose framebuffer crosses the top (PR #16). On the Legion the boot
  surface sits at `0xFF000000`, so N-372 took the "not needed" path: status 0, stages 1 to 7 and the userland checks
  pass. The result is in the kernel log line "stage 4 boot framebuffer move" and in the GPU's `xegfx-fbmove` property.
- First run on macOS 26.7.3 beta (25G416): loads and passes stages 1 to 7 unchanged.
- `tools/link.sh` takes `NO_LINKCHECK=1` to skip the checks that read the kernel collections.
- Tester result (samwu07, ThinkBook 14+ 155H `7D55`, macOS 15.8.1 24H32, the released zip): stage 4 move status 1,
  `0xfe800000` to `0x80000000`, stages reach 7, desktop up
  ([report](https://github.com/watchthelight-labs/WTLIntelGfx/pull/16#issuecomment-6847114272)). The Legion (`7D67`) takes the not-needed path.

## 0.0.47 (booted: N-355)

- The stage 2 probe and the later stages find an Intel GPU whose PCI class is 0380 (display, other) as well as 0300. A MUX in discrete mode leaves the iGPU as 0380, so the probe found nothing on those machines (I-125, reported by two testers).
- Stage 4 no longer panics on GPUs older than Meteor Lake. i915 looks up the PCH's ISA bridge there, LinuxKPI names a kobject after that driverless device, whose name is NULL, and `xg_vsnprintf` read the NULL format string. It now prints "(fmt null)" as FreeBSD's kvprintf does (I-124, Alder Lake-P tester report in #3). Meteor Lake and Arrow Lake skip that lookup, which is why our machines never hit it.

## Unreleased (plugin, booted: N-319, N-320)

- Horizontal bands across the desktop while typing or scrolling are gone (I-119). An app's render pass or IOSurface write
  on ANV could still be running when WindowServer composited the surface, so a half-drawn frame reached the screen.
  On Intel, every process except WindowServer now waits at commit for command buffers that render or write an IOSurface.
  Writing 64 to `/Library/GPUBundles/nvmtl/xe-live` turns this off live for A/B tests. N-320: no bands with it on,
  bands within seconds with it off. mtlbench under load stays at 4.6 to 5.0 ms per frame.
- WindowServer waiting for its own command buffers (N-318) and a GPU barrier at the start of each command buffer
  (N-317) did not help; the barrier is still in, `NVMTL_XE_CB_BARRIER=0` turns it off.

## 0.0.46 (booted: N-300 to N-302)

- A userptr page that is being freed is never wired again (I-121). `vm_page_unwire` dropped the last wiring before `vm_page_free` took the run out of the table, so a new hold on the same page could take the count from 0 to 1 in between and `vm_page_free` panicked with "freeing wired page". It happened at the restart that ended N-299 after 5.6 hours under load. The restart that ended N-300, with the desktop live under the same load, did not panic.

The NvGfx `xe` side of the same runs:

- XeGfxIntelFB 0.6 publishes `VRAM,totalMB` on the GPU (3/4 of RAM above 4 GB, the size ANV gives its heap), so System Information shows "VRAM (Dynamic, Max): 24576 MB" on a 32 GB machine instead of the 15 MB firmware framebuffer (N-301). `xeintelfbvram=<MB>` overrides it.
- XeGfxIntelFB 0.7 reads the panel's EDID over eDP AUX A and measures the refresh rate from the pipe's frame counter. The panel gets its real name, size and 165 Hz, macOS applies the same display override it uses on the NVIDIA GPU, and the HiDPI 1280x800 mode is offered (N-302). Scaled sizes larger than half the panel still need the pipe scaler, which is not done yet.
- XeGfxIntelFB 0.8 names the GPU by generation ("Intel Arrow Lake Xe-LPG" for 7D67), and the Metal device on Intel uses the same name (built, not booted).
- Plugin: `NVMTL_XE_UNIFIED=1` in nvrm610.conf makes the Intel device report unified memory. Off by default; N-302 runs WindowServer with it on.
- Plugin: heap textures keep their swizzle and buffers record their memory type, which fixed the flat yellow Dock symbols (I-120). N-298 ran four hours of desktop under load with it.

## 0.0.45 (booted: N-295, N-296)

N-295 (`gtawake=2`) froze 16 minutes into the Intel desktop with the same rendezvous panic, so forcewake is not the I-116 cause. N-296 ran the same build with `xegfx.nvram_trace=0` and the Intel desktop stayed up for the full hour. The trace's NVRAM writes run in SMM on this firmware, where a CPU cannot answer the rendezvous interrupt, so the trace is now the main suspect. Leave it off for desktop runs.


- `xegfx.gtawake=1` holds every GT's wakeref, `=2` also takes forcewake on all domains, so the GT never enters RC6. Off by default. It mirrors what stopped the whole-Mac freezes on another Xe port (I-116). The implementation of `xg_i915_gtawake` is in the NvGfx fork's `gpu/xkpi` overlay.
- `XeGfxGt` in the registry reports `gtawake-gts`.

## 0.0.44 (built, not booted)

- `xegfx.irqoff_check=0` turns off the interrupts-off checker and its 20 ms wakeup, to A/B it against the I-116 freeze. The checker stays on by default.

## 0.0.43 (booted: N-290)

- The interrupts-off watchdog names the CPU and the caller before macOS hits its rendezvous timeout (I-116). On N-290 the Intel desktop stayed up for the 900 s test, the first run to do so since I-116 appeared.

## 0.0.42 (booted: N-289, crashed at about 15 to 20 s with the I-116 rendezvous panic)

- Reverts the blanket rwlock spin from 0.0.40, which caused rendezvous panics (N-287, N-288).
- `xg_map_mmap` takes the lookup lock before `rcu_read_lock` instead, which fixes the sleeping-lock-in-RCU panic on WindowServer's mmap path.

## 0.0.41

- Interrupt and handler counts in `debug.xegfx_spin`, for the N-287 stall.
- XeGfxIntelFB 0.5 names the iGPU so About This Mac shows "Intel Xe Graphics".

## 0.0.40

- rwlocks spin inside critical sections, after WindowServer's mmap-offset lookup blocked under `rcu_read_lock` and panicked (N-286). Reverted in 0.0.42.

## 0.0.39

- Logs why a userptr hold fails (WindowServer execbuffer EFAULT, N-283).
- XeGfxIntelFB 0.3 clears the guard with a zero count.

## 0.0.38 and earlier

See the git history. 0.0.38 rebases syncobj wait deadlines from Darwin's CLOCK_MONOTONIC onto the shim's ktime; 0.0.37 returns `ETIME` for LinuxKPI's `ETIMEDOUT` so Mesa sees `VK_TIMEOUT`.
