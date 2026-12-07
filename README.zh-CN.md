# WTLIntelGfx

[English](README.md)

基于 [watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)（`137618a`）的分支，面向 Lenovo Legion 5 Pro 2025（Arrow Lake-HX `8086:7D67`、三星 OLED `ATNA60HS01-0` `2560x1600 @ 165 Hz`、macOS `26.7.3` `25G342`，`1920x1200` HiDPI = `3840x2400 -> 2560x1600`）。

实验分支，目前还不能正常日常使用。仅在单台机器上测试，稳定性与 Hybrid 双卡路径仍在验证中。

## 致谢与来源

- `watchthelight`（[watchthelight-labs/WTLIntelGfx](https://github.com/watchthelight-labs/WTLIntelGfx)）：`XeGfx`、`XeGfxIntelFB`、`XeGfxAGDC`、构建脚本以及基础 `xeflip` / `NVMTL` 架构的原作者。
- NullMoth Systems（[nullmoth/nvidia-macos-driver](https://github.com/nullmoth/nvidia-macos-driver)）：`NMXAccel`（`kexts/XeGfxAccel/`、`kexts/XeGfxAGDC/`）与 `NVMTLDriver`（`plugin/`）原作者，使用 PolyForm Noncommercial 1.0.0 协议。
- `samwu07`（[samwu07/xegfx-thinkbook14plus-mtl](https://github.com/samwu07/xegfx-thinkbook14plus-mtl)、[WTLIntelGfx#31](https://github.com/watchthelight-labs/WTLIntelGfx/issues/31)）：ThinkBook 系列社区补丁原作者（`XeGfxIntelFB 0.9.x` `bootvram`、`auxbl`、`wsmark`、`hostsync`、`hostalias`、`framelog`、`surfpin`、`barrier-region`、`renderfix` 日志限频）以及 Issue `#31` 的只读 2D buffer-backed mipmap 替身修复。将 `bootvram` 移植到 `XeGfxIntelFB 0.10`、跳过 OLED 不兼容的 PWM 背光类及 Legion 5 Pro（`8086:7D67`）实机点亮由本分支完成。
- `jxy333967`（[xegfx-thinkbook14plus-mtl#2](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/2)、[jianxunyun@dfeaac8](https://github.com/jxy333967/jianxunyun/commit/dfeaac89c81a)）：`renderfix-plugin.patch`（纹理屏障自读快照刷新及只读 `bytesPerRow` 回退）。
- `zdienos`（[xegfx-thinkbook14plus-mtl#7](https://github.com/samwu07/xegfx-thinkbook14plus-mtl/issues/7)）：三星 OLED eDP DPCD AUX 亮度调光测试记录，用于实现 `auxbl`。

## 本分支改动

- **XeGfxAccel 0.9.13**（`kexts/XeGfxAccel/accel/`）：
  - 用单一常驻内核线程（`nvXeFlipAsyncWorkerMain`）替换 `thread_call` 异步翻页，锁外释放 `IOSurface` / `NVDisplayPipe` 引用，并将 `iopMapSurface()` 收入 `gXfLock` 串行化，默认 `debug.nvaccel_xeflip_async_worker=1`。
  - 16 线程 SWAR 3:2 缩放核（`xeflip_core.h`）加入公共子表达式提取、源行预取和 64 字节栈缓冲 `movntiq` 写回。
  - 将 `XF_SLOT_STRIDE` 扩至 40 MiB（`0x02800000u`）以容纳 `3840x2400` 表面，打通硬件平面缩放异步翻页路径。
- **XeGfxIntelFB 0.10.16**（`kexts/XeGfxIntelFB/`）：
  - 将 `bootvram` 移植到 `0.10`（追加 stolen-memory 显存范围、补齐 `IOFBDependentID`/`IOFBDependentIndex`/EDID `NVRMTiming`），并绕开 PWM 背光匹配，解决 Legion 原生 `0.10` 下 `XeGfxAGDC noidx 1` 与 `WindowServer` `0xe00002be` 失败。
  - 集成 OLED DPCD AUX 调光（`0x340`-`0x357`，`4-500 nits`，`APP0002`）、16:10 HiDPI 模式、指针坐标缩放与 Pipe A ~165 Hz VBL 中断。
- **NVMTLDriver**（`plugin/`、`build/build_plugin.sh`）：
  - 在 `NVMTLEventSync.m` 中改用按提交序调度的跨队列 `submitAhead` 与单在途 `hostCopy` 门控，解决锁屏密码输入卡顿和高速拖窗残影。
  - 为只读 `newBufferWithBytesNoCopy:` 页增加 `_hostRO` 标记，跳过每帧约 1.26-1.69 MB 的重复 `memcpy`。
  - 开启 `-O2` 编译；`xe-live` 改为提交时 CAS 轮询；对 `WindowServer` 关闭 `VK_EXT_mutable_descriptor_type`；描述符路径加入 `__builtin_ctzll` 扫描、64 项 IOSurface 格式缓存及 2048 上限的 `g_set_freelist`。
  - **v0.2**（`plugin/nvmtl_vk.c`）：新增 32 项每命令缓冲描述符集精确缓存 `scache[2][32]`（可通过 `NVMTL_NO_SET_CACHE=1` 关闭）及 `{VkCommandPool, VkCommandBuffer}` 复位复用（可通过 `NVMTL_NO_POOL_RESET=1` 关闭）。
  - **v0.3**（`plugin/NVMTLDevice.m`、`plugin/NVMTLObjects.m`、`plugin/nvmtl_vk.{c,h}`）：将 `nvmtl_vk_probe_accelerator()` 与 `nvmtl_vk_set_accelerator()` 拆开，把白名单与无头校验移到写入 `g_vendor` 之前，避免被拒绝的加速器把进程锁死在错误的 GPU 上；新增 `NVMTL_GPU` 变量（在 `NVMTL_RELEASE` 环境清理中保留）和 `/Library/GPUBundles/nvmtl-dgpu.txt` 按进程分流，使 `WindowServer` 与未列入进程留守核显、白名单进程走 RTX 5070；当 `debug.nvaccel_headless=1` 时核显进程同样触发 `nvmtl_nvencvt_register()`，OpenGL 应用（如 OBS）可在核显硬件 OpenGL（`4.1 Metal - 90.5`）下直接调用 RTX 5070 NVENC。

## 实测数据

测试机：Lenovo Legion 5 Pro 2025（`8086:7D67`，`1920x1200` HiDPI = `3840x2400 -> 2560x1600`，`dl_hz=164.85`，`debug.nvaccel_xeflip_scaler=0`，`async_worker=1`，`threads=16`）：

- **v0.3**（Hybrid 双卡冷启动，`debug.nmxaccel_headless=0`，`debug.nvaccel_headless=1`，RTX 5070 PCIe Gen5 x8）：`bench_mtl` 默认走核显（Intel Arrow Lake Xe-LPG）`ws_quads 215.50 ms`（`iosurface_churn 250.24 ms`），白名单走独显（RTX 5070 Laptop GPU，`NVK GB206-B`）`ws_quads 56.56 ms`（`iosurface_churn 280.50 ms`）；单进程实测 Intel `4.1 Metal - 90.5` OpenGL 与 `org.nvenc.videoencoder.{avc,hevc,av1}`（`NVMTL_NVENCVT=1`，720p H.264 编码 3/3 帧 `status=0`）同时工作，`WindowServer` 全程未重启。
- **v0.2**（`drag_bench` 8 秒运行，取中段 5 秒稳态窗口）：不透明窗口 `161.5 FPS`（`5.009` 秒内 `809` 次翻页，`scale_us=1238`），毛玻璃窗口 `153.5 FPS`（`5.008` 秒内 `769` 次翻页，`scale_us=1213`），`drop=0`，`timeouts=0`。
- `v0.2`（`drag_bench` 3 秒全程墙钟计时，含约 0.5 秒启停开销，后台 `/usr/bin/log` 占用 `72%-79%` CPU）：不透明 `472`（`134.3 FPS`）与 `523`（`142.3 FPS`）次翻页；毛玻璃 `479`（`133.5 FPS`）与 `481`（`135.1 FPS`）次翻页；`drop=0`、`timeouts=0`、`iop_fail=0`。
- `v0.1`（`drag_bench` 3 秒空载对比）：开启 `async_worker=1` 时不透明 `104.5 FPS`（`314` 次翻页）、关闭 `async_worker=0` 时 `82.9 FPS`（`249` 次翻页）；毛玻璃 `88.9 FPS`（`267` 次翻页）。

## 已知限制

- 在 `3840x2400 -> 2560x1600 @ 165 Hz` 下启用 `debug.nvaccel_xeflip_scaler=1` 时，移动窗口会黑屏且字体失真；`drag_bench` 帧率与 `scaler=0` 接近（`93.3`/`89.5` vs `94.9`/`88.9 FPS`），默认保持关闭。
- 仅在 Lenovo Legion 5 Pro 2025（`8086:7D67`，三星 OLED `ATNA60HS01-0`）搭配 `XeGfx 0.0.48` 与 `XeGfxAGDC 0.1.1` 验证。
- 不支持外接显示器（`XeGfxIntelFB` 仅驱动内置 eDP 面板），无 HDMI/DP 音频输出，不支持睡眠唤醒。
- Hybrid 双卡启动依赖 NullMoth `NVRM 3.0` + `NVAccel 3.0`（不装 `NVRMFB`/`NVRMAGDC`）、`RP01`（`/PC00/RP01@60000`，ACPI `/_SB/PC00/RP01@60000`）PCI 上电辅助及 4 条 OpenCore `ACPI -> Patch`（将 `_SB.PGPI.SBRG` 与 `PC00.RP01.{RSTG,PWRG,WAKG}` 模块级 `Store` 改为 `Method`）。
- `NVRM 3.0` 自带 RTD3（`nvrtd3=1` / `nvrtd3res`）在 `AppleACPIPlatform` 上因反斜杠和点号路径返回 `0xe00002c2` 而失效，`NVRM` 挂载后 RTX 5070 会保持上电直至重启；用电池移动办公需切回纯核显启动。
- `XeGfx` 不含 Intel QuickSync VideoToolbox 编码器；硬件编码需双卡模式下走 RTX 5070 NVENC，纯核显模式仅能使用 `x264` 软编。

## 许可证

`kexts/XeGfxIntelFB/`、`shim/` 和 `build/` 适用 BSD 2-Clause（见 `NOTICE`）。`plugin/` 与 `kexts/XeGfxAccel/` 适用 PolyForm Noncommercial 1.0.0（见 `licenses/PolyForm-Noncommercial-1.0.0.md`）。仓库仅含源码与构建脚本，不附带编译好的 `.kext` 或 Mach-O 二进制文件。

完整版本记录见 [CHANGELOG.md](CHANGELOG.md)。
