# WTLIntelGfx

[中文](README.zh-CN.md)

Fork of [watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx) (`137618a`) for Arrow Lake-HX Intel Xe-LPG iGPU (`8086:7D67`) on Lenovo Legion 5 Pro 2025 (internal Samsung OLED `ATNA60HS01-0` `2560x1600 @ 165 Hz`, `1920x1200` HiDPI, macOS `26.7.3` `25G342`).

Experimental build under ongoing optimization, tested on one machine; source and scripts only. Some desktop and media paths are still rough around the edges. Pure Intel iGPU external DisplayPort on Display 14 is supported behind `xegfxextdp=desktop`; hybrid dGPU work is out of scope for this repository.

## Credits

- `watchthelight` ([watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)): `XeGfx`, `XeGfxIntelFB`, `XeGfxAGDC`, build scripts, and base `xeflip` / `NVMTL` integration.
- NullMoth Systems ([nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver)): `NMXAccel` (`kexts/XeGfxAccel/`, `kexts/XeGfxAGDC/`) and `NVMTLDriver` (`plugin/`), PolyForm Noncommercial 1.0.0.
- `samwu07` ([samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl), [WTLIntelGfx#31](https://github.com/watchthelight-labs/WTLIntelGfx/issues/31)): original ThinkBook patch stack (`bootvram` for `XeGfxIntelFB 0.9.x`, `auxbl`, `wsmark`, `hostsync`, `hostalias`, `framelog`, `surfpin`, `barrier-region`, `renderfix` log throttling) and issue `#31` 2D buffer-backed mipmap stand-in fix. Porting `bootvram` to `XeGfxIntelFB 0.10`, skipping PWM backlight matching for OLED, and Legion 5 Pro (`8086:7D67`) bring-up were done in this fork.
- `jxy333967` ([xegfx-thinkbook14plus-mtl#2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2), [jianxunyun@dfeaac8](https://github.com/jxy333967/jianxunyun/commit/dfeaac89c81a)): `renderfix-plugin.patch` (texture barrier self-read snapshot refresh and read-only `bytesPerRow` fallback).
- `zdienos` ([xegfx-thinkbook14plus-mtl#7](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/7)): Samsung OLED eDP DPCD AUX brightness notes used for `auxbl`.

## Changes in this fork

- **v0.11** (WS GuC `HIGH` priority, VM batch alloc, and app `Tile4` Fill fluency):
  - `XeGfx` (`shim/include/xg_fd.h`, `shim/src/xnu/xg_fd.cpp`, `shim/src/fbsd/xg_fd.c`, `shim/src/fbsd/xg_vm.c`, `shim/src/xnu/xg_kext.cpp`): allowed `_windowserver` (`euid == 88`) `PRIV_SCHED_SETPRIORITY` in `priv_check` so `WindowServer` runs on `GUC_CLIENT_PRIORITY_HIGH (512)` while apps stay on `LOW (128)`; added contiguous `OBJT_SWAP` batch page allocation in `xg_vm_alloc_obj` behind `debug.xegfx_vm_batch` (default `64`, `1..64`).
  - `XeMTLDriver` (`plugin/`): raised `NVMTL_HOSTBUF_REAP_MAX` `64 -> 256`; enabled `g_mpark` for all Intel processes (non-WS `64` slots / `320 MiB`, `NVMTL_MPARK_MAX1=128 MiB`); applied `nvmtl_vk_maybe_apply_xe_fmtlist` on MSAA `PixelFormatView` textures; raised non-WS `nvmtl_gsub_cap` `2 -> 6`; promoted non-WS single-plane `BGRA`/`RGBA` `IOSurface` render targets (`>=256x256`, `NVMTL_XE_APP_TILE4=0` or `/Library/GPUBundles/noapptile4` disables) to `Tile4` + `CCS_E` with dirty-rect host flush and `replaceRegion:` CPU mirroring; disabled default non-WS `NVMTL_XE_APP_SPLIT` (`splitN=0`) and raised `nvmtl.execution` and `com.nvmtl.command-callbacks` to `QOS_CLASS_USER_INTERACTIVE`.
- **v0.10** (`1680x1050` HiDPI @ `165 Hz` Stage Manager & ANV blockify):
  - Mesa ANV (`userland/patches/mesa-xegfx.patch`): extended `intel_nir_blockify_uniform_loads.c` (`__APPLE__` + `has_lsc`, `ANV_XE_NO_SSBO_BLOCKIFY=1` disables) to blockify 16/64-bit uniform read-only SSBO/UBO loads to 32-bit `load_{ubo,ssbo}_uniform_block_intel` and rebase read-only 32-bit SSBO uniform block loads to 64B cachelines; added `nir_var_mem_ssbo` to post-rebase `nir_opt_load_store_vectorize` in `brw_nir.c`.
  - `XeMTLDriver` (`plugin/`): expanded `ro-tile4` to 16 slots / 192 MiB LRU (50 ms grace window, lock-free destroy, SRGB formats, `_roTile4Pend[8]`); raised `NVMTL_MPARK_N` `128 -> 256`, `NVMTL_MPARK_BYTES` `384 -> 640 MiB`, and `mpark_max_fit` to `MIN(bucket * 2, 64 MiB)` with `1.5x`-stepped buckets; moved `NVMTLTexture->_hostBuf` and imported (`from_host_ptr`) `NVMTLBuffer` teardown (`nvmtl_vk_buffer_destroy` -> `mach_vm_deallocate` -> `_hostDealloc`) onto serial `com.nvmtl.hostbuf-reap` (cap `64`, `NVMTL_XE_SYNC_HOSTBUF_FREE=1` disables).
- **v0.9** (`1680x1050` HiDPI @ `165 Hz` fluency):
  - Mesa ANV (`userland/patches/mesa-xegfx.patch`): replaced per-queue `xe_last_syncobj` with a 16-slot `xe_sync_ring` and atomic `xe_submit_seq`/`xe_completed_seq`, added `xe_retire_list` (128 BO / 256 MiB cap, non-blocking reap) unlocking `bo_cache.mutex` before `DRM_IOCTL_SYNCOBJ_WAIT`, cleared `device->queues` in `anv_DestroyDevice`, and added OOM drain-and-retry after `gem_create`.
  - `XeMTLDriver` (`plugin/`): raised `NVMTL_WS_MAX_SCALED` default `2 -> 3`, added `g_ws_nonscanout_sids[16]`, kept `NVMTL_XE_DEFER_SCALE=0`, set `NVMTL_MPARK_N=128` / `NVMTL_MPARK_MIN1=64 KiB`, switched `nvmtl_ws_scale_spv.h` to an `8x8` 4px/thread `uvec4` BDA dirty-rect shader (`NVMTL_XE_SCALE_DIRTY`, default `1`, `ViewportToNDC` `vb0`/`vb2` bbox tracking across 4 slots), enabled `CCS_E` format lists on `WindowServer` 4-Bpp `storage` images, gated `fbloop` splits and `nvmtl_self_tex_barrier` on `nvmtl_vk_pipeline_uses_frag_tex`, and added static-seed `ro-tile4` caching (`NVMTL_XE_RO_TILE4`, default `1`, 4 slots / 128 MiB cap, `>=4` unchanged `IOSurfaceGetSeed()` hits).
- **v0.8** (native `2560x1600 @ 165 Hz` fluency):
  - Mesa ANV (`userland/patches/mesa-xegfx.patch`): mapped `slab_parent` once on macOS to skip per-alloc `drmNmxMmap`/`drmNmxMunmap` and coherent `clflushopt`; added `ANV_XE_RESIDENT_MEM` (`=0` disables) with `xe_unbound_*` lists and per-queue `xe_last_syncobj` waits before `gem_close`; throttled `anv_i915_device_check_status` to `100 ms` (`ANV_XE_CHECK_STATUS_MS=0` disables); synced `PAT 0` `writeback_incoherent` for unmapped GPU-only BOs (`ANV_XE_FORCE_SNOOP=1` overrides).
  - `XeMTLDriver` (`plugin/NVMTLEventSync.m`, `plugin/NVMTLObjects.m`, `plugin/nvmtl_vk.c`): tracked live scanout `(w, h)` and evicted stale recycled SIDs so native `2560x1600` skips `nvmtl_vk_cmd_compute_scale_to_host` (`fmt=9999` count `0`), cleared `_wsScanout` on `GPUPass` input textures with live `st & 0x2u` demotion, added a 1-element `VK_FORMAT_R16G16B16A16_SFLOAT` format list for `CCS_E`, filtered `DescriptorSet >= 2` in `nvmtl_spirv_bmask`, enabled dirty-only `VkCopyDescriptorSet` on `was` and `STORAGE_BUFFER` slots, and bounded `nvmtl_address_snapshot` by `hi_tex`.
- **v0.7** (iGPU HiDPI and Stage Manager fluency):
  - `XeGfx` (`xkpi/src/i915/xg_i915_exec.c`, `shim/src/xnu/xg_kext.cpp`, `xkpi/src/i915/i915_request.c`, `xkpi/src/i915/xg_display_{s3,extdp}.c`, `shim/include/xg_{extdp,i915}.h`, `shim/src/xnu/xg_extdp_xnu.cpp`): added read-only `debug.xegfx_slpc` (GuC SLPC waitboost and GT frequency), i915-reserved GGTT slots for display flips, and S3/extDP wake sync updates.
  - `XeGfxAccel`, `XeGfxIntelFB`, and `XeGfxExtFB` (`kexts/XeGfxAccel/accel/`, `kexts/XeGfxIntelFB/intelfb.cpp`, `kexts/XeGfxExtFB/extfb.cpp`): added `debug.nvaccel_xeflip_gpu_scale` (default `1`, flips GPU-downscaled companion `IOSurface`) and `debug.nvaccel_xeflip_panel_park` (parks internal Pipe A `xeflip` while Pipe C stays active).
  - `XeMTLDriver` (`plugin/`): added a 4-slot GPU compute downscale ring (`nvmtl_ws_scale_spv.h`, `_wsScaledSameFrame`), `Tile4`/`CCS_E` write-target promotion excluding `_wsCapture`, `_e78Ring` release on command buffer reset, `WSFRAME` `mp=` telemetry, and `WindowServer`-only `g_mpark` (`>=512 KiB`, `ipark_steal_mem`, `NVMTL_MEMPARK=1` opt-in / `NVMTL_NO_MEMPARK=1` disable). Image allocations drop `VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT` (`dev_addr=0` on park/destroy) so allocations under 512 KiB stay on ANV's slab allocator; pool hits skip double-charging `nvmtl_vk_budget_charge`, and `buftex_room` rounds up to 4096 bytes.
- **v0.6** (pure Intel iGPU external DisplayPort):
  - Display 14 (`XELPDP`) external DP on Pipe C (`xkpi/src/i915/xg_display_extdp.c`, `shim/include/xg_extdp{,_core}.h`, `shim/src/xnu/xg_extdp_xnu.cpp`, `shim/src/xnu/xg_kext.cpp`, `tools/xegfx-extdp.c`, `tools/test_extdp_core.c`): TC/C20/TBT/Pipe C bring-up behind `xegfxextdp=probe|arm|desktop` (optional `xegfxextport=<0..3>`, `xegfxextmode=<idx>`), 36 MiB scanout buffer, I2C-over-DP-AUX for DDC/CI, and Pipe C DP audio (36 B ELD v2). `xegfxextdp=probe` performs 0 MMIO writes and 0 PCODE calls.
  - **XeGfxExtFB 0.1.0** (`kexts/XeGfxExtFB/`, `build/build_xegfxextfb.sh`): standalone `IOFramebuffer` for Pipe C (`IOFBDependentIndex=1`, no `IONDRVSupport` dependency, `-xegfxextfboff` disables), `IOFramebufferI2CInterface` power-state gating, 120 s NVRAM boot guard (`xegfxextfb-starts`), lock-free `pmSleepWakeHandler`, and `sleepTap` / `familyDidWake` restoring `kIOFBNotifyDidWake`, `DidPowerOn`, and `pagingState` after S3.
  - **XeGfxIntelFB 0.10.25**, **XeGfxAGDC 0.1.2**, and **XeGfxAccel 0.9.20**: under `xegfxextdp=desktop`, `XeGfxIntelFB` waits up to 4000 ms for `XeGfxExtFB` and sets `xegfx-intelfb-vram-ready` so `XeGfxAGDC` registers both heads before `WindowServer` opens them (`idx >= 1` returns 8 bpc); `XeGfxAccel` registers head 4 (Pipe A) and head 1 (Pipe C) with `xf_place_avoid` keeping dual `xeflip` GGTT slots non-overlapping.
  - S3 sleep/wake auto-restore (`xeintelfbsleep=1`): suspends Pipe C, guards MMIO while asleep, rewrites 9216 scanout PTEs at GGTT `0x80fa0000` on wake (`xg_i915_extdp_restore_ggtt`), runs `audio_wake(1)`, and retries `enable()` up to 12 times asynchronously 200 ms after resume.
- **v0.5** (pure Intel iGPU):
  - **XeGfxIntelFB 0.10.25** (`kexts/XeGfxIntelFB/`): added 60 Hz / 165 Hz / ProMotion LRR mode switching (`measureHwHz100()`), fixed hardware cursor tearing and Shake-to-Locate shrink ghosting with 3 rotating slots flushed via `clflushopt` + `mfence` (`curFlushRange()`), `CUR_CTL -> CUR_POS -> CUR_BASE` write ordering, scanline evasion (`curEvadeUnsafeScanline()`), and `debug.xeintelfb_cur_sync=2`, and gated `xifbIopArmed()` on `xegfx-iop-live`.
  - **XeGfxAccel 0.9.20** (`kexts/XeGfxAccel/accel/`) and **XeGfxAGDC 0.1.2** (`kexts/XeGfxAGDC/`): updated `xeflip` to `0.9.20`, added `'XGDR'` selector `5` (`nvXeSurfWait` blocking surface sync with selector `2` fallback) alongside **XeEncVT** GT1 RC6/`Wa_22016122933` encode fixes, sandbox `_sysconf` handling, and AQP bitrate-drop QP compensation (`6 * log2(old/new)`, high-res min QP `22.0`, idle floor `24.5`), and updated Display 14 `xeflip_core.h` plane scaler (`xf_scaler_phase()` u2.13 + `PS_PHASE_TRIP`, `PLANE_WM`/SAGV scaling, `PIPE_DSL` vblank evasion; default still `0`); under `xegfx=1`, `NVRMAGDC` auto-arms AGDC+K5 and `NVAccel` runs `autoArmWork`/`tryAutoArmNow` while skipping `deliverModeChange()` before `WindowServer` opens the framebuffer (`fbOpened`) to avoid startup crashes, marking `xegfx-iop-live` after the first `performTransaction`.
  - **XeMTLDriver** (`plugin/NVMTLDevice.m`, `plugin/NVMTLLibraryLoad.m`, `plugin/nvmtl_vk.c`, `build/build_plugin.sh`): added `xemtl_sidecar_shim_autoload()` constructor to load `/Library/GPUBundles/libxevencvt.dylib` (the SidecarFix-Xe shim, distinct from `libxeencvt.dylib`) in `avconferenced`, `SidecarDisplayAgent`, and `vcp*` for [LYSidecarFix-Xe](https://github.com/KSLengYu/LYSidecarFix-Xe), bumped `NVMTL_SCACHE_CAP=64` / `NVMTL_SCACHE_SLOTS=32`, made `nvmtl_vk_init()` retryable, isolated the Intel SPIR-V cache into `spvcache-xe`, and rebound `_getuid`/`_getgid` in `WindowServer` for ANV and delayed-load NVK so Mesa's `nvmtl-mesa` disk cache runs under `ruid=0 / euid=88`.
  - **XeGfx.kext** (`kext/`, `shim/`, `xkpi/`, `userland/patches/`): switched `IOResourceMatch` to `IOKit` with `xegfx=1` early kernel auto-boot (guarded by NVRAM `xegfx-auto-starts >= 2`), skipped 30 s AuxKC `OSKextRequestResource` timeouts during auto-boot when embedded firmware matches, fixed `fbr_run()` (`(u64)surf + size > GUC_GGTT_TOP`) for Arrow Lake Media GT1 GuC/HuC overlap, added GT PM wake + `clflush` in `xg_i915_exec.c` and FreeBSD `hrtimer`/`idr` LKPI files, added `'XGDR'` IOKit DRM node enum/open/close selectors (`QuickTime Player` 4K 10-bit HEVC steady `xeflip` 73.10 FPS, player CPU 23.4%, `VTDecoderXPCService` 0.0% vs 205.9% + 86.1% SW, zero `xegfx_fd` leaks on exit).
  - **xg_display_s3.c** and `xg_mem.c` (`shim/src/xnu/xg_kext.cpp`, `shim/src/fbsd/xg_mem.c`, `kexts/XeGfxIntelFB/intelfb.cpp`, `kexts/XeGfxAccel/accel/`): under `xeintelfbsleep=1`, `XeGfxResident` joins the `GFX0` PM tree, gates ioctls during sleep, runs `i915_pm_ops` suspend/resume + PCI Memory/BusMaster restore, and brings up the Display 14 eDP 1.4 OLED panel cold (`CDCLK`, `C10 PHY`, `DPCD 0x115` link training without DSC, 4000 GOP GGTT PTE restore, Plane 1A/Cursor DDB/WM, Intel TCON nits); `XeGfxIntelFB` guards cursor/VBL during sleep and re-flushes 3 cursor GGTT slots + AUX OUI/backlight 250 ms post-wake; `XeGfxAccel` suspends/re-arms `xeflip` 1000 ms post-wake and exposes read-only `debug.xegfx_c10_vdr`. `xg_mem.c` raises `xg_nw` to `4096`/`1024` with a double-check refill loop and routes only non-preemptible/atomic `M_NOWAIT` allocations there (sleepable `M_NOWAIT` goes straight to `IOMalloc`), dropping `debug.xegfx_mem` `misses` from `9781` in 5 min to `0` across 3 S3 cycles.
- **v0.4** (`plugin/XeMTLPrefix.h`, `plugin/NVMTLDevice.m`, `plugin/NVMTLObjects.m`, `plugin/nvmtl_vk.c`): built isolated `XeMTLDriver` bundle (`XeMTL*` symbols) with `VK_EXT_attachment_feedback_loop_layout` and preserved AIR reflection on specialized/cloned pipelines to fix macOS 26 `RenderBox` 2-MRT layered icon alpha holes.
- **v0.2** (`plugin/nvmtl_vk.c`): added per-CB exact-match descriptor set cache (`scache`, disable with `NVMTL_NO_SET_CACHE=1`) and warm `{VkCommandPool, VkCommandBuffer}` reuse via `vkResetCommandPool` (disable with `NVMTL_NO_POOL_RESET=1`).
- **v0.1** (`kexts/XeGfxAccel/`, `kexts/XeGfxIntelFB/`, `kexts/XeGfxAGDC/`, `plugin/`):
  - Replaced `thread_call` async flips with one persistent kernel thread (`nvXeFlipAsyncWorkerMain`), refcounting queued `IOSurface` / `NVDisplayPipe` outside locks and serializing `iopMapSurface()` under `gXfLock` (`debug.nvaccel_xeflip_async_worker=1`).
  - Tuned the 16-thread SWAR 3:2 downscaler (`xeflip_core.h`) with CSE, source prefetch, 64-byte stack-buffered `movntiq` writes, and 10-bit `L10R` unpack/narrow handling; raised `XF_SLOT_STRIDE` to 40 MiB (`0x02800000u`) and `gSurfGpuWaitMs` to 300 ms.
  - Ported `bootvram` stolen-memory range + `IOFBDependentID`/`IOFBDependentIndex`/EDID `NVRMTiming` fixes onto `XeGfxIntelFB 0.10`, bypassed PWM backlight matching on OLED (`XeGfxAGDC 0.1.2`), added OLED DPCD AUX brightness (`0x340`-`0x357`, `4-500 nits`, `APP0002`) + 0-nit panel blanking (`debug.xeintelfb_blank`), 16:10 HiDPI modes, HiDPI cursor scaling (`debug.xeintelfb_cursor_scale`), 10-bpc AGDC reporting, and Pipe A ~165 Hz VBL delivery.
  - Reworked cross-queue `submitAhead` commit ordering and single-in-flight `hostCopy` gating in `NVMTLEventSync.m`, added `_hostRO` fast path on read-only `newBufferWithBytesNoCopy:` pages, disabled `VK_EXT_mutable_descriptor_type` for `WindowServer`, and added `__builtin_ctzll` descriptor scanning + 64-entry IOSurface format cache.

## Benchmarks

Tested on Legion 5 Pro 2025 (`8086:7D67`, `1920x1200` HiDPI = `3840x2400 -> 2560x1600`, `dl_hz=164.85`, `debug.nvaccel_xeflip_scaler=0`, `async_worker=1`, `threads=16`):

- **v0.11** (2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `WindowServer` reports `vk: queue global priority=512 (ws=1 sysui=0)`; `debug.xegfx_vm_batch` `5 x 24 MiB` map median `191.77 ms` (`batch=1`) -> `99.10 ms` (`batch=64`, min `84.83 ms`). Warm 10-scenario runs: `DOCK_MAG_OPEN` `163.2 / 163.7 FPS`, `DRAG_MAIN_SET` `160.7 / 163.3 FPS`, `DOCK_MAG_AGY_OPEN` `163.9 / 165.0 FPS`, `DRAG_AGY` `136.5 / 145.3 FPS`, `ZOOM_SETTINGS_R2` `82.0 / 82.0 FPS` (`DIAG` `84.2 FPS`), `ZOOM_LEGION_R2` `77.7 / 77.7 FPS`, `ZOOM_AGY_R2` `73.3 / 73.2 FPS` (`DIAG` `78.8 FPS`), `DOCK_MAG_IDLE` `152.7 / 163.0 FPS`; `WSFRAME` `dn` med/p95/max `64 / 150 / 1426 us` (was `4942 us`), `qgpu >30 ms = 2` / max `30.3 ms`, `delete_image` `seq_done` waits `109 -> 0` (`602` on `com.nvmtl.hostbuf-reap`). `Antigravity` Fill (`1120x760 -> 1680x941`): real Fill window `18.8-21.2 FPS` -> `49.3-63.0 FPS`; `AGY_GPU` `PASSTIME` `721.9 -> 294.2-364.5 ms` (`3360x1882` med `10.6 -> 2.37-3.43 ms`, max pass `42.0 -> 7.8-9.1 ms`); `CrGpuMain` `__ulock_wait2` `70 -> 15`, `waitUntilScheduled` `17 -> 6`, `nvmtl.ahead` `execbuf` `67 -> 23`, RSS `460 -> 253 MB`; `System Settings` Fill `78.1 FPS` (max gap `23.6 ms`), Unfill `81.7` bounds steps/s (`293 ms`).
- **v0.10** (2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `spv_anv_stats` / `dump_isa` (`13/13` hot shaders `rc=0`): `552baab9` (`512b6240`) SIMD32 SENDs `71 -> 16`, cycles `9712 -> 6416` (`0` `send.ugm (16)` gathers); `883e6393` (`10180731`) SIMD32 SENDs `66 -> 12`, cycles `7680 -> 3892`; `a04eec3d` (`6a4c50a3`) SIMD8 SENDs `897 -> 840`, spills `8 -> 7`, fills `19 -> 18`, max live `171 -> 169`. `PASSTIME` `0db6a4d9` (`2942x1882`) p90/max `3184.6/3199.8 -> 1463.5/1485.3 us`, `883e6393` (`3360x2100`) `4957.6 -> 3909-3945 us`. 2 warm 10-scenario runs: `DOCK_MAG_IDLE` `164.5 / 164.4 FPS`, `DOCK_MAG_OPEN` `162.4 / 164.8 FPS`, `DRAG_MAIN_SET` `163.0 / 163.5 FPS`, `DOCK_MAG_AGY_OPEN` `162.3 / 161.5 FPS`, `DRAG_AGY` `135.2 / 139.2 FPS`, `ZOOM_SETTINGS_R2` `82.1 / 85.5 FPS`, `ZOOM_LEGION_R2` `76.5 / 78.8 FPS`, `ZOOM_AGY_R2` `72.2 / 69.9 FPS` (`DIAG` `74.1 FPS`), `REV_RESTORE` (`1660,60`) `77.4 / 73.0 FPS`. `WSFRAME` (`n=2488`) `dn` med `65 us` / p95 `141 us` / max `4.9 ms` (`>10 ms = 0`, was `51.6 ms`), `qgpu >30 ms = 3` / max `34.6 ms` (was `93.9 ms`), `mpark` `+281 hits / +39 steals / +1 miss`; 2 s CPU sample moved `372` `anv_xe_queue_seq_done` samples onto `com.nvmtl.hostbuf-reap` (`109` left on `delete_image` past the 64-item cap).
- **v0.9** (2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `DOCK_MAG_IDLE` `163.1 -> 165.2 FPS`, `DOCK_MAG_OPEN` `136.9 -> 163.3 FPS`, `DRAG_MAIN_SET` `149.0 -> 163.2 FPS`, `DOCK_MAG_AGY_OPEN` `157.1 -> 159.4 FPS`, `DRAG_AGY` `132.4 -> 135.7 FPS`, `ZOOM_SETTINGS_R2` `66.6 -> 68.6 FPS`, `ZOOM_LEGION_R2` `65.3 -> 67.7 FPS`, `ZOOM_AGY_R2` `54.3 -> 55.4-61.1 FPS`, `REV_RESTORE` `43.1 -> 57.6-68.9 FPS` (`REV_HIDE` ended within 0.4 s, last 0.5 s idle at 0 frames). `WSFRAME` (`n=1106`) `total avg 4492 -> 3902.5 us` (`med 4053.0 us`), `g med 726 -> 559.0 us`, `qcpu avg 754.5 -> 247.9 us`; `fmt=9999` `88` vs `b3d3117a` `47` (0 missed scales), full-screen `compute_scale` `670.8 -> 557.3-562.6 us`, partial rects `251x250 = 10 us`, `251x249 = 21 us`, `251x7 = 8 us`, `1780x853 = 210 us`; `b3d3117a` median `1374 -> 617.1 us` on `DRAG_SET+ZOOM_AGY` (`1227.7 us` in `REVEAL`); CPU sample `__ulock_wait2` `504 -> 43`, `ResetCommandPool` `253 -> 0`, `nvmtlWaitExecutionDone:` `176 -> 0`.
- **v0.8** (2026-12-29 native `2560x1600 @ 165 Hz`, `hw_hz=16504`, `SLPC=1850 MHz`, `fmt=9999=0`, `async_drop=0`, `gpu_timeouts=0`, `0` new `.ips` crashes): `vk_sub_bench` `N=300 devlocal` `sub med 137 -> 14 us`, `N=600 userptr` `390 -> 20 us`. `DOCK_MAG_OPEN` (System Settings) `83.6 -> 155.3 FPS`, `DOCK_MAG_AGY_OPEN` `132.9 -> 156.0 FPS`, `DOCK_MAG_IDLE` `151.9 FPS` (`16-17` flips/100ms steady), `DRAG_MAIN` (System Settings) `90.0 -> 153.7 FPS`, `ZOOM_AGY_R2` `87.5 -> 122.0 FPS` (`16-17` flips/100ms at end), `ZOOM_SETTINGS_R2` `62.5 -> 90.5 FPS`, `ZOOM_LEGION_R2` `53.3 -> 77.2 FPS`, `REV_RESTORE` `16-17` flips/100ms during the 300 ms animation, and `DRAG_AGY` `110.9 FPS`.
- **v0.7** (2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600`, `165 Hz`, `SLPC=1850 MHz`, `rtd3_state=3`): `DOCK_MAG` (250 Hz, 350 steps x 4 ms) hits `162.2 FPS` with app open and `154.8 FPS` idle (`zeroBins=0`, `d_maps=0`). `ZOOM_AGY` moves from `15 FPS` (`qgpu_max 52.3-81 ms`, worker `sys 374.6 ms` / `6.81 ms/CB`) to `55.4-68.5 FPS` (`zeroBins=0`, `qgpu_max 20.05 ms`, `d_mp=28/17/0`, worker `sys 135.43 ms` / `0.71 ms/CB`, `17.2 ms`/frame GPU time). `ZOOM_LEGION` `18 -> 44.2 FPS` (`qgpu_max 7.11 ms`); `ZOOM_SETTINGS` `59.7 FPS` (`qgpu_max 12.93 ms`); `REV_HIDE` `qgpu_max 69.6 -> 15.74 ms`; `REV_RESTORE` `60.8 FPS` (`qgpu_max 20.32 ms`).
- **v0.6** (2026-12-20 Display 14 external DP on `16IAX10` + `LG ULTRAGEAR`): TC1 and TC2 both drive Pipe C (`2560x1440@143.973Hz`, `link=540000KHz x4`, `cr=1 eq=1`, `iir=00000000`, `debug.nvaccel_xeflip=1`). `XeGfxIntelFB: extfb handoff: waited 550 ms (started=1 done=0)`; `SPDisplaysDataType` lists internal `1920x1200@165.00Hz` (`unit=0`, `3840x2400px`) and `LG ULTRAGEAR` `2560x1440@144.00Hz` (`unit=1`), persisting across reboot without hard-coded modes. DDC returns `ddc(0x10): ok cur=54 max=100`; Pipe C audio reports `aud: en=1 eld=36B`. Boot guards cleared to `%00` after 120 s. After a 68 s S3 sleep and 4.468 s manual wake: `restored 9216 scanout PTEs at GGTT 0x80fa0000`, `S3 resume enable(tc=0 mode=0 hpd=0x1 attempt=1) -> 0`, `S3 wake sync: Pipe C active (TC1 2560x1440 changed=0)`, `DidWake true + 1 x false (0x0/0x0)`, `iir=00000000`, `aud: en=1 eld=36B`, `ddc(0x10): ok cur=54 max=100`. Host unit test `test_extdp_core`: `ALL PASSED (12/12 test suites)`.
- **v0.5** (2026-12-18 ACPI S3 with `xeintelfbsleep=1`): Display 14 eDP OLED S3 resume (`pw=00000c0f cdclk=003803be/c0000019 pclk=f0008401 cr=1 eq=1 dp=77/77/81 tr=0a tconf=c0000000 frm=6->9 surf=80000000`), `exec=6/6`, 3 S3 cycles with `WindowServer` preserved, `debug.xegfx_mem` `misses=0` (down from `9781` in 5 min), `xegfx_surface_gpu_timeouts=0`.
- **v0.5** (2026-12-15 shader cache & Sidecar `XeEncVT`): `WindowServer` boot CPU dropped `182.80 s -> 76.41 s` (`spvcache-xe`) -> `42.58 s` (first cold `nvmtl-mesa` build of 620 files); warm caches hold 1,110 files in `nvmtl-mesa` and 395 files / 6.4 MiB (`0` misses) in `spvcache-xe`. Wireless Sidecar on `tier=xe-h264` (`22 Mbps`, `MaxKeyInt=0`) measures ~55 fps (`CGDS_RATE`), `Enc_time 8-10 ms`, `drop_fps=0.00`, `Uplink PLR=0.00%`, `RTT 4-5 ms`.
- **v0.5** (`XeGfxAccel 0.9.20` `xeflip_pipeline=1`, `XeGfxIntelFB 0.10.25`): `drag_bench` `1920x1200` HiDPI at `ProMotion 165 Hz` (`hw_hz 165.16-165.70 Hz`): opaque `159.8-161.9 FPS`, blur `163.4 FPS` (`98.2%` intervals at `6.06 ms`); `120 Hz` (`hw_hz 120.29 Hz`): opaque `114.3 FPS`; `60 Hz` (`59.90 Hz` measured): opaque `58.0 FPS`, blur `59.4 FPS`.
- **v0.5** (`XeGfxIntelFB 0.10.25`): hardware cursor telemetry `slots=3 ok=34 dec=1 live=fef80000 base=fef80000 sync=2 vbl_dsl=17 hw_hz=16548`; no cursor split or shake-shrink ghosting observed on internal OLED.
- **v0.4** (6 Tahoe layered icons vs Apple M1 Pro): `42/42` sample points within `+-1/255` (`10/10` system apps `1024/1024` center pixels `alpha >= 245`).
- **v0.2** (`drag_bench` 8s run, middle 5s steady-state window): opaque `161.5 FPS` (`809` flips in `5.009 s`, `scale_us=1238`), blur `153.5 FPS` (`769` flips in `5.008 s`, `scale_us=1213`), `drop=0`, `timeouts=0`.
- `v0.2` (`drag_bench` 3s full-process wall-clock incl. ~0.5 s startup, background `/usr/bin/log` at `72%-79%` CPU): opaque `472` (`134.3 FPS`) and `523` (`142.3 FPS`) flips; blur `479` (`133.5 FPS`) and `481` (`135.1 FPS`) flips; `drop=0`, `timeouts=0`, `iop_fail=0`.
- `v0.1` (`drag_bench` 3s idle): opaque `104.5 FPS` (`314` flips) with `async_worker=1` vs `82.9 FPS` (`249` flips) with `async_worker=0` (+26%); blur `88.9 FPS` (`267` flips).

## Known issues

- At native `2560x1600 @ 165 Hz` (`v0.8`), `DRAG_AGY` (`110.9 FPS`) and dual-window Stage Manager zooms (`ZOOM_SETTINGS_R2` `90.5 FPS`, `ZOOM_LEGION_R2` `77.2 FPS`) remain below `165 FPS`. Under `1680x1050` HiDPI (`v0.11`), `DRAG_AGY` runs at `136.5-145.3 FPS` and filled-screen Stage Manager zooms run at `73.2-84.2 FPS`; `qgpu` bursts still reach `30.3 ms` (`2` frames `>30 ms`). Electron/Chromium live resize (`Antigravity` Fill/Unfill) still steps bounds at `15.7-23.2` steps/s (vs `System Settings` Unfill `81.7` steps/s) due to single-threaded JS/DOM reflow (`274-780 ms`) and `NVMTL_SCHEDULE_AFTER_SURFACE_WRITES=1` serializing `addScheduledHandler:` waits behind `vk_drm_syncobj_wait_many`. On macOS 26 with Stage Manager (`GloballyEnabled=1`) and `EnableTiledWindowMargins=0`, Fill oscillates vertically by `13 px` (`y=30, h=954` vs `y=43, h=941`, `24` reversals in `System Settings`); Unfill does not bounce.
- `debug.nvaccel_xeflip_scaler=1` cannot run Display 14 plane scaling for `3840x2400 -> 2560x1600 @ 165 Hz` (`1920x1200` HiDPI): panel pixel clock (`2760 x 1632 @ 165 Hz`, unchanged under LRR `4488 @ 60 Hz`) is `743.2 MHz`, so `1.5 x 1.5 = 2.25x` downscale requires `1,672.2 MHz` (`CDCLK >= 836.1 MHz` at 2 PPC) while `CDCLK_CTL` runs at `480.0 MHz` (`2x = 960 MHz`) and Display 14 silicon tops out at `652.8 MHz` (`2x = 1,305.6 MHz`). `xf_scaler_cdclk_ok()` keeps `3840x2400 -> 2560x1600` on the 16-thread CPU SWAR path (~`1.0 ms`/frame), with `xeflip_core.h` retaining `xf_scaler_phase()` (`PS_PHASE_TRIP`), `PLANE_WM`/SAGV watermark scaling, and `PIPE_DSL` vblank evasion for lighter ratios or lower-clock modes (default `0`).
- Only tested on Lenovo Legion 5 Pro 2025 (`8086:7D67`, Samsung OLED `ATNA60HS01-0`) with `XeGfx 0.0.48` and `XeGfxAGDC 0.1.2`.
- `XeGfxIntelFB` only drives the internal eDP panel; external DisplayPort on Pipe C uses `XeGfxExtFB` (`xegfxextdp=desktop`, default 8 bpc; internal 10 bpc is unaffected).
- `xegfxextmode` only accepts an EDID mode index, not a `WxH@Hz` string.
- Display-only sleep (without full system S3) does not power down Pipe C over DPMS.
- On `16IAX10`, `pmset schedule wake` RTC alarms do not wake the laptop from S3; wake with power button, keyboard, or lid.
- ACPI S3 sleep/wake requires `xeintelfbsleep=1` and is only verified on the `ATNA60HS01-0` Display 14 non-DSC eDP 1.4 panel and `LG ULTRAGEAR` on TC1; S0ix standby is unsupported.
- `Safari` (`com.apple.WebKit.GPU`) HEVC playback still falls back to `VCPHEVC`: `WebKit.GPU` enforces `flags=0x2000(library-validation)` so it cannot load `XeMTLDriver.bundle`, and VideoToolbox resolves `FigRegistry` in the client process (scanning `/System/Library/Video/Plug-Ins` only) and forwards `DecoderID=com.apple.videotoolbox.videodecoder.hevc.vcp` to `VTDecoderXPCService` even though `XeDecVT` is registered inside `VTDecoderXPCService`.
- Cold-start CLI processes calling `VTDecompressionSessionCreate` before loading Metal fall back to software decoding on the first call (~887-900 ms) because `FigRegistryCopyFilteredItemList` runs before Metal device initialization registers `XeDecVT`; the second and later calls in the same process (~0.4 ms) use `XeDecVT`.
- HDR output is not supported (DPCD `0x340`-`0x357` is used only for SDR nit brightness on the internal OLED panel).
- Fast window dragging over wireless Sidecar can still stutter and is not confirmed fixed.
- The first Stage Manager zoom after reboot still hits cold `g_mpark` misses (~10 allocations) while populating the pool.
- Reading `debug.xegfx_slpc` when `XeGfx` stays idle (`xegfx=0` or `xegfx-auto-starts >= 2`) panics in `xg_i915_slpc_diag -> lkpi_pci_get_device(NULL)` (`CR2=0x2a`); not fixed.

## License

Mixed, by folder (see [NOTICE](NOTICE) for the full table):
- `kexts/XeGfxIntelFB/`, `shim/`, `kext/`, `harness/`, `tools/`, `docs/`, `userland/` scripts, and `build/`: BSD 2-Clause (`LICENSE`).
- `plugin/` (except `plugin/xedecvt/` and `plugin/xeencvt/`), `kexts/XeGfxAccel/`, `kexts/XeGfxAGDC/`, and `kexts/NMIntelFB/`: PolyForm Noncommercial 1.0.0 (`licenses/PolyForm-Noncommercial-1.0.0.md`).
- `plugin/xedecvt/` and `plugin/xeencvt/` (authored by `KSLengYu`): dual-licensed `MIT OR BSD-2-Clause` (`licenses/MIT.txt`).
- `kexts/XeGfxExtFB/`, `shim/include/xg_extdp*.h`, `shim/src/xnu/xg_extdp_xnu.cpp`, `xkpi/src/i915/xg_display_extdp.c`, `tools/xegfx-extdp.c`, and `tools/test_extdp_core.c`: MIT (`licenses/MIT.txt`).
- `translator/`: LGPL-3.0 (`translator/LICENSE`).
- Source and build scripts only; no prebuilt `.kext` or Mach-O binaries are included.

See [CHANGELOG.md](CHANGELOG.md) for all version logs.

---

## Upstream README (`watchthelight-labs/WTLIntelGfx` @ `137618a`)

Renamed from `XeGfx` on 2026-10-31; the driver and its kexts are still called XeGfx. Old links redirect here.

Real GPU acceleration for Intel Core Ultra graphics on a Hackintosh. XeGfx gives Meteor Lake and Arrow Lake iGPUs
Metal and Vulkan on macOS, so the desktop, the Dock's Liquid Glass and your apps draw on the Intel GPU instead of the
CPU. Apple's drivers stop at Ice Lake and WhateverGreen can't help on Xe, so without a driver like this these machines run
macOS with no acceleration at all.

## What you get

- **Metal and Vulkan 1.4** on the Intel GPU. Apps see a Metal device named "Intel(R) Graphics" and a Vulkan device from
  Mesa's ANV.
- **An accelerated desktop.** WindowServer composites the whole desktop on the Intel GPU, and the Dock renders its
  Liquid Glass effect.
- **The built-in panel at its real refresh rate.** The panel is named from its EDID and runs at 165 Hz, with HiDPI modes.
- **It shows up like a real GPU.** About This Mac says "Intel Xe Graphics", and System Information shows 24 GB of
  shared VRAM.
- **Hours of uptime.** Sessions of 1, 2, 4 and 5.6 hours under a disk and Metal load script, on macOS Tahoe 26.7.1 and
  26.7.2.

It runs today on:

- **Arrow Lake** (Core Ultra 9 275HX, `8086:7D67`): our test laptop, a Lenovo Legion 5 15IAX10, and a second 275HX
  laptop ([ArrowWhatever](https://github.com/Mountainatic/ArrowWhatever)).
- **Meteor Lake** (Core Ultra 7 155H, `8086:7D55`): a tester has Metal running on Sequoia with the XeGfx kernel driver
  unchanged and a few framebuffer and plugin tweaks of their own. A second one, on a ThinkBook 14+, runs WindowServer
  on 0.0.47 after moving the boot framebuffer's GGTT mapping, and on the released 0.0.48, which does the move itself ([#13](https://github.com/watchthelight-labs/WTLIntelGfx/issues/13), [notes](https://github.com/samwu07/xegfx-thinkbook14plus-mtl)).
- **Arrow Lake-H** (Core Ultra 7 255H, `8086:7D51`): a tester runs a desktop on a 3120x2080 panel, copying every frame
  for now ([#14](https://github.com/watchthelight-labs/WTLIntelGfx/issues/14)).

It's still a test driver. One kernel panic under heavy disk reads is open (see [Status](#status-2026-10-28)), so try it
on a Mac you can afford to reboot, not one you depend on. Downloads are on the
[releases page](https://github.com/watchthelight-labs/WTLIntelGfx/releases), and the project page is
[labs.watchthelight.org/WTLIntelGfx](https://labs.watchthelight.org/WTLIntelGfx/).

The goal is one driver for every Xe generation, Tiger Lake through Lunar Lake plus Arc discrete cards, on every macOS
from Big Sur 11 to Tahoe 26. Under the hood it runs Linux's i915 driver inside the macOS kernel ([How it works](#how-it-works)).

## Does it work on my machine?

Find your GPU's PCI ID with `ioreg -l | grep -i '"device-id"'` on macOS or `lspci -nn | grep VGA` on Linux. A report
from your machine, working or not, is the most useful thing you can send ([issue #3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3)).

| Family | Example PCI IDs (8086:) | Graphics | State |
|---|---|---|---|
| Arrow Lake-S / HX (Core Ultra 200S, 200HX) | 7D67 | Xe-LPG | **runs**: Metal, Vulkan, accelerated desktop (two laptops); stages 1 to 6 on a Z890 desktop with an AMD card driving the display ([#15](https://github.com/watchthelight-labs/WTLIntelGfx/issues/15)) |
| Meteor Lake (Core Ultra 100H, 100U) | 7D55, 7DD5, 7D45, 7D40 | Xe-LPG | **runs**: Metal on two 155H laptops (tester reports, Sequoia), and on a 155H passed through to a QEMU/KVM guest (tester report, Sequoia and Ventura) |
| Arrow Lake-H / U (Core Ultra 200H, 200U) | 7D51, 7DD1, 7D41 | Xe-LPG(+) | **runs**: desktop on a 255H with frames copied, not flipped (tester report, [#14](https://github.com/watchthelight-labs/WTLIntelGfx/issues/14)); stage 2 probe passes on a 225U `7D41` (tester report) |
| Tiger Lake (11th gen Core) | 9A49, 9A40, 9A78, 9A60 | Xe-LP (Iris Xe, UHD) | stage 2 probe passes on 9A60 and 9A49 (tester reports); later stages need its own GuC firmware linked in |
| Alder Lake, Raptor Lake (12th to 14th gen mobile) | 46A6, 46A3, 46A8, 4688, A7A0, A7A8, A788, A78B | Xe-LP (Iris Xe, UHD) | stage 2 probe passes on 46A6, 46A8 and on A788 in discrete mode, stages 1 to 3 on 46A3 (tester reports); later stages need their own GuC firmware |
| Intel Arc A-series (Alchemist) | 56A0, 56A1, 5690 | Xe-HPG | stages 1 and 2 pass on an A770 passed through to a VM; stage 3 needs `xegfx.pci_scan_all=1` because the card is not on bus 0 ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6662851589)) |
| Lunar Lake, Battlemage, Panther Lake | 64A0, E20B, E20C | Xe2 and later | needs the xe driver, not i915 ([issue #8](https://github.com/watchthelight-labs/WTLIntelGfx/issues/8)) |

If your Tiger Lake, Alder Lake or Raptor Lake laptop only needs its panel to work, look at [WhateverXe](https://github.com/b00t0x/WhateverXe) and [NootedGreen](https://github.com/sgiammori/NootedGreen) first. They run Apple's own Tiger Lake driver on your GPU and are further along on those chips. XeGfx exists because that route does not reach Meteor Lake, Arrow Lake or Arc, and because a driver built from i915 can follow Intel's Linux support to new chips.

## How it works

XeGfx is not a GPU driver written from scratch. FreeBSD's [drm-kmod](https://github.com/freebsd/drm-kmod) already runs i915 on a non-Linux kernel through LinuxKPI, a layer that implements the Linux kernel API on top of FreeBSD's. XeGfx adds a small FreeBSD-kernel-API layer for XNU underneath LinuxKPI, so drm core and i915 build as one kext with their sources almost untouched. In userspace, Mesa's ANV Vulkan driver talks to it through a patched libdrm, and a Metal-to-Vulkan plugin runs on ANV. The plugin and the Metal accelerator kext are forks of NullMoth's NVIDIA driver, carried here from [WTLNvidiaGfx](https://github.com/watchthelight-labs/WTLNvidiaGfx), so this repository holds the whole Intel driver, kernel to Metal. [docs/HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md) walks through each layer.

## Status (2026-10-28)

It works, for hours at a time. On the test laptop the Intel GPU runs real work for the kernel and for user processes, Vulkan and Metal both draw correctly, and since N-285 (2026-10-24) WindowServer composites the whole desktop on the Intel GPU through Metal and keeps it on the built-in panel, with the Dock's glass effect rendering. Since 0.0.45 that desktop stays up: 1, 2, 4 and 5.6 hours on N-296 to N-299, the longer runs under a disk and Metal load script, and 0.0.46 fixed the panic the 5.6 h run hit at restart (I-121). One panic is still open: a CPU rendezvous timeout (I-116) that comes back after hours of heavy disk reads (N-304). On 2026-10-28 the same 0.0.46 build passed N-305 on macOS 26.7.2 (25G332) unchanged: stages 1-7 and WindowServer stable on the Intel GPU. The drawing glitches on that desktop (I-119) are mostly fixed in the NvGfx `xe` plugin: on N-311 the cursor no longer draws as a square and Terminal text shows everywhere, after WindowServer got framebuffer fetch. What is left is bands of backdrop colour along full-width rows while typing; the fix for that is built but not yet tested on the Intel panel.

Everything below was proven on one machine: a Lenovo Legion 5 15IAX10 with an Intel Core Ultra 9 275HX (Arrow Lake-HX). Its integrated graphics are Xe-LPG, PCI ID `8086:7D67` (GMD_ID graphics 12.70, display 14), which i915 treats as part of the Meteor Lake family. It runs macOS Tahoe 26.7.1 (25G241), since 2026-10-28 26.7.2 (25G332), and since 2026-11-26 the 26.7.3 developer beta (25G416: stages 1-7 and WindowServer stable on the Intel GPU in N-384), with the BIOS in Hybrid graphics mode, so the built-in panel is wired to the Intel GPU. The boot IDs (N-xx) are test boots on that laptop.

| Milestone | Done when | State |
|---|---|---|
| X1 compiles | every drm core and i915 source compiles for the kernel target | done, all 418 sources |
| X2 links | one kext links against public KPIs only, no stubs on reachable paths | done |
| X3 loads | loads next to the firmware framebuffer and probes the GPU | done, N-219 |
| X4 GT up | GuC loaded, a request completes, render node exists | done, N-229 |
| X5 ANV | a Vulkan device, a compute pipeline and an offscreen draw | done, N-234 (2026-10-22) |
| X5b Metal | apps get a Metal device on the Intel GPU; compute and a draw come back right | done, N-235 to N-238 (2026-10-22) |
| X6 desktop | WindowServer composites on the Intel GPU and the panel shows it | working, N-285 (2026-10-24); up for hours since N-296, one panic open (I-116) |
| X7 other laptops | builds and boots on other Xe machines, with docs | testers wanted |

What each step showed on the 7D67:

- **GT up (N-229).** The GuC firmware `mtl_guc_70.bin` (version 70.53.0) loads, with GuC submission, SLPC and RC enabled. A kernel request completed on each of the render, copy and compute engines (rcs0, bcs0, ccs0), and each one wrote a dword that the CPU read back.
- **Userspace (N-230).** A user process opened `/dev/dri/renderD128`, created a context, mapped buffers and ran execbuffer on the render and copy engines, and the results read back correctly.
- **libdrm (N-233).** `drmGetDevices2` lists the GPU as `0000:00:02.0 8086:7d67`, driver i915 1.6.0.
- **Vulkan through Mesa ANV (N-234).** ANV creates a Vulkan 1.4 device (API 1.4.363), "Intel(R) Graphics (ARL)", and a compute pipeline on it. A draw test (`tools/vkdraw` on NvGfx `xe`, commit `9c9cbc3`) cleared a 64x64 image to red in a render pass, drew a green triangle into it (exactly 512 green pixels), copied the image to a host buffer, and the CPU read back the right pixels.
- **Metal (N-235 to N-238).** XeGfx's stage 7 hands the GPU to XeGfxAccel, NullMoth's NMXAccel accelerator built over XeGfx (`kexts/XeGfxAccel`). The Metal plugin (`plugin/`) then runs on ANV. Metal shows one device, "Intel(R) Graphics (ARL)". An MSL compute kernel fills 1024 values correctly, and a render pipeline draws a green triangle on red that reads back exactly. Getting there took three fixes. Render nodes are world-accessible, as on Linux. GFP_ATOMIC allocations get a reserve, because i915 allocates under spinlocks. Host-visible BOs use the GPU's snooping write-back PAT, because XNU keeps RAM write-back whatever cache mode an IOKit mapping asks for, and write-combining BOs lost cache lines to CPU write-backs.
- **Desktop (N-245 to N-260).** WindowServer can't open `/dev/dri` from inside its sandbox, so libdrm now sends its ioctls through the accelerator's IOKit user client when the node is refused (0.0.28). With that, a restarted WindowServer composites on the Intel GPU through Metal. On N-258 it stayed up through the settle, put 425 frames on the panel and kept the desktop for two hours before a kernel panic (one CPU stopped answering). On N-260 the machine froze about 20 s in, with no panic report. Frames reach the panel through a copy into the firmware's framebuffer, because macOS does not yet send display-pipe transactions to this GPU, so the desktop is slow even when it runs. 
- **Accelerated desktop (N-285 to N-289, 2026-10-24).** WindowServer now runs on the Intel GPU and stays up: on N-285 it passed the guard's settle window and served the desktop for about four minutes, with 3660 display transactions and no failed frames. The fix that got it there was in the Metal plugin: WindowServer hands it some buffers that are not all writable memory, and importing those as host pointers lost the device about 20 s in, so the plugin now copies them instead. The Dock renders its Liquid Glass effect, which needs working GPU compositing. XeGfxIntelFB 0.5 sets the GPU's model name, so About This Mac and System Information show "Intel Xe Graphics".
- **What still breaks.** One panic is understood and fixed: a lock that sleeps was taken inside an RCU read section on the mmap path WindowServer uses (0.0.42 takes the locks in the other order). The other is not: 15 to 45 seconds into some runs one CPU keeps interrupts off for over half a second and macOS panics because that CPU does not answer a rendezvous. GPU interrupts keep arriving and are handled right up to the end. 0.0.43 adds a watchdog that names that CPU and what it was running before macOS gives up. Turning the NVRAM trace off made it much rarer (on this firmware its NVRAM writes run in SMM, where a CPU cannot answer the rendezvous), but it came back on N-304 after 4 h 19 min under heavy disk reads with the trace off, so that was not the whole cause.

The open problems are tracked in [WTLNvidiaGfx #12](https://github.com/watchthelight-labs/WTLNvidiaGfx/issues/12) and [#18](https://github.com/watchthelight-labs/WTLNvidiaGfx/issues/18).

The source is at 0.0.46 ([CHANGELOG](CHANGELOG.md)), which is also the newest booted version. With the NVRAM trace off (`xegfx.nvram_trace=0`) the Intel desktop ran one hour on N-296, then two hours (N-297), four hours (N-298) and 5.6 hours (N-299) while a load script wrote about 225 GB to disk and ran Metal draws every 22 seconds. N-304 then hit I-116 after 4 h 19 min while another process read the kernel collections over and over, so the stall is rarer, not gone. 0.0.46 fixes the panic that N-299's restart hit (I-121). On the Intel GPU, System Information now shows 24 GB of shared VRAM, and the panel is named from its EDID and runs at 165 Hz with the HiDPI mode. The newest test build is the [v0.0.46 prerelease](https://github.com/watchthelight-labs/WTLIntelGfx/releases/tag/v0.0.46). Desktop runs need the accelerator and plugin from this repository as well.

[VedCloud's Meteor Lake port](https://github.com/VedCloud/Meteor-Lake-Xe-LPG-Metal-Graphics) got to a GPU-composited desktop first: it runs an i915-derived driver with Metal and Vulkan on a Dell Latitude 5350 under macOS 15. XeGfx takes a different road (unchanged drm-kmod sources over its own shim) and targets Tahoe as well.

### Problems worth knowing about

- drm-kmod never turns the GuC on in FreeBSD builds, and Meteor Lake and Arrow Lake cannot submit work without it, so XeGfx sets `enable_guc=3` by default.
- `OSKextRequestResource` does not serve the `Resources` of a kext that lives in the auxiliary kernel collection, so the GuC firmware is linked into the kext binary. That is also why other generations need their own firmware linked in before they can be tried.
- XNU devfs clone nodes give every `stat` and `open` its own minor number, so libdrm could not match an open file to its `/dev/dri` node. The patched libdrm matches nodes by slot instead.
- WindowServer's sandbox refuses `/dev/dri`, which is why the desktop path goes through IOKit instead.

## Built on, and learned from

XeGfx is built on other people's work. Thanks to all of them.

**Code XeGfx builds or ships** (their licences apply to their files):

| Project | What we use |
|---|---|
| [freebsd/drm-kmod](https://github.com/freebsd/drm-kmod) | drm core, TTM, dma-buf and i915 sources, compiled unchanged |
| [FreeBSD LinuxKPI](https://github.com/freebsd/freebsd-src/tree/main/sys/compat/linuxkpi) and [FreeBSD kernel](https://github.com/freebsd/freebsd-src) | the Linux kernel API layer, plus `subr_eventhandler.c` and FreeBSD's headers |
| [Linux](https://github.com/torvalds/linux) i915 and DRM | the driver drm-kmod tracks; the `sync_file` uapi header |
| [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) | Intel's GuC firmware (`LICENSE.i915`) |
| [nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver) | `plugin/`, `kexts/XeGfxAccel`, `kexts/XeGfxAGDC` and `kexts/NMIntelFB` are forks of it; its old AMD/Intel port (commit `bf2dee3`) supplies the GPL-free dma-buf, sync_file and fence-unwrap replacements and the Mesa/libdrm Darwin patches used in NvGfx's `xe` branch |
| [Mesa](https://gitlab.freedesktop.org/mesa/mesa) ANV and [libdrm](https://gitlab.freedesktop.org/mesa/drm) | the Vulkan userspace |
| [steelbrain/metal2vulkan](https://github.com/steelbrain/metal2vulkan) | the Metal-to-SPIR-V translator in `translator/`; its coverage table and refusals list, and its Arrow Lake ANV validation profile |
| [watchthelight-labs/kcabi](https://github.com/watchthelight-labs/WTLKcAbi) | kernel collection link and ABI checks |

**Projects we studied** (ideas, findings and warnings only; no code copied):

| Project | What we learned |
|---|---|
| [b00t0x/WhateverXe](https://github.com/b00t0x/WhateverXe), [WhateverXe-Graphics](https://github.com/b00t0x/WhateverXe-Graphics), [b00t0x/OpenCore-Legacy-Patcher](https://github.com/b00t0x/OpenCore-Legacy-Patcher) | Xe-LP on Apple's Tiger Lake driver across Big Sur to Tahoe; forcing BAR0 MMIO to strong uncached; stolen-memory decoding; adopting the firmware's pipes without a modeset; since 0.4.0 Tiger Lake laptop panels too, by reading panel facts from the firmware's VBT and keeping the eDP scrambler and framing bits in step with the panel during link training; shipping the graphics stack as a signed /Library package instead of System patches; 0.6.0 (October 2026) adds Alder Lake and Raptor Lake laptops, defers framebuffer opens until AGDC registration, and states Xe-LPG is not planned; Graphics 0.3.0 converts shaders to AIR with the system compiler; 0.8.3 (November 2026) adds brightness over the eDP AUX channel from the panel's DPCD backlight registers, not yet validated on a panel |
| [sgiammori/NootedGreen](https://github.com/sgiammori/NootedGreen) | how far the Apple TGL donor approach reaches on Alder Lake and Raptor Lake |
| [JulioNectar/Hackintosh-XPS13Plus-IrisXe-Tahoe](https://github.com/JulioNectar/Hackintosh-XPS13Plus-IrisXe-Tahoe) | keeping the firmware's eDP mode, the boot-programmable mode trap in WindowServer, the GGTT[0] machine-check hazard, Tahoe IOSurface offsets; holding the boot plane dark until WindowServer owns the display, a scheduler fix for a context-status event that was being dropped, and blit paths that fail on wide or oddly pitched IOSurface planes; later, render-engine workarounds applied after every engine start, power rerouting so hybrid P-cores get correct HWP units, a per-command-buffer leak that grew WindowServer past 10 GB, and eDP backlight over DPCD AUX |
| [m4j2rpf766-crypto/IntelIGPU-Tahoe](https://github.com/m4j2rpf766-crypto/IntelIGPU-Tahoe) | handing the panel over from IONDRVFramebuffer on Tahoe; isolating the iGPU at boot |
| [VedCloud/Meteor-Lake-Xe-LPG-Metal-Graphics](https://github.com/VedCloud/Meteor-Lake-Xe-LPG-Metal-Graphics) (earlier: [VedCloud2/CoreUltraGraphics](https://github.com/VedCloud2/CoreUltraGraphics)) | the first i915-on-XNU port to drive real Intel hardware: an i915-derived kernel driver on LinuxKPI, Mesa ANV and a NullMoth-derived Metal plugin, with Metal and Vulkan working on a Meteor Lake Dell Latitude 5350 under macOS 15; GuC submission with Linux's own MTL firmware, a GPU-composited desktop, and two lessons for our LinuxKPI: a lost wake-up that looked like GuC timeouts, and starting the stolen-memory allocator after the firmware's console image; on 2026-10-23 they confirmed that ANV's sync_file probe can be passed from userspace with stand-in descriptors, the route XeGfx 0.0.12 takes |
| [kitsuneislife/nmx-intel](https://github.com/kitsuneislife/nmx-intel) | i915 through NullMoth's port lighting a Raptor Lake laptop panel on macOS, and a framebuffer that copies frames composited on another GPU to the Intel panel; its pitfalls notes taught us to reserve the boot framebuffer's stolen pages and GGTT range before i915 allocates, and to give the framebuffer an `IOFBDependentID` |
| [IT-EXPRESS-Bayern/LunarBridge-Hackintosh](https://github.com/IT-EXPRESS-Bayern/LunarBridge-Hackintosh) | Lunar Lake (Xe2) groundwork on Tahoe |
| [wallali77666-cyber/iris-xe-macos-driver](https://github.com/wallali77666-cyber/iris-xe-macos-driver) | a NullMoth-style stack aimed at Tiger Lake |
| [zep245/IrisXe-macos-driver](https://github.com/zep245/IrisXe-macos-driver) | i915 and Mesa ANV running on Tiger Lake under Sequoia through NullMoth's Intel path; sandboxed apps see no GPU because the sandbox refuses `opendir(/dev/dri)`, and the in-kernel LinuxKPI panics it ran into (thread_call limits, `cond_resched` inside `ggtt_pin`, TLB flush timeouts); in 1.0.0 (October 2026) scaled desktops through i915's panel fitter by giving a modeset the panel's timing with a smaller source, the hardware cursor plane, page flips instead of copies, NVRAM breadcrumbs that made each flip take about 700 ms, and the plugin's one-time copy of small no-copy textures that hid typed letters; in 1.0.1 (October 2026) Tahoe icons back on the GPU after finding that buffer textures were refused on ANV's memory types (the same cause as our I-120, found independently), and per-function constant spaces for linked visible functions; in 1.2.5 (November 2026) scaled HiDPI sizes: the framebuffer has to publish `IOFBScalerInfo` and a timing range and accept programmed timings, the scan-out buffer is larger than the panel and a plane scaler shrinks it, and the modes need the hi-res flag (display overrides alone add no sizes) |
| [CENSEDAXIS20025/ASUS-FX608LP-Hackintosh-Multiboot](https://github.com/CENSEDAXIS20025/ASUS-FX608LP-Hackintosh-Multiboot) | the same Core Ultra 9 275HX, 7D67 iGPU and RTX 5070 Laptop running macOS on the RTX with the iGPU blocked and the MUX set to discrete only |
| [Mountainatic/ArrowWhatever](https://github.com/Mountainatic/ArrowWhatever) | the same Core Ultra 9 275HX and 7D67 iGPU with an RTX 5080 Laptop on XeGfx 0.0.44, with ten patches of their own: a pin versus last-unwire race in userptr buffers, GGTT zero-copy scanout with a flip deferred until the GPU is idle (about 60 fps at 2560x1600, up from about 15), and the panel timing read from BAR0. Their userptr panic and fix (patch 0001) is the same bug we hit as I-121 and fixed in 0.0.46, found independently. Patch 0009 lets WindowServer submit without waiting and flips only once the engines are idle, which took the desktop to about 60 fps. Patches 0008 and 0009 are ported to the `xe-zerocopy-flip` branch, adapted to a per-surface wait (built, not booted or released yet). Patches 0010 to 0037 (November 2026) go further: i915 takes over the eDP pipe with a hardware cursor plane and plane-scaler HiDPI sizes, brightness through i915's backlight code, AGDC colour stages that save one full-screen copy per frame, a GPU clock floor on late frames, and a watchdog that names an MMIO read that never returned. Not ported yet |
| [victorwitkamp/NootedGreen](https://github.com/victorwitkamp/NootedGreen) (branch `raptor-lake-hx`) | a NootedGreen fork for Raptor Lake-HX that ports i915 forcewake, pipe VDSC and the render engine workarounds; its owner reports Metal on a ROG Strix G814JI |
| [samranahmad09/WhateverXe-RaptorLakeP](https://github.com/samranahmad09/WhateverXe-RaptorLakeP) | checking a bring-up by capturing i915's registers on Linux next to a macOS readout, and a blitter ring self-test |
| [lutzbichler/drm-kmod](https://github.com/lutzbichler/drm-kmod) (xe patches) and [drm-kmod #316](https://github.com/freebsd/drm-kmod/issues/316) | the state of the xe driver outside Linux |
| [drm-kmod #315](https://github.com/freebsd/drm-kmod/issues/315), [#418](https://github.com/freebsd/drm-kmod/pull/418), [#468](https://github.com/freebsd/drm-kmod/pull/468) | LinuxKPI bugs FreeBSD already fixed for Meteor Lake and Arc, to carry over; #418 is merged, #468 was replaced by a scatterlist fix in freebsd-src and by [#534](https://github.com/freebsd/drm-kmod/pull/534) |
| [openbsd/src](https://github.com/openbsd/src) inteldrm | attaching i915 in stages and deferring the heavy probe |
| [samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl) | Meteor Lake on 0.0.47: a boot framebuffer that starts below the GuC's GGTT top makes `reserve_bootfb` refuse it (-28 on a 3072x1920 panel), and moving its GGTT mapping before XeGfx loads gets WindowServer and Metal up; also a zero-copy flip on that machine |
| [jxy333967](https://github.com/jxy333967) | The cause of ghosting, clipped window corners and translucent areas drawn transparent: a texture barrier in a pass that samples its own target did not refresh the copy the pass reads from. Patch against 0.0.47 with a small test, in [samwu07's issue 2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2); on our branch `xe-barrier-snapshot`, not in a release yet |
| [ericek111/vibe-nullmoth-xe3-qemu](https://github.com/ericek111/vibe-nullmoth-xe3-qemu) | NullMoth's xe port running Panther Lake (Xe3) as an SR-IOV function in QEMU, and the port bugs it fixed on the way: runtime PM stubs that dropped every GuC reply, kernel maps of non-contiguous buffers, MSI on the function (no licence yet, so notes only) |
| [InSnh-Gd/WTLIntelGfx](https://github.com/InSnh-Gd/WTLIntelGfx) (PR #1) | a plan for a bare-metal Panther Lake xe port on this tree, with a triage of the 115 patches above into bare-metal, VF-only and not needed |
| [lems-hardware/lhl-hackintosh-docs](https://github.com/lems-hardware/lhl-hackintosh-docs) | an attempt-by-attempt log of Panther Lake (`B082`) on a core from this tree's lineage, to GuC running and a user-space submit read back; and the finding that an SRCU treated as plain RCU panics when `drm_dev_enter` sleeps under it, which we have yet to check in our shim |
| [yangyishuo1124/Mubai-s-Hackintosh-Logs](https://github.com/yangyishuo1124/Mubai-s-Hackintosh-Logs) | Panther Lake (`B0A0`) work on a copy of this tree, with a clear list of what is verified and what is not, and an NVRAM step trace for a stage that freezes the machine (GPL-3.0, so notes only) |
| [cuadra8998/MeowXE3](https://github.com/cuadra8998/MeowXE3) | the Linux xe driver on NullMoth's LinuxKPI with a desktop reported on one Wildcat Lake laptop (`FD80`); on an Arrow Lake-H `7D51` it froze the machine for another user, so xe is not a drop-in there (PolyForm Noncommercial, so notes only) |
| [yusufklncc/intel-gpu-macos-driver](https://github.com/yusufklncc/intel-gpu-macos-driver) | the same architecture on an Arc B580; in 0.1.7 (November 2026) an ANV descriptor-buffer bug that drops a layer from app icons, found with a test, a shutdown panic from a DMA mapping kept without a wire, and what skipping the per-frame composite readback gains (notes only until its licence is read) |
| [hepengfei00/XeMac](https://github.com/hepengfei00/XeMac) | this tree and ArrowWhatever's patches on another 7D67 machine with an external DisplayPort screen, plus nine patches of its own: DisplayPort and AUX mapping, the framebuffer fetch WindowServer does, and the native timing published to AGDC |
| [taqieallah/ThinkPad-E16-ArrowLake-macOS](https://github.com/taqieallah/ThinkPad-E16-ArrowLake-macOS) | 0.0.47 on a ThinkPad E16 (`7D51`) with a zero-copy flip, and a CPU that stays near 550 MHz as the open problem there |
| [change-48/XEGFX-MIGRATE](https://github.com/change-48/XEGFX-MIGRATE) | a bring-up log on `7D51`: when `reserve_bootfb` fails the accelerator can overwrite the boot framebuffer, plane geometry only latches on a `PLANE_SURF` write, and where a 24.8 ms frame spends its time |
| [acidanthera/WhateverGreen](https://github.com/acidanthera/WhateverGreen) and [OpenCorePkg](https://github.com/acidanthera/OpenCorePkg) | the Intel framebuffer background every Hackintosh graphics project builds on |
| [lems-hardware/lhl-srcu-patch](https://github.com/lems-hardware/lhl-srcu-patch) | a sleepable SRCU for a LinuxKPI shim on macOS: two epoch counters, and a reader that checks the epoch again after counting itself in, the detail our own sketch lacked ([#11](https://github.com/watchthelight-labs/WTLIntelGfx/issues/11)) |

**Testers** (reports from machines other than ours; every result counts, working or not):

| Who | Machine | What they reported |
|---|---|---|
| [zsct648gn6-dev](https://github.com/zsct648gn6-dev) | Lenovo Legion Y9000P 2022, i7-12700H, `46A6` | stage 2 probe passes on 0.0.46 ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6538047492)) |
| [TrDiTu](https://github.com/TrDiTu) | HP Victus 15, i7-12650H, `46A3` | stages 1 to 3 pass; stage 4 panicked in the PCH lookup, fixed in 0.0.47 ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6529881723)) |
| [ductruongvu23](https://github.com/ductruongvu23) | Gigabyte Gaming A16, i7-13620H, `A7A8` | an iGPU in a discrete-mode MUX shows up as class 0380, which the probe missed until 0.0.47 |
| [UNDERDOG07](https://github.com/UNDERDOG07) | Lenovo Legion Y7000P IRX10, i9-14900HX, `A788` | device data for the 32 EU Raptor Lake-HX part, class 0380 in discrete mode; stage 2 passes on 0.0.47 in discrete mode, the first check of that fix ([#12](https://github.com/watchthelight-labs/WTLIntelGfx/issues/12)) |
| [HAOoool](https://github.com/HAOoool) | Dell G15 5511, i7-11800H, `9A60` | Tiger Lake-H device data; discrete mode removes the iGPU from ACPI and PCI; stage 2 passes in hybrid mode on 0.0.46 |
| [559911](https://github.com/559911) | Mechrevo GM6AR57C, i7-12800HX, `4688` | Alder Lake-HX device data, with WhateverXe 0.6.1 for comparison |
| [Mochen-wu](https://github.com/Mochen-wu) | ROG Strix G16 G614JVR, i9-14900HX, `A788` | Raptor Lake-HX device data on Tahoe 26.7.2; stage 2 on 0.0.47 in discrete mode, where memory decoding is off and the probe reads IDs and BARs only |
| [phmthnh](https://github.com/phmthnh) | Acer Nitro AN515-58, i5-12500H, `46A6` | Linux topology, stolen memory and firmware versions |
| [7HE-W0R1D](https://github.com/7HE-W0R1D) | Gigabyte Z890M Aorus Elite, Core Ultra 7 265K, `7D67` | stage 2 passes on a desktop with an RTX 4070 SUPER as the primary GPU ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6546158307)) |
| [WilliamAlexanda](https://github.com/WilliamAlexanda) | RedmiBook Pro 15 2021, i5-11300H, `9A49` | stage 2 passes on 0.0.47, the first Iris Xe run; notes on zep245's Tiger Lake driver and raising DVMT ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6567979501)) |
| [17715748568](https://github.com/17715748568) | RedmiBook Pro 15 2021, i5-11300H, `9A49` | Tiger Lake device data, and the 60 MB DVMT limit on the WhateverXe route |
| [cxaiverb](https://github.com/cxaiverb) | Intel Arc A770 (`56A0`) in a Proxmox VM | stages 1 and 2 pass; found that stage 3 only scans bus 0 and that `debug.xegfx_env` replaces the defaults ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-6662851589)) |
| [saspol](https://github.com/saspol) | Gigabyte Z890 Aorus Elite WiFi7, Core Ultra 7 265K, `7D67` | stages 1 to 6 pass with SIP on and an RX 6900 XT driving the displays, the first desktop run ([#15](https://github.com/watchthelight-labs/WTLIntelGfx/issues/15)) |
| [samwu07](https://github.com/samwu07) | Lenovo ThinkBook 14+ 2024, Core Ultra 7 155H, `7D55` | stages 1 to 3 pass, stage 4 refused a boot framebuffer below the GuC top; WindowServer and Metal on 0.0.47 with his framebuffer move; released 0.0.48 runs the move itself: status 1, 0xfe800000 to 0x80000000, stages to 7, desktop up on macOS 15.8.1 ([#13](https://github.com/watchthelight-labs/WTLIntelGfx/issues/13), [#16](https://github.com/watchthelight-labs/WTLIntelGfx/pull/16#issuecomment-6847114272)) |
| [change-48](https://github.com/change-48) | HONOR MagicBook Art 14 2025, Core Ultra 7 255H, `7D51` | the first Arrow Lake-H desktop, and a 3120-wide panel whose rows are padded past the scanout stride; since then a deferred zero-copy flip on his own stack, with flip slots sized for the panel's real pitch ([#14](https://github.com/watchthelight-labs/WTLIntelGfx/issues/14)) |
| [lemlnn](https://github.com/lemlnn) | Framework Laptop 13 Pro, Core Ultra X7 358H, `B082` | Xe3 device and firmware data; past ExitBootServices with VT-d off and DMAR dropped; stage 2 probe passes on macOS 15.8.3, on 0.0.48 as he recalls (display 30.00, pipe A lit, 2880x1920); his write-up has stages 1 to 6 passing on another fork's Panther Lake xe core, GuC 70.72.1 ([#11](https://github.com/watchthelight-labs/WTLIntelGfx/issues/11#issuecomment-7051248775), [docs](https://github.com/lems-hardware/lhl-hackintosh-docs)) |
| [ydd1126](https://github.com/ydd1126) | Gigabyte B860M POWER, Core Ultra 5 245K, `7D67` | stages 1 to 6 pass on 0.0.47 (macOS 26.7.1) with an RTX 3070 driving both displays: GuC 70.53.0, three engines run and store ([report](https://github.com/ydd1126/skybreak/issues/1)); notes on loading the kext on macOS 26 |
| [khucxtriendev](https://github.com/khucxtriendev) | ThinkPad P1 Gen 5, i7-12800H, `46A6` | Alder Lake-H device data from a machine that runs the panel on WhateverXe |
| [jixx-choi](https://github.com/jixx-choi) | Razer Blade 18 2024, i9-14900HX, `A788` | with the MUX on discrete the iGPU leaves PCI entirely; in hybrid mode stage 2 passes on 0.0.47 with the panel on the iGPU |
| [cells114514](https://github.com/cells114514) | HP OMEN, i7-14650HX, `A78B` | the same: no iGPU node at all in discrete mode |
| [bafcz](https://github.com/bafcz) | Lenovo Legion Y9000P IRX8, `A788` | Raptor Lake-HX device data |
| [大口吃饭 (Dakou Chifan)](https://github.com/zhouzt0121) | Thunderobot Hunter R15 (Clevo), i7-13650HX, `A78B` | device data read from Windows; in discrete mode macOS sees no iGPU node, the first 13650HX report; in hybrid mode his boot hangs at 40 to 50 % with the kext (version and stage not yet known) |
| [1225forKey](https://github.com/1225forKey) | Redmi Book Pro 14 2024 (TM2307), Core Ultra 5 125H, `7D55` | Meteor Lake recovery-image boot on Sequoia 15.6.1: ACPI, PCI, NVMe and APFS come up, then a hang after the panel timing line; the hang stays with the framebuffer and AGDC kexts removed ([#18](https://github.com/watchthelight-labs/WTLIntelGfx/issues/18)) |
| [sulthonuladib](https://github.com/sulthonuladib) | HP Victus 15-fa0xxx, `46A6` | Alder Lake-P device data on a laptop with no MUX |
| [nidemimihihi](https://github.com/nidemimihihi) | TOPC RPL-HX MATX desktop board (HM770), i7-14650HX, `A78B` | device data and BIOS graphics settings from a mobile-on-desktop board; the 14650HX iGPU is `A78B`, class 0380; stage 2 passes on 0.0.47 with an AMD card driving the display |
| [pubglite55](https://github.com/pubglite55) | ASUS ROG Zephyrus M16 GU603ZM, i7-12700H, `46A6` | Alder Lake-P configuration data |
| [sortedcord](https://github.com/sortedcord) | Motorola moto book 60 pro, Core Ultra 5 225H, `7D51` | by his README an accelerated desktop on 0.0.48 with samwu07's Metal stack on Sequoia 15.8.3; the boot framebuffer sits at GGTT `0xFF600000`, a fourth address our hardware cursor check refuses ([repo](https://github.com/sortedcord/MotoBook60Pro-Hackintosh-EFI)) |
| [ChariskRichy](https://github.com/ChariskRichy) | Lenovo ThinkBook 16 G7+ IAH, Core Ultra 5 225H, `7D51` | accelerated desktop on 0.0.48 (macOS 26.6); ghosting and clipped corners gone with jxy333967's barrier patch; sent the panic and WindowServer crash files, and the result that his panics stopped with LegionCpuPower's HWP control off ([#19](https://github.com/watchthelight-labs/WTLIntelGfx/issues/19)) |
| [doahkiin](https://github.com/doahkiin) | Huawei MateBook 14 2024, Core Ultra 7 155H, `7D55` | on a fork of main (a848e5a plus his own plugin changes, Sequoia 15.8.1): stage 7 on a 2880x1920 120 Hz OLED with a zero-copy flip; reports torn frames inside Safari video and WindowServer stalls of up to 690 ms, and asked whether CPU to GPU coherency is covered for imported surfaces, which is still open ([#29](https://github.com/watchthelight-labs/WTLIntelGfx/issues/29)) |
| [iqsanfm](https://github.com/iqsanfm) | Dell Latitude 7430, i7-1265U, `46A8` | stage 2 probe passes on 0.0.48 (pipe A lit, 1920x1080), the first `46A8` report ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-7102593916)) |
| [faiooolpdm](https://github.com/faiooolpdm) | Lenovo ThinkPad E14 Gen 7, Core Ultra 5 225U, `7D41` | stage 2 probe passes on 0.0.48 on Sequoia 15.8.3 (pipe A lit, 1920x1200), the first Arrow Lake-U and the first `7D41` report ([#3](https://github.com/watchthelight-labs/WTLIntelGfx/issues/3#issuecomment-7243913814)) |
| [zdienos](https://github.com/zdienos) | ASUS Zenbook 14 UX3405MA, Core Ultra 7 155H, `7D55`, as a QEMU/KVM guest with the iGPU passed through | stages 1 to 7, Metal and the desktop on 0.0.48 under macOS 15.8.3, and under 13.7.8 with his patches; found that `vmap()` leaves pages of a multi-range mapping unentered ([#26](https://github.com/watchthelight-labs/WTLIntelGfx/issues/26)), sent a hardware cursor change ([#25](https://github.com/watchthelight-labs/WTLIntelGfx/pull/25)) and the list of what Ventura needs ([#27](https://github.com/watchthelight-labs/WTLIntelGfx/issues/27)); report in [#24](https://github.com/watchthelight-labs/WTLIntelGfx/issues/24) |
| [journeyaway](https://github.com/journeyaway) | Arrow Lake-H mini PC, Core Ultra 9 285H, `7D51` | stage 4 fails with -71 on 0.0.48 (macOS 26.7.4): the GGC check refuses after forcewake is never acknowledged; cause open ([#22](https://github.com/watchthelight-labs/WTLIntelGfx/issues/22)) |
| [SorasakiHinaHusband](https://github.com/SorasakiHinaHusband) | Lenovo ThinkBook 14+ 2025, Core Ultra 5 225H, `7D51` | stages 1 to 7 pass on 0.0.48 (macOS 26.7.3); the display takeover then ends without a vblank pipe (`iop_vbl_pipe = -1`); cause open ([#23](https://github.com/watchthelight-labs/WTLIntelGfx/issues/23)) |

## How it stays safe to test

A broken GPU driver can stop a machine before anything reaches the disk, so the kext is built to be harmless until asked:

- It never loads at boot. Its only IOKit personality waits for a resource the kext publishes itself, after `kmutil load -b org.watchthelight.XeGfx`. If a test crashes the Mac, it reboots into a system where XeGfx is not loaded.
- It runs in stages, one sysctl write at a time:

  | `debug.xegfx_stage` | What runs |
  |---|---|
  | 1 | the shim's own state (clock, threads, VM, tunables, task queues) |
  | 2 | a read-only look at the GPU: IDs, BAR sizes, GMD_ID, stolen-memory base, pipe A registers, the GGTT entry behind the panel, PCH watchdog registers, published as the `XeGfxProbe` registry dictionary |
  | 3 | newbus over every PCI device, the DMA layer |
  | 4 | the drm and i915 init routines, i915 display disabled, then a check that the panel still scans out the same memory and pipe A still counts frames |

- A stage that runs longer than `debug.xegfx_wdog` seconds panics on purpose, so a stall becomes a panic report and a reboot instead of a frozen screen.
- `debug.xegfx_log` returns the last 64 KiB of the driver's own console output, and `debug.xegfx_results` the result of each stage.
- `debug.xegfx_env` sets tunables for the next stage (`compat.linuxkpi.i915_enable_guc=3` and the like), so one boot can try several settings.
- The link fails if the kext redefines any symbol the kernel exports (`tools/shadow_check.py`). That bug class killed the first two hardware tests.

## Building

You need the Xcode Command Line Tools (clang and the macOS SDK; the scripts are tested with `SDKROOT` set to the 15.5 SDK) and Python 3. Third-party sources are not in the repository:

- `~/src/xe-src`: sparse clones of `linux` (the Linux kernel), `freebsd` (LinuxKPI lives in `sys/compat/linuxkpi`), `drm-kmod` (commit `c16de0f`, Linux 6.14 level) and `linux-firmware` (`mtl_guc_70.bin` and `LICENSE.i915`, linked into the kext)
- `~/src/deps/open-gpu-${NVRM_TAG:-615.78.08}`: NVIDIA's open-gpu-kernel-modules, whose headers XeGfxAccel compiles against
- `~/src/deps/Vulkan-Headers`: Khronos Vulkan headers for the plugin
- rustup stable for the translator, and the Mesa and libdrm trees `userland/BUILD.md` lists

```
build/build_xegfx.sh          # XeGfx.kext into out/: objects, licence gate, link, KPI / shadow / kcabi checks
build/build_xegfxaccel.sh     # XeGfxAccel.kext, the Metal accelerator
build/build_xegfxintelfb.sh   # XeGfxIntelFB.kext
build/build_xegfxagdc.sh      # XeGfxAGDC.kext
build/build_nmintelfb.sh      # NMIntelFB.kext, the boot framebuffer on the iGPU
build/build_plugin.sh         # the Metal plugin, NVMTLDriver (RELEASE=1 for a release build)
build/build_xlate.sh          # libnvmtl_translate.dylib, Metal AIR to SPIR-V
userland/scripts/build_*.sh   # libdrm, Mesa ANV and the Vulkan loader
sudo tools/install.sh         # into the auxiliary kernel collection (XEGFX_MODE=uninstall to remove)
```

Kexts and the plugin land in `~/src/XeGfx-build` (`OUTROOT`, `XEGFX_OUT`). `build/xeaccel-pkg` and `build/xeintelfb-pkg` hold install scripts that swap one kext in the auxiliary collection and keep a backup. `tools/kpi_split.py` and the link check use [WTLKcAbi](https://github.com/watchthelight-labs/WTLKcAbi), expected in `~/src/kcabi`.

## Layout

| Path | What it is |
|---|---|
| `shim/src/fbsd` | The FreeBSD kernel API on XNU: threads, locks, sleep queues, malloc and UMA, VM pages and objects, newbus and PCI, bus_dma, sysctl, taskqueues, callouts, firmware loading |
| `shim/src/xnu` | The C++ side that talks to IOKit: kext entry and stages, PCI devices, interrupts, DMA, devfs nodes |
| `shim/include` | XNU overrides of FreeBSD and LinuxKPI headers; `xg_bsdnames.h` renames FreeBSD functions that share a name with a kernel export |
| `xkpi/` | Overlay on drm-kmod: replacements for its GPL-only files, LinuxKPI fixes, and the i915 glue the stages call (`xg_i915_*`) |
| `harness/score.py` | Compiles every drm-kmod source for the XNU kernel target; `--obj` builds the objects and runs the licence gate |
| `kexts/XeGfxAccel` | The Metal accelerator (IOAccelerator family) WindowServer and Metal talk to, and the copy of finished frames to the panel |
| `kexts/XeGfxIntelFB`, `kexts/NMIntelFB` | The framebuffer kexts for the built-in panel on the iGPU |
| `kexts/XeGfxAGDC` | The AppleGraphicsDeviceControl service IOPresentment needs before WindowServer gives the framebuffer a display pipe |
| `plugin/` | The Metal driver bundle: Metal API on Vulkan (ANV) |
| `translator/` | The shader translator, Metal AIR to SPIR-V (a metal2vulkan fork) |
| `userland/` | Patches and build scripts for libdrm, Mesa ANV and the Vulkan loader on macOS, and small Vulkan and Metal test tools |
| `tools/` | `link.sh`, `kpi_check.py` (public KPIs only), `shadow_check.py`, `install.sh`, `igfx/` (panel and EDID checks) |
| `build/` | The build scripts above |
| `docs/` | One design note per shim area (`xg_*.md`) and [HOW-IT-WORKS.md](docs/HOW-IT-WORKS.md) |

Until 2026-10-30 everything outside `shim/`, `harness/`, `tools/` and `docs/` lived in the NvGfx fork (branches `xe` and `xe-2.6.2`); its history is there. Fixes to the shared Metal plugin are ported between the two repositories.

## Helping

Testers with any Intel Xe machine are the most useful thing right now, and so is anyone who knows XNU, IOKit or i915 internals. See [CONTRIBUTING.md](CONTRIBUTING.md) and the open issues.

## License

Mixed, by folder. The kernel shim, the build scripts and the tools are under the BSD 2-Clause license (`LICENSE`). The Metal plugin (except `plugin/xedecvt/` and `plugin/xeencvt/`, dual-licensed `MIT OR BSD-2-Clause` by `KSLengYu` in this fork), the accelerator, `XeGfxAGDC` and `NMIntelFB` are forks of NullMoth's driver and stay under PolyForm Noncommercial 1.0.0 (`licenses/`): no commercial use. The translator is LGPL-3.0. `NOTICE` has the full table.
