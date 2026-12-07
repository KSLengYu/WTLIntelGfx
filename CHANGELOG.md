# Changelog

Versions are the kext's `CFBundleVersion`. "Booted" means the version ran on the test laptop (Legion 5 15IAX10, Arrow Lake iGPU `8086:7D67`); "built" means it compiled and has not been run. Prereleases with a binary: v0.0.27, v0.0.35, v0.0.36, v0.0.38, v0.0.45, v0.0.46 and v0.0.47.

## Fork v0.2 — Arrow Lake-HX (`8086:7D67`, 2026-12-06，基于上游 / based on `137618a`)

- **增量核心 / Incremental Focus**：在 `v0.1`（`XeGfxAccel 0.9.13` + `XeGfxIntelFB 0.10.16` + `-O2` `NVMTLDriver`）基础上，针对 `WindowServer` 合成期间的 `nvmtl_snapshot_set_c`、`anv_descriptor_set_write` 与命令缓冲批缓冲分配热点追加优化。

### 改动摘要 / Changes (`plugin/nvmtl_vk.c`)
- **Opt 12A — 32 项每命令缓冲描述符集精确缓存 (`scache[2][32]`) / Per-CB Exact-Match Descriptor Set Cache**：在 `nvmtl_bindtable` 增加 `nvmtl_setcache_entry scache[2][32]`；对 `hi == 0` 且非地址表活跃槽位 `<= 16` 的常见绘制命中后直接复用既有 `VkDescriptorSet` 并通过 `nvmtl_address_snapshot` 更新同页动态 UBO 偏移，保持 `t->last` / `t->dirty` / `t->chg` 状态机不变（`NVMTL_NO_SET_CACHE=1` 可关闭）。
- **Opt 12B — 热 `(VkCommandPool, VkCommandBuffer)` 复位复用 / Warm Pool+CB Reuse via `vkResetCommandPool`**：`DEVICE_FNS` 引入 `vkResetCommandPool`，`g_keep_pool` 改为 `nvmtl_kept_pool` 成对保留 `{pool, cb}`，`nvmtl_cmd_retire` 跳过 `pvkFreeCommandBuffers`，`nvmtl_vk_cmd_begin` 通过 `pvkResetCommandPool(g_dev, pool, 0)` 直接复用（`NVMTL_NO_POOL_RESET=1` 可关闭）。
- **构建检查 / Build Hygiene**：`nvmtl_vk.c` 编译 **0 新增警告**，`codesign -v` 验证通过。

### 实测与性能数据 / Measured Verification & Telemetry (2026-12-06)
- **完整 3 秒进程窗连续验收实测（`drag_bench 3`，`3.515s–3.676s` 全时窗，含约 0.5s 进程启停时间；测试期间后台 `/usr/bin/log` 占用 72%–79% CPU） / Full-Process 3s `drag_bench` Acceptance Runs (incl. ~0.5s process startup/teardown)**：
  - **`opaque 3s`**：第 1 轮 **`472` 次翻页**（全时窗 `3.515s` 折算 **`134.3 FPS`**，主循环 `move_fps=162.47`、`dl_hz=164.46`）；第 2 轮 **`523` 次翻页**（全时窗 `3.676s` 折算 **`142.3 FPS`**，主循环 `move_fps=162.65`、`dl_hz=164.65`）。
  - **`blur 3s` (`NSVisualEffectView`)**：第 1 轮 **`479` 次翻页**（全时窗 `3.587s` 折算 **`133.5 FPS`**）；第 2 轮 **`481` 次翻页**（全时窗 `3.560s` 折算 **`135.1 FPS`**）。
- **拖动中段 5 秒稳态窗口实测（`drag_bench 8` 截取 `1.5s–6.5s` 中段，剔除进程启停低速段，`dl_hz=164.85`，`scaler=0`、`async_worker=1`、`threads=16`） / 5s Steady-State Mid-Drag Benchmark (middle `1.5s–6.5s`, excluding startup/teardown)**：
  - **不透明窗口拖窗 (`opaque`)**：**`161.5 FPS`**（`809` 次翻页 / `5.009s`，占 165 Hz 面板刷新率 **98.0%**，`scale_us=1238`）。
  - **毛玻璃半透明拖窗 (`blur`)**：**`153.5 FPS`**（`769` 次翻页 / `5.008s`，占 165 Hz 面板刷新率 **93.1%**，`scale_us=1213`）。
- **零丢帧与零超时 / Zero Drops & Timeouts**：以上全部轮次均保持 **`drop=0`**、**`timeouts=0`**、**`iop_fail=0`**。
- **离屏 Metal 回归测试 (`bench_mtl`, CPU 空闲 < 2%) / Offscreen `bench_mtl` Sanity Check**：
  - `iosurface_churn` (`200 x 1024x1024`)：`303.28 ms` / `287.52 ms`（基线 `299.85 / 291.14 ms`）；`ws_quads` (`120 x 32 quads`)：`218.54 ms` / `218.39 ms`（`1821.2 / 1819.9 us/frame`，受全屏 GPU 填充与 `waitUntilCompleted` 同步支配，无退化）。

---

## Fork v0.1 — Arrow Lake-HX (`8086:7D67`, 2026-12-06，基于上游 / based on `137618a`)

