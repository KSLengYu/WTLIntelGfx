# WTLIntelGfx

[English](README.md)

面向 Arrow Lake-HX Intel Xe 核显（`8086:7D67`）的纯核显 [watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)（`137618a`）分支，在 Lenovo Legion 5 Pro 2025（内置三星 OLED `ATNA60HS01-0` `2560x1600 @ 165 Hz`、运行 `1920x1200` HiDPI、macOS `26.7.3` `25G342`）上实测。

本仓库处于持续优化中，目前为实验版本，Intel Xe 核显硬编路径下的无线随航在持续快速拖窗时仍有偶发卡顿（未解决），部分使用体验尚不完善，实机仅在单台设备验证。`v0.5` 起已移除双屏/混合双显相关脚本与 `LegionHybrid` 代码（另建独立仓库维护），本仓库只保留纯 Intel Xe 核显部分，仅含源码与构建脚本。

## 致谢与来源

- `watchthelight`（[watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)）：`XeGfx`、`XeGfxIntelFB`、`XeGfxAGDC`、构建脚本与基础 `xeflip` / `NVMTL` 架构原作者。
- NullMoth Systems（[nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver)）：`NMXAccel`（`kexts/XeGfxAccel/`、`kexts/XeGfxAGDC/`）与 `NVMTLDriver`（`plugin/`）原作者，使用 PolyForm Noncommercial 1.0.0 协议。
- `samwu07`（[samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl)、[WTLIntelGfx#31](https://github.com/watchthelight-labs/WTLIntelGfx/issues/31)）：ThinkBook 系列社区补丁原作者（`XeGfxIntelFB 0.9.x` `bootvram`、`auxbl`、`wsmark`、`hostsync`、`hostalias`、`framelog`、`surfpin`、`barrier-region`、`renderfix` 日志限频）以及 Issue `#31` 的只读 2D buffer-backed mipmap 替身修复。将 `bootvram` 移植到 `XeGfxIntelFB 0.10`、跳过 OLED 不兼容的 PWM 背光类及 Legion 5 Pro（`8086:7D67`）实机点亮由本分支完成。
- `jxy333967`（[xegfx-thinkbook14plus-mtl#2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2)、[jianxunyun@dfeaac8](https://github.com/jxy333967/jianxunyun/commit/dfeaac89c81a)）：`renderfix-plugin.patch`（纹理屏障自读快照刷新及只读 `bytesPerRow` 回退）。
- `zdienos`（[xegfx-thinkbook14plus-mtl#7](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/7)）：三星 OLED eDP DPCD AUX 亮度调光测试记录，用于实现 `auxbl`。

## 本分支改动

- **XeGfxIntelFB 0.10.25**（`kexts/XeGfxIntelFB/`）：
  - 将 `bootvram` 移植到 `0.10`（追加 stolen-memory 显存范围、补齐 `IOFBDependentID`/`IOFBDependentIndex`/EDID `NVRMTiming`），绕开 OLED 不兼容的 PWM 背光类（搭配 `XeGfxAGDC 0.1.2`）。
  - 集成 OLED DPCD AUX 调光（`0x340`-`0x357`，`4-500 nits`，`APP0002`）、0 nits 熄屏控制（`debug.xeintelfb_blank`）、16:10 HiDPI 分辨率、HiDPI 光标缩放（`debug.xeintelfb_cursor_scale`）与 `debug.xeintelfb_10bit`。
  - 接通 Pipe A 硬件 LRR 刷新率切换（`TRANS_VTOTAL_A`、`TRANS_VRR_VMAX_A` / `TRANS_VRR_FLIPLINE_A` / `TRANS_PUSH_A`、`DPCD[0x107]=0x80`）：在系统设置暴露原生 `ProMotion`（`165 <-> 60 Hz` 自适应，`verticalBlankingExtension=2856`）及固定 `120 Hz` / `60 Hz` 档位（`debug.xeintelfb_promotion`、`debug.xeintelfb_rr_hw`、`debug.xeintelfb_hw_hz`）。
  - 光标平面扩至 3 槽 GGTT 缓冲（`0xfffa0000`、`0xfef80000`、`0xfef40000`）并做 `CUR_SURFLIVE` 避让、放宽 `512x512` `convertCursorImage` 解码、写入 `CUR_BASE` 前按 64 字节行执行 `clflushopt + mfence` 落盘，修正 `CUR_CTL -> CUR_POS -> CUR_BASE` 写入顺序与帧同步提交（`debug.xeintelfb_cur_sync=2`），解决摇一摇缩小时箭头上下错断与残影；`xifbIopArmed()` 改为检查 `xegfx-iop-live`。
- **XeGfxAccel 0.9.20**（`kexts/XeGfxAccel/accel/`）与 **XeGfxAGDC 0.1.2**（`kexts/XeGfxAGDC/`）：
  - 常驻单核显翻页线程（`nvXeFlipAsyncWorkerMain`，`debug.nvaccel_xeflip_async_worker=1`）+ 1 帧异步流水重叠（`debug.nvaccel_xeflip_pipeline=1`）、`XF_PLACE_LO=0x08000000u`，并在 16 线程 SWAR 3:2 缩放核启用 32 行原子动态分块调度（`xfScaleRunChunks`、`movntiq`）。
  - `XF_SLOT_STRIDE` 扩至 40 MiB（`0x02800000u`），加入 10-bit `L10R` 解包路径、扫描输出表面跟踪（`debug.xegfx_scanout_sids`）及睡眠/关机 `nvXeFlipShutdown`。
  - `xegfx=1` 下 `XeGfxAGDC` 自动武装 AGDC+K5，`XeGfxAccel` 通过 `autoArmWork` / `tryAutoArmNow` 自动启用显示管线与 IOP；仅在 `WindowServer` 已打开 framebuffer（`fbOpened`）时才触发 `deliverModeChange()` 以消除开机 `WindowServer` 崩溃，并在首次 `performTransaction` 成功后标记 `xegfx-iop-live`。
- **XeMTLDriver**（`plugin/`、`build/build_plugin.sh`）：
  - 独立打包 `XeMTLDriver`（`XeMTL*`，`0x8086`），通过 `-Wl,-exported_symbol,"_OBJC_*"` 导出隔离，将每命令缓冲描述符缓存扩至 `NVMTL_SCACHE_CAP=64`、`NVMTL_SCACHE_SLOTS=32`，支持 `{VkCommandPool, VkCommandBuffer}` 复位复用。
  - 在 `XeMTLDriver` 增加 `xemtl_sidecar_shim_autoload()` 构造函数，在 `avconferenced`、`SidecarDisplayAgent` 与 `vcp*` 启动时自动加载同目录下的 **libxevencvt.dylib**（供 [SidecarFix-Xe](https://github.com/KSLengYu/SidecarFix-Xe) 使用）。
  - 修复 macOS 26 `RenderBox` 双颜色附件分层图标透明破洞（`VK_EXT_attachment_feedback_loop_layout` 与克隆管线 AIR 反射保留）、`NVMTLEventSync.m` 跨队列 `submitAhead` 互斥条件变量同步、只读 `_hostRO` 零拷贝、`RGBA16F` / `A8Unorm` 计算重排替身与可重试 `nvmtl_vk_init()`。
- **XeGfx.kext**（`kext/`、`shim/`、`xkpi/`、`userland/patches/`）：将 `IOResourceMatch` 改为 `IOKit`，支持 `xegfx=1` 内核态早期自动拉起（配合 NVRAM `xegfx-auto-starts >= 2` 回退保护与内核自启动期间跳过 AuxKC 30 秒缺失固件等待），放宽 `fbr_run` 为 `(u64)surf + size > GUC_GGTT_TOP` 修复 Arrow Lake Media GT1 GuC/HuC 地址重叠，为 `xg_i915_exec.c` 补入 GT PM wake 与 `clflush` 并合入 `linux_hrtimer.c`/`linux_idr.c`；同时包含 `'XGDR'` IOKit 节点接口（QuickTime Player 4K 10-bit HEVC 稳态 `xeflip` 73.10 FPS，播放器 CPU 23.4%，`VTDecoderXPCService` 0.0% 对比软解 205.9% + 86.1%，退出后 `xegfx_fd` 句柄数归零）。

## 实测数据

测试机：Lenovo Legion 5 Pro 2025（`8086:7D67`，内屏 `1920x1200` HiDPI = `3840x2400 -> 2560x1600`，`debug.nvaccel_xeflip_scaler=0`，`async_worker=1`，`threads=16`）：

- **v0.5**（`XeGfxAccel 0.9.20` `xeflip_pipeline=1`、`XeGfxIntelFB 0.10.25`）：`drag_bench` `1920x1200` HiDPI 下 `ProMotion 165 Hz`（`hw_hz 165.16-165.70 Hz`）不透明 `159.8-161.9 FPS`、毛玻璃 `163.4 FPS`（`98.2%` 帧间隔稳定 `6.06 ms`）；`120 Hz`（`hw_hz 120.29 Hz`）不透明 `114.3 FPS`；`60 Hz`（1 秒实测 `59.90 Hz`）不透明 `58.0 FPS`、毛玻璃 `59.4 FPS`。
- **v0.4**（6 个 Tahoe 分层图标相对 Apple M1 Pro）：42/42 采样点像素差在 `+-1/255` 内（10/10 系统应用中心 `1024/1024` 像素 `alpha >= 245`）。
- **v0.2**（`drag_bench` 8 秒中段 5 秒稳态）：不透明 `161.5 FPS`，毛玻璃 `153.5 FPS`，`drop=0`，`timeouts=0`。

## 已知限制

- 在 `3840x2400 -> 2560x1600 @ 165 Hz` 下启用 `debug.nvaccel_xeflip_scaler=1` 时，移动窗口会黑屏且字体失真，默认保持 `0`。
- 桌面上可能随机出现一两条横向噪点带，移动窗口或触发重绘后消失。这是显示通路的瞬态缓存一致性问题，不影响数据与稳定性，正在跟踪修复。
- 仅在 Lenovo Legion 5 Pro 2025（`8086:7D67`，三星 OLED `ATNA60HS01-0`）搭配 `XeGfx 0.0.48` 与 `XeGfxAGDC 0.1.2` 验证。
- `XeGfxIntelFB` 仅驱动内置 eDP 面板；不处理双显机器的外接显卡输出与系统 S3/S0ix 睡眠唤醒（`pmset sleep 0`）。
- `XeEncVT` 核显 H.264 硬编与 `XGDR` 表面同步已接入 [SidecarFix-Xe](https://github.com/KSLengYu/SidecarFix-Xe)，有线随航已可用；无线随航在 Xe 核显硬编端持续快速拖窗时仍有偶发卡顿，未修。
- Safari（`com.apple.WebKit.GPU`）播放 HEVC 仍走 `VCPHEVC` 软解：`WebKit.GPU` 启用了 `library-validation`，无法加载 `/Library/GPUBundles/XeMTLDriver.bundle`；VideoToolbox 在客户端进程内的 `FigRegistry`（只扫描 `/System/Library/Video/Plug-Ins`）选型后把 `DecoderID` 指定为 `com.apple.videotoolbox.videodecoder.hevc.vcp` 发往 `VTDecoderXPCService`，导致服务侧已注册的 `XeDecVT` 不会被选中。
- 未预先初始化 Metal 的 CLI 进程首次调用 `VTDecompressionSessionCreate`（约 887-900 ms）会回退软解，因为 `FigRegistryCopyFilteredItemList` 早于 Metal 设备加载注册 `XeDecVT` 之前执行；同一进程从第二次调用起（约 0.4 ms）命中 `XeDecVT`。

## 许可证

`kexts/XeGfxIntelFB/`、`shim/` 和 `build/` 适用 BSD 2-Clause（见 `NOTICE`）。`plugin/` 与 `kexts/XeGfxAccel/` 适用 PolyForm Noncommercial 1.0.0（见 `licenses/PolyForm-Noncommercial-1.0.0.md`）。仓库仅含源码与构建脚本，不附带编译好的 `.kext` 或 Mach-O 二进制文件。

完整版本记录见 [CHANGELOG.md](CHANGELOG.md)。
