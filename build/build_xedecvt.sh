#!/bin/bash
# Build script for libxedecvt.dylib (Intel Xe VideoToolbox Hardware Decoder plugin).
# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${SDKROOT:-/Library/Developer/CommandLineTools/SDKs/MacOSX15.4.sdk}"
VK_INC="${VULKAN_HEADERS_INC:-$HOME/src/xe-userland/Vulkan-Headers/include}"
OUT="${1:-$ROOT/out}"
mkdir -p "$OUT"

xcrun clang -arch x86_64 -shared -O2 -Wall -Wextra -Wno-deprecated-declarations \
  -mmacosx-version-min=15.0 -isysroot "$SDK" -I"$VK_INC" -I"$ROOT/plugin/xedecvt" \
  "$ROOT/plugin/xedecvt/xedec_bs_h26x.c" \
  "$ROOT/plugin/xedecvt/xedec_bs_vpx_av1.c" \
  "$ROOT/plugin/xedecvt/xedec_vk.c" \
  "$ROOT/plugin/xedecvt/xedecvt.c" \
  -o "$OUT/libxedecvt.dylib" \
  -install_name "@loader_path/libxedecvt.dylib" \
  -Wl,-exported_symbol,"_XeDecVT_*" \
  -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework IOKit -framework VideoToolbox

codesign -s - -f "$OUT/libxedecvt.dylib" >/dev/null 2>&1 || true
echo "Built: $OUT/libxedecvt.dylib ($(wc -c < "$OUT/libxedecvt.dylib") bytes)"