- **版本与默认配置 / Components & Defaults**：`XeGfxAccel 0.9.13`（`debug.nvaccel_xeflip_scaler=0`、`debug.nvaccel_xeflip_async_worker=1`、`debug.nvaccel_xeflip_threads=16`）+ `XeGfxIntelFB 0.10.16` + `NVMTLDriver`（`-O2` 编译），运行于上游 `XeGfx 0.0.48` 与 `XeGfxAGDC 0.1.1` 之上。
- **测试平台 / Test Hardware**：Lenovo Legion 5 Pro 2025（Core Ultra 7 255HX，Arrow Lake-HX iGPU `8086:7D67`）、三星 OLED `ATNA60HS01-0` `2560×1600 @ 165 Hz`（系统运行 `1920×1200` HiDPI = 渲染 `3840×2400` 缩放至 `2560×1600`）、macOS `26.7.3`（`25G342`）。

### 改动摘要 / Changes
- **`XeGfxAccel 0.9.13`**（`kexts/XeGfxAccel/accel/`）：单一常驻异步翻页内核线程（`nvXeFlipAsyncWorkerMain`，完整 `retain`/`release` 与 `gXfLock` 串行化 `iopMapSurface`）；SWAR 3:2 缩放核提取共用子表达式 + 预取 + 64B 顺序 `movntiq` 写回（默认 16 线程）；GGTT 槽位扩至 `40 MiB`（`0x02800000u`）与硬件缩放异步路径就绪（默认保持 `scaler=0`）。
- **`XeGfxIntelFB 0.10.16`**（`kexts/XeGfxIntelFB/`）：面向 Legion `8086:7D67` 将 `samwu07` 的 ThinkBook `bootvram` 思路移植至 `0.10` 并适配去 PWM 的三星 OLED 桌面点亮（解决 `XeGfxAGDC noidx 1` / `WindowServer 0xe00002be`），同时包含 OLED eDP DPCD AUX nits 调光（`4–500 nits`、`XeGfxBacklight` on `APP0002`）、16:10 HiDPI 缩放模式/指针坐标同步与 Pipe A VBL 中断。
- **`NVMTLDriver`**（`plugin/`、`build/build_plugin.sh`）：跨队列严格提交顺序 + 单在途 `hostCopy`（`NVMTLEventSync.m`）；`_hostRO` 跳过只读缓冲 `memcpy`；`xe-live` 降频轮询；`__builtin_ctzll` 位扫描与紧凑栈索引；IOSurface 静态格式缓存；为 `WindowServer` 禁用 `g_mutable` 与新增 `g_set_freelist`（2048 集复用池）；`-O2` 编译（保留 `watchthelight` / `NullMoth` / `samwu07` / `jxy333967` 上游与社区补丁基础）。

### 实测与性能数据 / Measured Verification & Telemetry (2026-12-06)
- **视觉问题修复验证 / Visual Fixes**：锁屏界面输入密码圆点卡顿/丢失、高速拖拽窗口切片残影均已在真机完全解决（Lock Screen password input lag and fast window-drag slicing/ghosting both verified resolved）。
- **异步翻页实测（3 秒 `drag_bench`，`1920×1200` HiDPI 空载桌面，`scaler=0`） / Async Flip Drag Benchmark**：
  - **不透明窗口拖窗 (`opaque 3s`, `async_worker=1`)**：实际屏幕翻页 **`104.5 FPS`**（3.004 秒内完成 `flips=314`、`async_flips=314`、`validate=314`、`perform=314`、`surf_waits=314`，应用端 `move_fps=159.80`、`dl_hz=164.46`）。
  - **毛玻璃半透明拖窗 (`blur 3s`, `NSVisualEffectView`, `async_worker=1`)**：实际屏幕翻页 **`88.9 FPS`**（3.002 秒内 `flips=267`、`async_flips=267`、`move_fps=162.88`）。
- **`async_worker` 开关 A/B 对比 (`opaque 3s`) / `async_worker` A/B Delta**：
  - **`+26%` 翻页帧率提升**：`async_worker=0`（同步）为 `249` 次翻页（**`82.9 FPS`**，`scale_us=1545`）→ `async_worker=1`（异步）为 `314` 次翻页（**`104.5 FPS`**）。
- **稳定性与零丢帧 / Drop & Timeout Counters**：
  - 全部拖窗基准实测 **`drop=0`**、**`timeouts=0`**、**`iop_fail=0`**（日常解锁累计 `125,882` 次异步翻页下同样保持 `async_drop=0`、`iop_fail=0`）。
- **硬件平面缩放（`debug.nvaccel_xeflip_scaler=1`）A/B 对比 / HW Plane Scaler A/B**：
  - **与 CPU 16 线程缩放帧率无差异 / No FPS difference**：`scaler=1` 下 `opaque 3s` 为 `280` 次翻页（**`93.3 FPS`**，`copied=0`，`flip_us=3 us`）、`blur 3s` 为 `269` 次翻页（**`89.5 FPS`**）；同条件下 `scaler=0` 为 `285` 次（**`94.9 FPS`**）/ `267` 次（**`88.9 FPS`**）。因 `scaler=1` 在 `3840×2400 -> 2560×1600 @ 165 Hz` 下移动窗口会引发黑屏且字体失真，故保持 `debug.nvaccel_xeflip_scaler=0` 为默认安全值。
- **`WindowServer` CPU 采样分析 / CPU Sample**：
  - 启用 `g_mutable=0`（仅 `WindowServer`）+ `g_set_freelist` 后，锁屏空载 `WindowServer` 2 秒采样中的 `anv_AllocateDescriptorSets`、`_platform_bzero` 与 `anv_descriptor_set_write.cold.1` 均降至 `0` 次采样（锁屏 CPU `28.1% -> 8.4%`）；高负载拖拽期间 `WindowServer` 仍占用约 `66.9%` CPU，后续瓶颈集中在每 Draw 描述符集写入与批缓冲分配。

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
