# WTLIntelGfx

[English](README.md)

基于 [watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)（`137618a`）的分支，面向 Lenovo Legion 5 Pro 2025 的 Arrow Lake-HX 核显（`8086:7D67`）+ RTX 5070 Laptop 独显（`10de:2D58`）混合模式（内屏三星 OLED `ATNA60HS01-0` `2560x1600 @ 165 Hz` 运行 `1920x1200` HiDPI，外屏 DisplayPort `2560x1440 @ 200 Hz`，macOS `26.7.3` `25G342`）。

仅在单台机器上实测，仓库只含源码与脚本。

## 致谢与来源

- `watchthelight`（[watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)、[watchthelight-labs/WTLHybridGfx](https://github.com/watchthelight-labs/WTLHybridGfx)）：`XeGfx`、`XeGfxIntelFB`、`XeGfxAGDC`、`LegionHybrid`、构建脚本以及基础 `xeflip` / `NVMTL` 架构的原作者。
- NullMoth Systems（[nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver)）：`NMXAccel`（`kexts/XeGfxAccel/`、`kexts/XeGfxAGDC/`）与 `NVMTLDriver`（`plugin/`）原作者，使用 PolyForm Noncommercial 1.0.0 协议。
- `samwu07`（[samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl)、[WTLIntelGfx#31](https://github.com/watchthelight-labs/WTLIntelGfx/issues/31)）：ThinkBook 系列社区补丁原作者（`XeGfxIntelFB 0.9.x` `bootvram`、`auxbl`、`wsmark`、`hostsync`、`hostalias`、`framelog`、`surfpin`、`barrier-region`、`renderfix` 日志限频）以及 Issue `#31` 的只读 2D buffer-backed mipmap 替身修复。将 `bootvram` 移植到 `XeGfxIntelFB 0.10`、跳过 OLED 不兼容的 PWM 背光类及 Legion 5 Pro（`8086:7D67`）实机点亮由本分支完成。
- `jxy333967`（[xegfx-thinkbook14plus-mtl#2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2)、[jianxunyun@dfeaac8](https://github.com/jxy333967/jianxunyun/commit/dfeaac89c81a)）：`renderfix-plugin.patch`（纹理屏障自读快照刷新及只读 `bytesPerRow` 回退）。
- `zdienos`（[xegfx-thinkbook14plus-mtl#7](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/7)）：三星 OLED eDP DPCD AUX 亮度调光测试记录，用于实现 `auxbl`。

## 本分支改动

- **XeGfxAccel 0.9.18**（`kexts/XeGfxAccel/accel/`）：
  - 用单一常驻内核线程（`nvXeFlipAsyncWorkerMain`）替换 `thread_call` 异步翻页，锁外释放 `IOSurface` / `NVDisplayPipe` 引用，并将 `iopMapSurface()` 收入 `gXfLock` 串行化，默认 `debug.nvaccel_xeflip_async_worker=1`。
  - 16 线程 SWAR 3:2 缩放核（`xeflip_core.h`）加入公共子表达式提取、源行预取、64 字节栈缓冲 `movntiq` 写回及 10-bit `L10R` 解包收窄处理。
  - 将 `XF_SLOT_STRIDE` 扩至 40 MiB（`0x02800000u`），`gSurfGpuWaitMs` 提高到 300 ms，补齐扫描输出表面跟踪（`debug.xegfx_scanout_sids`）与睡眠/卸载 `nvXeFlipShutdown`，并将 `MetalPluginName` 指向独立 `XeMTLDriver`（`XeMTLDevice`）。
- **XeGfxIntelFB 0.10.20** 与 **XeGfxAGDC 0.1.2**（`kexts/XeGfxIntelFB/`、`kexts/XeGfxAGDC/`）：
  - 将 `bootvram` 移植到 `0.10`（追加 stolen-memory 显存范围、补齐 `IOFBDependentID`/`IOFBDependentIndex`/EDID `NVRMTiming`），并绕开 PWM 背光匹配，解决 Legion 原生 `0.10` 下 `XeGfxAGDC noidx 1` 与 `WindowServer` `0xe00002be` 失败。
  - 集成 OLED DPCD AUX 调光（`0x340`-`0x357`，`4-500 nits`，`APP0002`）与 0 nits 熄屏控制（`debug.xeintelfb_blank`）、16:10 HiDPI 模式、HiDPI 硬件光标缩放（`debug.xeintelfb_cursor_scale`）、10-bpc AGDC 上报与 Pipe A ~165 Hz VBL 中断。
- **NVMTLDriver 与 XeMTLDriver**（`plugin/`、`build/build_plugin.sh`、`tools/hybrid/`）：
  - 在 `NVMTLEventSync.m` 中改用按提交序调度的跨队列 `submitAhead` 与单在途 `hostCopy` 门控，并将核显 `'XGDR'` 表面完成标记路由至 `NMXAccel`。
  - 为只读 `newBufferWithBytesNoCopy:` 页增加 `_hostRO` 标记跳过重复 `memcpy`，补齐 256 字节对齐的 buffer-backed 纹理行重排视图以及 `RGBA16F` / `A8Unorm` 计算重排替身。
  - `xe-live` 改为提交时 CAS 轮询；对 `WindowServer` 关闭 `VK_EXT_mutable_descriptor_type`；描述符路径加入 `__builtin_ctzll` 扫描、64 项 IOSurface 格式缓存及 2048 上限的 `g_set_freelist`。
  - **v0.2**（`plugin/nvmtl_vk.c`）：新增 32 项每命令缓冲描述符集精确缓存 `scache[2][32]`（`NVMTL_NO_SET_CACHE=1` 关闭）及 `{VkCommandPool, VkCommandBuffer}` 复位复用（`NVMTL_NO_POOL_RESET=1` 关闭）。
  - **v0.3**（`plugin/NVMTLDevice.m`、`plugin/NVMTLObjects.m`、`plugin/nvmtl_vk.{c,h}`）：拆分 `nvmtl_vk_probe_accelerator()` 与 `nvmtl_vk_set_accelerator()`，增加 `NVMTL_GPU` 与 `/Library/GPUBundles/nvmtl-dgpu.txt` 按进程分流及核显进程跨卡调用 `NVDEC`/`NVENC`。
  - **v0.4**（`plugin/XeMTLPrefix.h`、`plugin/NVMTLDevice.m`、`plugin/NVMTLObjects.m`、`plugin/nvmtl_vk.c`、`tools/hybrid/`）：拆出完全隔离的 `XeMTLDriver`（`0x8086`）与 `NVMTLDriver`（`0x10de`）双 Bundle（`67` 个 `XeMTL*` 类零冲突），支持 `WindowServer` 双屏双卡同时零拷贝合成；全进程启用 `VK_EXT_attachment_feedback_loop_layout` 并保留特化克隆管线 AIR 反射，解决 macOS 26 `RenderBox` 双颜色附件分层毛玻璃图标透明破洞；双屏在线时向第三方应用与 OpenGL 程序同时暴露双卡（核显 `isLowPower=YES`、独显 `NO`），解决 `AppleMetalOpenGLRenderer` `gldChoosePixelFormat +767` 空指针崩溃（如 OBS），同时将 `/System` 与 `/usr/libexec` 后台进程留在核显并补齐沙盒 IOKit 回退；新增 `autostart-boot.sh` 与 `shutdown-quiesce.sh`。

## 实测数据

测试机：Lenovo Legion 5 Pro 2025（`8086:7D67`，`1920x1200` HiDPI = `3840x2400 -> 2560x1600`，`dl_hz=164.85`，`debug.nvaccel_xeflip_scaler=0`，`async_worker=1`，`threads=16`）：

- **v0.4**（双屏混合零拷贝冷启动，内屏 `1920x1200 @ 165 Hz` HiDPI 核显 `xeflip` `copied=0` `flip_us=2 us` + 外屏 `LG ULTRAGEAR 2560x1440 @ 200 Hz` 独显 `iop_flip`，`-O1` release 编译）：`bench_mtl` 核显 `ws_quads 210-220 ms`、RTX 5070 `ws_quads 55.66 ms`；6 个 Tahoe 分层图标相对 Apple M1 Pro 42/42 采样点像素差在 `+-1/255` 内（10/10 系统应用中心 `1024/1024` 像素 `alpha >= 245`）；OBS 33.0.3 从访达直接启动运行在 RTX 5070 OpenGL（`4.1 Metal - 90.5`，`virtualScreens=3`）并加载 `NVENC` H.264/HEVC，同时 20+ 个 `/System` 后台进程保持在核显 `NMXAccel`；连续 5 次 `shutdown -r now` 关机耗时分别为 `9.26 s`、`2.63 s`、`10.30 s`、`12.09 s`、`13.61 s`（`44.14-55.37 s` 内恢复 SSH，`shutdownStall +0`，`0` 次 panic）。
- **v0.3**（Hybrid 双卡冷启动，`debug.nmxaccel_headless=0`，`debug.nvaccel_headless=1`，RTX 5070 PCIe Gen5 x8）：`bench_mtl` 默认走核显（Intel Arrow Lake Xe-LPG）`ws_quads 215.50 ms`（`iosurface_churn 250.24 ms`），白名单走独显（RTX 5070 Laptop GPU，`NVK GB206-B`）`ws_quads 56.56 ms`（`iosurface_churn 280.50 ms`）；单进程实测 Intel `4.1 Metal - 90.5` OpenGL 与 `org.nvenc.videoencoder.{avc,hevc,av1}`（`NVMTL_NVENCVT=1`，720p H.264 编码 3/3 帧 `status=0`）同时工作，`WindowServer` 全程未重启。
- **v0.2**（`drag_bench` 8 秒运行，取中段 5 秒稳态窗口）：不透明窗口 `161.5 FPS`（`5.009` 秒内 `809` 次翻页，`scale_us=1238`），毛玻璃窗口 `153.5 FPS`（`5.008` 秒内 `769` 次翻页，`scale_us=1213`），`drop=0`，`timeouts=0`。
- `v0.2`（`drag_bench` 3 秒全程墙钟计时，含约 0.5 秒启停开销，后台 `/usr/bin/log` 占用 `72%-79%` CPU）：不透明 `472`（`134.3 FPS`）与 `523`（`142.3 FPS`）次翻页；毛玻璃 `479`（`133.5 FPS`）与 `481`（`135.1 FPS`）次翻页；`drop=0`、`timeouts=0`、`iop_fail=0`。
- `v0.1`（`drag_bench` 3 秒空载对比）：开启 `async_worker=1` 时不透明 `104.5 FPS`（`314` 次翻页）、关闭 `async_worker=0` 时 `82.9 FPS`（`249` 次翻页）；毛玻璃 `88.9 FPS`（`267` 次翻页）。

## 已知限制

- 在 `3840x2400 -> 2560x1600 @ 165 Hz` 下启用 `debug.nvaccel_xeflip_scaler=1` 时，移动窗口会黑屏且字体失真；`drag_bench` 帧率与 `scaler=0` 接近（`93.3`/`89.5` vs `94.9`/`88.9 FPS`），默认保持关闭。
- 仅在 Lenovo Legion 5 Pro 2025（`8086:7D67`，三星 OLED `ATNA60HS01-0`）搭配 `XeGfx 0.0.48` 与 `XeGfxAGDC 0.1.1` 验证。
- `XeGfxIntelFB` 仅驱动内置 eDP 面板；外接显示器需插在 RTX 5070 接口上，依赖 `NVRM 3.0`（含 `_nvDPLibSetAdaptiveSync` `0x403a84: 0x41 -> 0xc3` 单字节空虚表保护）、`NVRMFB 3.0`（含 `headOff`/`wake` VBlank 定时器注销跳板）与 `NVRMAGDC 0.1`。
- 不插外屏冷启动进桌面后（`debug.nvaccel_headless=1`）再热插外屏尚不会自动接管，需插着外屏开机或在置位 `debug.nvaccel_iop_flip=1` 后重启一次 `WindowServer`。
- RTX 5070 的 DP/HDMI 音频（`10de:22eb` 在 `VoodooHDA` 之后热插拔枚举）未绑声卡，系统睡眠唤醒未开（`pmset sleep 0`），10-bit / HDR / VRR（`nvfb10bit`、`nvfbhdr`、`nvfbvrr`）保持关闭。
- Legion 5 Pro 2025 的双卡 PCIe 热插拔依赖 `LegionHybrid 0.2.3`（`RP01` `/PC00/RP01@60000`，`legionhybrid=arm`）及 4 条 OpenCore `ACPI -> Patch`（将 `_SB.PGPI.SBRG` 与 `PC00.RP01.{RSTG,PWRG,WAKG}` 模块级 `Store` 改为 `Method`）。
- `NVRM 3.0` 自带 RTD3（`nvrtd3=1` / `nvrtd3res`）在 `AppleACPIPlatform` 上因反斜杠/点号路径返回 `0xe00002c2` 且未先清 `RP01` `LDIS` 而保持关闭，`legion-dgpu on` 拉起后 RTX 5070 在本次开机期间保持上电；纯电池外出可执行 `sudo legion-dgpu auto-off` 下次开机走 0W 纯核显。
- `XeGfx` 不含 Intel QuickSync VideoToolbox 编码器；硬件编码需双卡模式下走 RTX 5070 NVENC，纯核显模式仅能使用 `x264` 软编。

## 许可证

`kexts/XeGfxIntelFB/`、`shim/` 和 `build/` 适用 BSD 2-Clause（见 `NOTICE`）。`plugin/` 与 `kexts/XeGfxAccel/` 适用 PolyForm Noncommercial 1.0.0（见 `licenses/PolyForm-Noncommercial-1.0.0.md`）。仓库仅含源码与构建脚本，不附带编译好的 `.kext` 或 Mach-O 二进制文件。

完整版本记录见 [CHANGELOG.md](CHANGELOG.md)。
