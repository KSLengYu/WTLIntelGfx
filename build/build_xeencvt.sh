#!/bin/bash
# Build script for libxeencvt.dylib (Intel Xe VideoToolbox Hardware Encoder plugin).
# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SDK="${SDKROOT:-/Library/Developer/CommandLineTools/SDKs/MacOSX15.4.sdk}"
VK_INC="${VULKAN_HEADERS_INC:-$HOME/src/xe-userland/Vulkan-Headers/include}"
OUT="${1:-$ROOT/out}"
mkdir -p "$OUT"

xcrun clang -arch x86_64 -shared -O2 -Wall -Wextra -Wno-deprecated-declarations \
  -mmacosx-version-min=15.0 -isysroot "$SDK" -I"$VK_INC" -I"$ROOT/plugin/xeencvt" \
  "$ROOT/plugin/xeencvt/xeenc_vk.c" \
  "$ROOT/plugin/xeencvt/xeencvt.c" \
  -o "$OUT/libxeencvt.dylib" \
  -install_name "@loader_path/libxeencvt.dylib" \
  -Wl,-exported_symbol,"_XeEncVT_*" \
  -framework CoreFoundation -framework CoreMedia -framework CoreVideo -framework IOKit -framework IOSurface -framework VideoToolbox

codesign -s - -f "$OUT/libxeencvt.dylib" >/dev/null 2>&1 || true
echo "Built: $OUT/libxeencvt.dylib ($(wc -c < "$OUT/libxeencvt.dylib") bytes)"
