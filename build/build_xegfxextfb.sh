#!/bin/bash
# build_xegfxextfb.sh: builds XeGfxExtFB.kext (Pipe B/C external DP IOFramebuffer)
# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: BSD-2-Clause
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
SDK=${SDKROOT:-/Library/Developer/CommandLineTools/SDKs/MacOSX15.4.sdk}
OUT=${OUTROOT:-$HOME/src/XeGfx-build/kexts}/XeGfxExtFB
K="$SDK/System/Library/Frameworks/Kernel.framework/Headers"
[ -d "$K" ] || { echo "STOP: no Kernel.framework headers in $SDK"; exit 1; }
SRC="$REPO/kexts/XeGfxExtFB"
rm -rf "$OUT/XeGfxExtFB.kext"; mkdir -p "$OUT/XeGfxExtFB.kext/Contents/MacOS"
FLAGS=(-arch x86_64 -mmacosx-version-min=15.0 -fapple-kext -mkernel -nostdinc -isysroot "$SDK"
       -I"$K" -I"$SRC" -I"$REPO/shim/include" -I"$REPO/kexts/XeGfxAccel"
       -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
       -std=c++17 -fno-rtti -fno-exceptions -fno-builtin -fno-common -O2 -Wall -Werror -Wno-unused-parameter -g0
       -Wno-deprecated-declarations -Wno-inconsistent-missing-override -Wno-overloaded-virtual -Wno-unused-function -Wno-sign-conversion)
xcrun clang++ "${FLAGS[@]}" -c "$SRC/extfb.cpp" -o "$OUT/extfb.o"
xcrun clang++ -arch x86_64 -mmacosx-version-min=15.0 -fapple-kext -nostdlib -Xlinker -kext -lkmodc++ -lkmod -lcc_kext \
  "$OUT/extfb.o" -o "$OUT/XeGfxExtFB.kext/Contents/MacOS/XeGfxExtFB"
cp "$SRC/Info.plist" "$OUT/XeGfxExtFB.kext/Contents/Info.plist"
codesign -s - -f "$OUT/XeGfxExtFB.kext" >/dev/null 2>&1 || true
chmod +x "$OUT/XeGfxExtFB.kext/Contents/MacOS/XeGfxExtFB"
echo "XeGfxExtFB $(shasum -a 256 "$OUT/XeGfxExtFB.kext/Contents/MacOS/XeGfxExtFB" | cut -c1-12) $(stat -f %z "$OUT/XeGfxExtFB.kext/Contents/MacOS/XeGfxExtFB") B -> $OUT/XeGfxExtFB.kext"
