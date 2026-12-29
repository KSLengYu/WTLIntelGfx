# WTLIntelGfx

[English](README.md)

面向 Arrow Lake-HX Intel Xe 核显（`8086:7D67`）的纯核显 [watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)（`137618a`）分支，在 Lenovo Legion 5 Pro 2025（内置三星 OLED `ATNA60HS01-0` `2560x1600 @ 165 Hz`、运行 `1920x1200` HiDPI、macOS `26.7.3` `25G342`）上实测。

本仓库目前为实验版本，部分使用体验尚不完善，实机仅在单台设备验证。`v0.5` 起已移除双显/独显混合相关脚本与 `LegionHybrid` 代码（另建独立仓库维护）；`v0.6` 起新增纯 Intel Xe 核显 Display 14 外接 DP 支持（`xegfxextdp=desktop`），仅含源码与构建脚本。

## 致谢与来源

- `watchthelight`（[watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)）：`XeGfx`、`XeGfxIntelFB`、`XeGfxAGDC`、构建脚本与基础 `xeflip` / `NVMTL` 架构原作者。
- NullMoth Systems（[nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver)）：`NMXAccel`（`kexts/XeGfxAccel/`、`kexts/XeGfxAGDC/`）与 `NVMTLDriver`（`plugin/`）原作者，使用 PolyForm Noncommercial 1.0.0 协议。
- `samwu07`（[samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl)、[WTLIntelGfx#31](https://github.com/watchthelight-labs/WTLIntelGfx/issues/31)）：ThinkBook 系列社区补丁原作者（`XeGfxIntelFB 0.9.x` `bootvram`、`auxbl`、`wsmark`、`hostsync`、`hostalias`、`framelog`、`surfpin`、`barrier-region`、`renderfix` 日志限频）以及 Issue `#31` 的只读 2D buffer-backed mipmap 替身修复。将 `bootvram` 移植到 `XeGfxIntelFB 0.10`、跳过 OLED 不兼容的 PWM 背光类及 Legion 5 Pro（`8086:7D67`）实机点亮由本分支完成。
- `jxy333967`（[xegfx-thinkbook14plus-mtl#2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2)、[jianxunyun@dfeaac8](https://github.com/jxy333967/jianxunyun/commit/dfeaac89c81a)）：`renderfix-plugin.patch`（纹理屏障自读快照刷新及只读 `bytesPerRow` 回退）。
- `zdienos`（[xegfx-thinkbook14plus-mtl#7](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/7)）：三星 OLED eDP DPCD AUX 亮度调光测试记录，用于实现 `auxbl`。

## 本分支改动

- **v0.10**（`1680x1050` HiDPI @ `165 Hz` 台前调度与 ANV 块加载）：
  - Mesa ANV（`userland/patches/mesa-xegfx.patch`）：扩展 `intel_nir_blockify_uniform_loads.c`（`__APPLE__` 且 `has_lsc`，`ANV_XE_NO_SSBO_BLOCKIFY=1` 可关），把 16/64-bit 只读一致 SSBO/UBO 加载转成 32-bit `load_{ubo,ssbo}_uniform_block_intel`，并将 64B 缓存行对齐基址回退扩展到只读 32-bit SSBO 块加载；`brw_nir.c` 在 rebase 后的 `nir_opt_load_store_vectorize` 中加入 `nir_var_mem_ssbo`。
  - `XeMTLDriver`（`plugin/`）：`ro-tile4` 扩到 16 槽 / 192 MiB LRU（50 ms 宽限期、锁外销毁、补 SRGB 格式、`_roTile4Pend[8]`）；`NVMTL_MPARK_N` `128 -> 256`、`NVMTL_MPARK_BYTES` `384 -> 640 MiB`、`mpark_max_fit` 放宽到 `MIN(bucket * 2, 64 MiB)` 并保留 `1.5x` 阶梯分桶；`NVMTLTexture->_hostBuf` 和 `imported`（`from_host_ptr`）`NVMTLBuffer` 的销毁（`nvmtl_vk_buffer_destroy` -> `mach_vm_deallocate` -> `_hostDealloc`）移到串行队列 `com.nvmtl.hostbuf-reap`（上限 `64`，`NVMTL_XE_SYNC_HOSTBUF_FREE=1` 可关）。
- **v0.9**（`1680x1050` HiDPI @ `165 Hz` 流畅度）：
  - Mesa ANV（`userland/patches/mesa-xegfx.patch`）：将每队列 `xe_last_syncobj` 改为 16 槽 `xe_sync_ring` 与原子 `xe_submit_seq`/`xe_completed_seq`；新增 `xe_retire_list`（128 BO / 256 MiB 上限，非阻塞回收）并在 `DRM_IOCTL_SYNCOBJ_WAIT` 前释放 `bo_cache.mutex`；修复 `anv_DestroyDevice` 清空 `device->queues`，并在 `gem_create` 失败时 drain 后重试。
  - `XeMTLDriver`（`plugin/`）：`NVMTL_WS_MAX_SCALED` 默认 `2 -> 3`，新增 `g_ws_nonscanout_sids[16]` 淘汰旧 SID，保持 `NVMTL_XE_DEFER_SCALE=0`，调整 `NVMTL_MPARK_N=128` 与 `NVMTL_MPARK_MIN1=64 KiB`；`nvmtl_ws_scale_spv.h` 重编为 `8x8` 每线程 4 像素 `uvec4` BDA 脏矩形缩放着色器，配合 4 槽脏区追踪（`NVMTL_XE_SCALE_DIRTY`，默认 `1`）与 `ViewportToNDC` `vb0`/`vb2` 外接框提取；为 `WindowServer` 4-Bpp `storage` 图像启用 `CCS_E` 格式列表；`fbloop` 拆分和 `nvmtl_self_tex_barrier` 改为按 `nvmtl_vk_pipeline_uses_frag_tex` 门控；新增静态种子只读 `Tile4` 缓存 `ro-tile4`（`NVMTL_XE_RO_TILE4`，默认 `1`，4 槽 / 128 MiB 上限，连续 `>=4` 次同 `IOSurfaceGetSeed()` 生效）。
- **v0.8**（原生 `2560x1600 @ 165 Hz` 流畅度）：
  - Mesa ANV（`userland/patches/mesa-xegfx.patch`）：macOS 下对 `slab_parent` 做一次持久化映射，子块跳过 `drmNmxMmap`/`drmNmxMunmap` 与多余 `clflushopt`；新增 `ANV_XE_RESIDENT_MEM`（默认开启，`=0` 关闭）、`xe_unbound_*` 链表及释放前按队列等待 `xe_last_syncobj`；`anv_i915_device_check_status` 按 `100 ms` 节流（`ANV_XE_CHECK_STATUS_MS=0` 关闭）；并同步了未映射纯 GPU BO 走 `PAT 0` `writeback_incoherent` 的改动（`ANV_XE_FORCE_SNOOP=1` 覆盖）。
  - `XeMTLDriver`（`plugin/NVMTLEventSync.m`、`plugin/NVMTLObjects.m`、`plugin/nvmtl_vk.c`）：`g_ws_scanout_sids` 记录实时扫描分辨率 `(w, h)` 并淘汰旧 SID，原生 `2560x1600` 下不再误触发 `nvmtl_vk_cmd_compute_scale_to_host`（`fmt=9999` 计数 `0`）；`GPUPass` 输入清除 `_wsScanout` 并保留内核实时 `st & 0x2u` 降级保护；为 `VK_FORMAT_R16G16B16A16_SFLOAT` 补上单元素格式列表防止 64-bit storage 禁用 `CCS_E`；`nvmtl_spirv_bmask` 过滤 `DescriptorSet >= 2`，`was` 与 `STORAGE_BUFFER` 槽位走 `VkCopyDescriptorSet` 增量拷贝，`nvmtl_address_snapshot` 提升 `dummy_addr` 并按 `hi_tex` 截断扫描。
- **v0.7**（核显 HiDPI 与台前调度流畅度）：
  - `XeGfx`（`xkpi/src/i915/xg_i915_exec.c`、`shim/src/xnu/xg_kext.cpp`、`xkpi/src/i915/i915_request.c`、`xkpi/src/i915/xg_display_{s3,extdp}.c`、`shim/include/xg_{extdp,i915}.h`、`shim/src/xnu/xg_extdp_xnu.cpp`）：新增只读 `debug.xegfx_slpc`（GuC SLPC waitboost 与 GT 频率）、i915 预留翻页 GGTT 槽位，以及 S3/extDP 唤醒同步调整。
  - `XeGfxAccel`、`XeGfxIntelFB`、`XeGfxExtFB`（`kexts/XeGfxAccel/accel/`、`kexts/XeGfxIntelFB/intelfb.cpp`、`kexts/XeGfxExtFB/extfb.cpp`）：新增 `debug.nvaccel_xeflip_gpu_scale`（默认 `1`，翻转 GPU 计算降采样的伴随 `IOSurface`）与 `debug.nvaccel_xeflip_panel_park`（停放内屏 Pipe A `xeflip`，保持 Pipe C 输出）。
  - `XeMTLDriver`（`plugin/`）：新增 4 槽 GPU 计算降采样环（`nvmtl_ws_scale_spv.h`、`_wsScaledSameFrame`）、排除 `_wsCapture` 的 `Tile4`/`CCS_E` 写目标晋升、命令缓冲复位时释放 `_e78Ring`、`WSFRAME` `mp=` 计数，以及仅在 `WindowServer` 启用的 `g_mpark`（下限 `512 KiB`，含 `ipark_steal_mem`，其他进程需 `NVMTL_MEMPARK=1`，`NVMTL_NO_MEMPARK=1` 关闭）。图像分配去掉 `VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT`（回收与销毁传 `dev_addr=0`），让小于 `512 KiB` 的分配留在 ANV slab 分配器；复用命中跳过 `nvmtl_vk_budget_charge` 重复记账，`buftex_room` 按 4096 字节页对齐。
- **v0.6 外接 DP**（Display 14 Pipe C，纯核显）：
  - 核心与工具（`xkpi/src/i915/xg_display_extdp.c`、`shim/include/xg_extdp{,_core}.h`、`shim/src/xnu/xg_extdp_xnu.cpp`、`shim/src/xnu/xg_kext.cpp`、`tools/xegfx-extdp.c`、`tools/test_extdp_core.c`）：新增 `xegfxextdp=probe|arm|desktop`（可选 `xegfxextport=<0..3>`、`xegfxextmode=<idx>`）、TC/C20/TBT/Pipe C 点亮、36 MiB 扫描缓冲、I2C-over-DP-AUX（DDC/CI）与 Pipe C 音频（36 B ELD v2）；`probe` 模式 0 次 MMIO 写、0 次 PCODE 调用。
  - **XeGfxExtFB 0.1.0**（`kexts/XeGfxExtFB/`、`build/build_xegfxextfb.sh`）：Pipe C 独立 `IOFramebuffer`（`IOFBDependentIndex=1`，不依赖 `IONDRVSupport`，`-xegfxextfboff` 可禁用），带 `IOFramebufferI2CInterface` 电源门控、120 s NVRAM 开机守卫（`xegfxextfb-starts`）、无锁 `pmSleepWakeHandler` 以及 `sleepTap` / `familyDidWake` 唤醒恢复（补发 `kIOFBNotifyDidWake`、`DidPowerOn` 并恢复 `pagingState`）。
  - 双屏联动（`XeGfxIntelFB 0.10.25`、`XeGfxAGDC 0.1.2`、`XeGfxAccel 0.9.20`）：`xegfxextdp=desktop` 下 `XeGfxIntelFB` 等待 `XeGfxExtFB` 启动（最多 4000 ms）并置 `xegfx-intelfb-vram-ready`，让 `XeGfxAGDC` 在 `WindowServer` 打开前注册双屏（`idx >= 1` 返回 8 bpc）；`XeGfxAccel` 注册 head 4（Pipe A）与 head 1（Pipe C），双 `xeflip` 通过 `xf_place_avoid` 避让 GGTT 槽位。
  - S3 休眠唤醒（`xeintelfbsleep=1`）：睡前关闭 Pipe C 并屏蔽睡眠期 MMIO；唤醒后重写 GGTT `0x80fa0000` 处 9216 页扫描 PTE（`xg_i915_extdp_restore_ggtt`），调用 `audio_wake(1)` 并在 200 ms 后异步重建（最多重试 12 次）。

- **XeGfxIntelFB 0.10.25**（`kexts/XeGfxIntelFB/`）：
  - 将 `bootvram` 移植到 `0.10`（追加 stolen-memory 显存范围、补齐 `IOFBDependentID`/`IOFBDependentIndex`/EDID `NVRMTiming`），绕开 OLED 不兼容的 PWM 背光类（搭配 `XeGfxAGDC 0.1.2`）。
  - 集成 OLED DPCD AUX 调光（`0x340`-`0x357`，`4-500 nits`，`APP0002`）、0 nits 熄屏控制（`debug.xeintelfb_blank`）、16:10 HiDPI 分辨率、HiDPI 光标缩放（`debug.xeintelfb_cursor_scale`）与 `debug.xeintelfb_10bit`。
  - 接通 Pipe A 硬件 LRR 刷新率切换（`TRANS_VTOTAL_A`、`TRANS_VRR_VMAX_A` / `TRANS_VRR_FLIPLINE_A` / `TRANS_PUSH_A`、`DPCD[0x107]=0x80`）：在系统设置暴露原生 `ProMotion`（`165 <-> 60 Hz` 自适应，`verticalBlankingExtension=2856`）及固定 `120 Hz` / `60 Hz` 档位（`debug.xeintelfb_promotion`、`debug.xeintelfb_rr_hw`、`debug.xeintelfb_hw_hz`）。
  - 光标平面扩至 3 槽 GGTT 缓冲（`0xfffa0000`、`0xfef80000`、`0xfef40000`）并做 `CUR_SURFLIVE` 避让、放宽 `512x512` `convertCursorImage` 解码、写入 `CUR_BASE` 前按 64 字节行执行 `clflushopt + mfence` 落盘，修正 `CUR_CTL -> CUR_POS -> CUR_BASE` 写入顺序与帧同步提交（`debug.xeintelfb_cur_sync=2`），解决摇一摇缩小时箭头上下错断与残影；`xifbIopArmed()` 改为检查 `xegfx-iop-live`。
- **XeGfxAccel 0.9.20**（`kexts/XeGfxAccel/accel/`）与 **XeGfxAGDC 0.1.2**（`kexts/XeGfxAGDC/`）：
  - 常驻单核显翻页线程（`nvXeFlipAsyncWorkerMain`，`debug.nvaccel_xeflip_async_worker=1`）+ 1 帧异步流水重叠（`debug.nvaccel_xeflip_pipeline=1`）、`XF_PLACE_LO=0x08000000u`，并在 16 线程 SWAR 3:2 缩放核启用 32 行原子动态分块调度（`xfScaleRunChunks`、`movntiq`）。
  - `XF_SLOT_STRIDE` 扩至 40 MiB（`0x02800000u`），加入 10-bit `L10R` 解包路径、扫描输出表面跟踪（`debug.xegfx_scanout_sids`）及睡眠/关机 `nvXeFlipShutdown`。
  - 接通 `'XGDR'` selector `5`（`nvXeSurfWait` 阻塞等待消费端表面就绪，保留 selector `2` 回退），搭配 **XeEncVT** GT1 RC6/`Wa_22016122933` 修复、沙盒 `_sysconf` 处理及 AQP 降码率 QP 补偿（`6 * log2(old/new)`，高分辨率最小 QP `22.0`、静止下限 `24.5`），缓解无线随航帧同步抖动（快速拖窗卡顿尚未确认完全修复）；另在 `xeflip_core.h` 补齐 Display 14 `xf_scaler_phase()` u2.13 + `PS_PHASE_TRIP`、`PLANE_WM`/SAGV 水位与 `PIPE_DSL` VBlank 避让（默认仍为 `0`）。
  - `xegfx=1` 下 `XeGfxAGDC` 自动武装 AGDC+K5，`XeGfxAccel` 通过 `autoArmWork` / `tryAutoArmNow` 自动启用显示管线与 IOP；仅在 `WindowServer` 已打开 framebuffer（`fbOpened`）时才触发 `deliverModeChange()` 以消除开机 `WindowServer` 崩溃，并在首次 `performTransaction` 成功后标记 `xegfx-iop-live`。
- **XeMTLDriver**（`plugin/`、`build/build_plugin.sh`）：
  - 独立打包 `XeMTLDriver`（`XeMTL*`，`0x8086`），通过 `-Wl,-exported_symbol,"_OBJC_*"` 导出隔离，将每命令缓冲描述符缓存扩至 `NVMTL_SCACHE_CAP=64`、`NVMTL_SCACHE_SLOTS=32`，支持 `{VkCommandPool, VkCommandBuffer}` 复位复用。
  - 将 Intel 着色器缓存隔离到 `spvcache-xe` 避免与 `NVMTLDriver` 互相驱逐，并在 `WindowServer` 内为 ANV 及延迟加载的 NVK 重绑定 `_getuid` / `_getgid`，使 Mesa 磁盘缓存 `nvmtl-mesa` 在 `ruid=0 / euid=88` 下正常生效。
  - 在 `XeMTLDriver` 增加 `xemtl_sidecar_shim_autoload()` 构造函数，在 `avconferenced`、`SidecarDisplayAgent` 与 `vcp*` 启动时自动加载同目录下的 **libxevencvt.dylib**（SidecarFix-Xe 注入库，区别于 `libxeencvt.dylib`；供 [LYSidecarFix-Xe](https://github.com/KSLengYu/LYSidecarFix-Xe) 使用）。
  - 修复 macOS 26 `RenderBox` 双颜色附件分层图标透明破洞（`VK_EXT_attachment_feedback_loop_layout` 与克隆管线 AIR 反射保留）、`NVMTLEventSync.m` 跨队列 `submitAhead` 互斥条件变量同步、只读 `_hostRO` 零拷贝、`RGBA16F` / `A8Unorm` 计算重排替身与可重试 `nvmtl_vk_init()`。
- **XeGfx.kext**（`kext/`、`shim/`、`xkpi/`、`userland/patches/`）：将 `IOResourceMatch` 改为 `IOKit`，支持 `xegfx=1` 内核态早期自动拉起（配合 NVRAM `xegfx-auto-starts >= 2` 回退保护与内核自启动期间跳过 AuxKC 30 秒缺失固件等待），放宽 `fbr_run` 为 `(u64)surf + size > GUC_GGTT_TOP` 修复 Arrow Lake Media GT1 GuC/HuC 地址重叠，为 `xg_i915_exec.c` 补入 GT PM wake 与 `clflush` 并合入 `linux_hrtimer.c`/`linux_idr.c`；同时包含 `'XGDR'` IOKit 节点接口（QuickTime Player 4K 10-bit HEVC 稳态 `xeflip` 73.10 FPS，播放器 CPU 23.4%，`VTDecoderXPCService` 0.0% 对比软解 205.9% + 86.1%，退出后 `xegfx_fd` 句柄数归零）。
- **xg_display_s3.c** 与 `xg_mem.c`（`shim/src/xnu/xg_kext.cpp`、`shim/src/fbsd/xg_mem.c`、`kexts/XeGfxIntelFB/intelfb.cpp`、`kexts/XeGfxAccel/accel/`）：在 `xeintelfbsleep=1` 下，`XeGfxResident` 接入 `GFX0` 电源树并在睡眠期间门控 ioctl，唤醒时执行 `i915_pm_ops` 恢复、PCI Memory/BusMaster 重启与 Display 14 内置 eDP 1.4 OLED 冷启动（`CDCLK`、`C10 PHY`、无 DSC 的 `DPCD 0x115` 链路训练、4000 条 GOP GGTT PTE 恢复、Plane 1A/Cursor DDB 与水位、Intel TCON 背光）；`XeGfxIntelFB` 在睡眠期屏蔽光标与 VBL 并在醒后 250 ms 重写 3 槽光标 PTE 与 AUX 背光，`XeGfxAccel` 在醒后 1000 ms 重武装 `xeflip` 并新增只读 `debug.xegfx_c10_vdr`。`xg_mem.c` 将 `xg_nw` 原子预留池扩至 `4096`/`1024`、加双检补池循环，且仅把真正不可抢占/原子态的 `M_NOWAIT` 分配送入预留池（可睡眠上下文直走 `IOMalloc`），将 `debug.xegfx_mem` `misses` 从 5 分钟 `9781` 次降到 3 轮 S3 `0` 次。

## 实测数据

测试机：Lenovo Legion 5 Pro 2025（`8086:7D67`，内屏 `1920x1200` HiDPI = `3840x2400 -> 2560x1600`，`debug.nvaccel_xeflip_scaler=0`，`async_worker=1`，`threads=16`）：

- **v0.10**（2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`，`hw_hz=16504`，`SLPC=1850 MHz`，`async_drop=0`，`gpu_timeouts=0`，`0` 新 `.ips` 崩溃）：`spv_anv_stats` / `dump_isa`（`13/13` 热着色器 `rc=0`）：`552baab9`（`512b6240`）SIMD32 SENDs `71 -> 16`、cycles `9712 -> 6416`（`0` 个 `send.ugm (16)` gather）；`883e6393`（`10180731`）SIMD32 SENDs `66 -> 12`、cycles `7680 -> 3892`；`a04eec3d`（`6a4c50a3`）SIMD8 SENDs `897 -> 840`、spills `8 -> 7`、fills `19 -> 18`、max live `171 -> 169`。`PASSTIME` `0db6a4d9`（`2942x1882`）p90/max `3184.6/3199.8 -> 1463.5/1485.3 us`，`883e6393`（`3360x2100`）`4957.6 -> 3909-3945 us`。两轮热态 10 场景测试：`DOCK_MAG_IDLE` `164.5 / 164.4 FPS`，`DOCK_MAG_OPEN` `162.4 / 164.8 FPS`，`DRAG_MAIN_SET` `163.0 / 163.5 FPS`，`DOCK_MAG_AGY_OPEN` `162.3 / 161.5 FPS`，`DRAG_AGY` `135.2 / 139.2 FPS`，`ZOOM_SETTINGS_R2` `82.1 / 85.5 FPS`，`ZOOM_LEGION_R2` `76.5 / 78.8 FPS`，`ZOOM_AGY_R2` `72.2 / 69.9 FPS`（`DIAG` `74.1 FPS`），`REV_RESTORE`（`1660,60`）`77.4 / 73.0 FPS`。`WSFRAME`（`n=2488`）`dn` 中位 `65 us` / p95 `141 us` / 最大 `4.9 ms`（`>10 ms = 0`，此前 `51.6 ms`），`qgpu >30 ms = 3` / 最大 `34.6 ms`（此前 `93.9 ms`），`mpark` `+281 hits / +39 steals / +1 miss`；2 秒 CPU 采样中 `372` 个 `anv_xe_queue_seq_done` 采样转移到了 `com.nvmtl.hostbuf-reap`（超过 `64` 个上限时 `delete_image` 仍有 `109` 采样同步等待）。
- **v0.9**（2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600 @ 165 Hz`，`hw_hz=16504`，`SLPC=1850 MHz`，`async_drop=0`，`gpu_timeouts=0`，`0` 新 `.ips` 崩溃）：`DOCK_MAG_IDLE` `163.1 -> 165.2 FPS`，`DOCK_MAG_OPEN` `136.9 -> 163.3 FPS`，`DRAG_MAIN_SET` `149.0 -> 163.2 FPS`，`DOCK_MAG_AGY_OPEN` `157.1 -> 159.4 FPS`，`DRAG_AGY` `132.4 -> 135.7 FPS`，`ZOOM_SETTINGS_R2` `66.6 -> 68.6 FPS`，`ZOOM_LEGION_R2` `65.3 -> 67.7 FPS`，`ZOOM_AGY_R2` `54.3 -> 55.4-61.1 FPS`，`REV_RESTORE` `43.1 -> 57.6-68.9 FPS`（`REV_HIDE` 在前 0.4 s 收完动画，后 0.5 s 静止 0 帧）。`WSFRAME`（`n=1106`）`total avg 4492 -> 3902.5 us`（`med 4053.0 us`），`g med 726 -> 559.0 us`，`qcpu avg 754.5 -> 247.9 us`；`fmt=9999` `88` 对比 `b3d3117a` `47`（0 漏缩放），全屏缩放 `670.8 -> 557.3-562.6 us`，局部矩形 `251x250 = 10 us`、`251x249 = 21 us`、`251x7 = 8 us`、`1780x853 = 210 us`；`b3d3117a` 中位数在 `DRAG_SET+ZOOM_AGY` 下 `1374 -> 617.1 us`（`REVEAL` 下 `1227.7 us`）；CPU 采样 `__ulock_wait2` `504 -> 43`、`ResetCommandPool` `253 -> 0`、`nvmtlWaitExecutionDone:` `176 -> 0`。
- **v0.8**（2026-12-29 原生 `2560x1600 @ 165 Hz`，`hw_hz=16504`，`SLPC=1850 MHz`，`fmt=9999=0`，`async_drop=0`，`gpu_timeouts=0`，`0` 新 `.ips` 崩溃）：`vk_sub_bench` `N=300 devlocal` `sub med 137 -> 14 us`、`N=600 userptr` `390 -> 20 us`。`DOCK_MAG_OPEN`（系统设置）`83.6 -> 155.3 FPS`，`DOCK_MAG_AGY_OPEN` `132.9 -> 156.0 FPS`，`DOCK_MAG_IDLE` `151.9 FPS`（稳态 `16-17/100ms`），`DRAG_MAIN`（系统设置）`90.0 -> 153.7 FPS`，`ZOOM_AGY_R2` `87.5 -> 122.0 FPS`（后段 `16-17/100ms`），`ZOOM_SETTINGS_R2` `62.5 -> 90.5 FPS`，`ZOOM_LEGION_R2` `53.3 -> 77.2 FPS`，`REV_RESTORE` 300 ms 动画期内 `16-17/100ms`，`DRAG_AGY` `110.9 FPS`。
- **v0.7**（2026-12-29 `1680x1050` HiDPI = `3360x2100 -> 2560x1600`，`165 Hz`，`SLPC=1850 MHz`，`rtd3_state=3`）：`DOCK_MAG`（250 Hz，350 步 x 4 ms）打开应用时 `162.2 FPS`，空闲时 `154.8 FPS`（`zeroBins=0`、`d_maps=0`）。`ZOOM_AGY` 从 `15 FPS`（`qgpu_max 52.3-81 ms`，worker `sys 374.6 ms` / `6.81 ms/CB`）升到 `55.4-68.5 FPS`（`zeroBins=0`、`qgpu_max 20.05 ms`、`d_mp=28/17/0`，worker `sys 135.43 ms` / `0.71 ms/CB`，单帧 GPU `17.2 ms`）。`ZOOM_LEGION` `18 -> 44.2 FPS`（`qgpu_max 7.11 ms`）；`ZOOM_SETTINGS` `59.7 FPS`（`qgpu_max 12.93 ms`）；`REV_HIDE` `qgpu_max 69.6 -> 15.74 ms`；`REV_RESTORE` `60.8 FPS`（`qgpu_max 20.32 ms`）。
- **v0.6**（2026-12-20 `16IAX10` + `LG ULTRAGEAR` 外接 DP）：TC1 与 TC2 均可驱动 Pipe C（`2560x1440@143.973Hz`、`link=540000KHz x4`、`cr=1 eq=1`、`iir=00000000`、`debug.nvaccel_xeflip=1`）。`XeGfxIntelFB: extfb handoff: waited 550 ms (started=1 done=0)`；`SPDisplaysDataType` 同时列出内屏 `1920x1200@165.00Hz`（`unit=0`，`3840x2400px`）与 `LG ULTRAGEAR` `2560x1440@144.00Hz`（`unit=1`），未写死分辨率，重启后自动恢复。`ddc(0x10): ok cur=54 max=100`，`aud: en=1 eld=36B`，120 s 后 3 个 NVRAM 守卫变量均清为 `%00`。68 s S3 睡眠、手动按键 4.468 s 唤醒后：`restored 9216 scanout PTEs at GGTT 0x80fa0000`、`S3 resume enable(tc=0 mode=0 hpd=0x1 attempt=1) -> 0`、`S3 wake sync: Pipe C active (TC1 2560x1440 changed=0)`、`DidWake true + 1 x false (0x0/0x0)`、`iir=00000000`、`aud: en=1 eld=36B`、`ddc(0x10): ok cur=54 max=100`。主机单元测试 `test_extdp_core`：`ALL PASSED (12/12 test suites)`。
- **v0.5**（2026-12-18 `xeintelfbsleep=1` ACPI S3）：Display 14 eDP OLED 冷恢复完成（`pw=00000c0f cdclk=003803be/c0000019 pclk=f0008401 cr=1 eq=1 dp=77/77/81 tr=0a tconf=c0000000 frm=6->9 surf=80000000`），`exec=6/6`，连续 3 轮 S3 `WindowServer` 存活，`debug.xegfx_mem` `misses=0`（修复前 5 分钟 `9781`），`xegfx_surface_gpu_timeouts=0`。
- **v0.5**（2026-12-15 缓存与无线随航）：`WindowServer` 开机 CPU 耗时从 `182.80 s` 降到 `76.41 s`（`spvcache-xe`）再到 `42.58 s`（首轮 `nvmtl-mesa` 编译 620 个文件）；热缓存含 `nvmtl-mesa` 1,110 个文件与 `spvcache-xe` 395 个文件 / 6.4 MiB（`0` 次未命中）。无线随航 `tier=xe-h264`（`22 Mbps`、`MaxKeyInt=0`）`CGDS_RATE` 约 `55 fps`，`Enc_time 8-10 ms`，`drop_fps=0.00`，`Uplink PLR=0.00%`，`RTT 4-5 ms`。
- **v0.5**（`XeGfxAccel 0.9.20` `xeflip_pipeline=1`、`XeGfxIntelFB 0.10.25`）：`drag_bench` `1920x1200` HiDPI 下 `ProMotion 165 Hz`（`hw_hz 165.16-165.70 Hz`）不透明 `159.8-161.9 FPS`、毛玻璃 `163.4 FPS`（`98.2%` 帧间隔稳定 `6.06 ms`）；`120 Hz`（`hw_hz 120.29 Hz`）不透明 `114.3 FPS`；`60 Hz`（1 秒实测 `59.90 Hz`）不透明 `58.0 FPS`、毛玻璃 `59.4 FPS`。
- **v0.5**（`XeGfxIntelFB 0.10.25`）：硬件光标遥测 `slots=3 ok=34 dec=1 live=fef80000 base=fef80000 sync=2 vbl_dsl=17 hw_hz=16548`，内置 OLED 上未再出现光标分裂或摇一摇缩小残影。
- **v0.4**（6 个 Tahoe 分层图标相对 Apple M1 Pro）：42/42 采样点像素差在 `+-1/255` 内（10/10 系统应用中心 `1024/1024` 像素 `alpha >= 245`）。
- **v0.2**（`drag_bench` 8 秒中段 5 秒稳态）：不透明 `161.5 FPS`，毛玻璃 `153.5 FPS`，`drop=0`，`timeouts=0`。
- **v0.1**（`drag_bench` 3 秒空载）：`async_worker=1` 不透明 `104.5 FPS`（`314` 次翻页）对比 `async_worker=0` 的 `82.9 FPS`（`249` 次翻页，`+26%`）；毛玻璃 `88.9 FPS`（`267` 次翻页）。

## 已知限制

- 原生 `2560x1600 @ 165 Hz`（`v0.8`）下，`DRAG_AGY`（`110.9 FPS`）与双窗口台前调度缩放（`ZOOM_SETTINGS_R2` `90.5 FPS`、`ZOOM_LEGION_R2` `77.2 FPS`）仍低于 `165 FPS`；`1680x1050` HiDPI（`v0.10`）下，`DRAG_AGY` 为 `135.2-139.2 FPS`，放大填充全屏窗口的台前调度缩放为 `ZOOM_SETTINGS_R2` `82.1-85.5 FPS`、`ZOOM_LEGION_R2` `76.5-78.8 FPS`、`ZOOM_AGY_R2` `69.9-74.1 FPS`；多命令缓冲突发期间 `qgpu` 仍可达 `34.6 ms`（`3` 帧 `>30 ms`），瞬间释放超过 `64` 个 `imported` buffer 时会回退到 `delete_image` 同步等待 `anv_xe_queue_seq_done`（2 秒采样 `109` 次）。
- `debug.nvaccel_xeflip_scaler=1` 无法在 `3840x2400 -> 2560x1600 @ 165 Hz`（`1920x1200` HiDPI）上启用 Display 14 硬件平面缩放：面板像素时钟为 `743.2 MHz`（`2760 x 1632 @ 165 Hz`，LRR 降频到 `60 Hz` 时仅拉长 `VTOTAL=4488`、像素时钟不变），`1.5 x 1.5 = 2.25x` 缩减需要 `1,672.2 MHz` 吞吐（2 PPC 下要求 `CDCLK >= 836.1 MHz`），超出当前 `CDCLK_CTL` `480.0 MHz`（`2x = 960 MHz`）及 Display 14 硬件上限 `652.8 MHz`（`2x = 1,305.6 MHz`）。因此 `xf_scaler_cdclk_ok()` 会将该分辨率留在 16 线程 CPU SWAR 路径（约 `1.0 ms`/帧）；`xeflip_core.h` 中的 `xf_scaler_phase()`（`PS_PHASE_TRIP`）、`PLANE_WM`/SAGV 水位与 `PIPE_DSL` 避让保留给更小缩放比或低时钟场景，默认仍为 `0`。
- 仅在 Lenovo Legion 5 Pro 2025（`8086:7D67`，三星 OLED `ATNA60HS01-0`）搭配 `XeGfx 0.0.48` 与 `XeGfxAGDC 0.1.2` 验证。
- `XeGfxIntelFB` 仅驱动内置 eDP 面板；核显外接 DP 由 `XeGfxExtFB` 驱动（`xegfxextdp=desktop`，默认 8 bpc，内屏 10 bpc 不受影响）。
- `xegfxextmode` 只接受 EDID 模式下标，不解析 `WxH@Hz` 字符串。
- 单独息屏（非系统 S3 睡眠）不会对 Pipe C 执行 DPMS 断电。
- 这台 `16IAX10` 固件不响应 `pmset schedule wake` RTC 定时唤醒，S3 需按电源键、敲键盘或开盖唤醒。
- ACPI S3 睡眠唤醒需加 `xeintelfbsleep=1`，目前仅在 `ATNA60HS01-0` Display 14 无 DSC eDP 1.4 面板与 TC1 所接 `LG ULTRAGEAR` 实测，不支持 S0ix 待机。
- Safari（`com.apple.WebKit.GPU`）播放 HEVC 仍走 `VCPHEVC` 软解：`WebKit.GPU` 启用了 `library-validation`，无法加载 `/Library/GPUBundles/XeMTLDriver.bundle`；VideoToolbox 在客户端进程内的 `FigRegistry`（只扫描 `/System/Library/Video/Plug-Ins`）选型后把 `DecoderID` 指定为 `com.apple.videotoolbox.videodecoder.hevc.vcp` 发往 `VTDecoderXPCService`，导致服务侧已注册的 `XeDecVT` 不会被选中。
- 未预先初始化 Metal 的 CLI 进程首次调用 `VTDecompressionSessionCreate`（约 887-900 ms）会回退软解，因为 `FigRegistryCopyFilteredItemList` 早于 Metal 设备加载注册 `XeDecVT` 之前执行；同一进程从第二次调用起（约 0.4 ms）命中 `XeDecVT`。
- 不支持 HDR 输出（DPCD `0x340`-`0x357` 仅用于内置 OLED 的 SDR 亮度调节）。
- 无线随航快速拖动窗口仍可能卡顿，尚未确认完全修复。
- 重启后首次台前调度缩放仍会出现约 10 次 `g_mpark` 冷未命中，用于预热池。
- `XeGfx` 处于未初始化空闲态（`xegfx=0` 或 `xegfx-auto-starts >= 2`）时读取 `debug.xegfx_slpc` 会触发 `xg_i915_slpc_diag -> lkpi_pci_get_device(NULL)` 空指针 panic（`CR2=0x2a`），未修。

## 许可证

按目录分协议（完整表格见 [NOTICE](NOTICE)）：
- `kexts/XeGfxIntelFB/`、`shim/`、`kext/`、`harness/`、`tools/`、`docs/`、`userland/` 脚本与 `build/`：BSD 2-Clause（`LICENSE`）。
- `plugin/`（不含 `plugin/xedecvt/` 与 `plugin/xeencvt/`）、`kexts/XeGfxAccel/`、`kexts/XeGfxAGDC/` 与 `kexts/NMIntelFB/`：PolyForm Noncommercial 1.0.0（`licenses/PolyForm-Noncommercial-1.0.0.md`）。
- `plugin/xedecvt/` 与 `plugin/xeencvt/`（`KSLengYu` 编写）：`MIT OR BSD-2-Clause` 双协议（`licenses/MIT.txt`）。
- `kexts/XeGfxExtFB/`、`shim/include/xg_extdp*.h`、`shim/src/xnu/xg_extdp_xnu.cpp`、`xkpi/src/i915/xg_display_extdp.c`、`tools/xegfx-extdp.c` 与 `tools/test_extdp_core.c`：MIT（`licenses/MIT.txt`）。
- `translator/`：LGPL-3.0（`translator/LICENSE`）。
- 仓库仅含源码与构建脚本，不附带编译好的 `.kext` 或 Mach-O 二进制文件。

完整版本记录见 [CHANGELOG.md](CHANGELOG.md)。
