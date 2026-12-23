#!/bin/sh
# Builds the 32-bit d3d9.dll (named dxvk.dll) for NovaFix's local DXVK slot, and the 64-bit DLSS helper.
#   ./build.sh OUTDIR
# Needs git, meson, ninja, glslang, MinGW-w64 GCC for i686 and x86_64, and:
#   DLSS_SDK  a checkout of NVIDIA's DLSS SDK (https://github.com/NVIDIA/DLSS), for its headers and
#             nvngx_dlss.dll, which is copied to OUTDIR. Without it there is no DLAA.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build.sh OUTDIR}
work=${WORK:-$here/.work}
dxvk_commit=167f9de161a4f1b71a5e53f6202ac3d241952ae1  # the DXVK in GE-Proton11-19
mkdir -p "$out" "$work"

if [ ! -f "$work/dxvk/.patched" ]; then
  [ -d "$work/dxvk" ] || git clone https://github.com/doitsujin/dxvk "$work/dxvk"
  git -C "$work/dxvk" reset -q --hard "$dxvk_commit"
  git -C "$work/dxvk" submodule update --init --recursive --force
  for p in "$here"/patches-dxvk/*.patch; do git -C "$work/dxvk" apply --index "$p"; done
  for p in "$here"/patches-dxbc-spirv/*.patch; do git -C "$work/dxvk/subprojects/dxbc-spirv" apply "$p"; done
  touch "$work/dxvk/.patched"
fi
[ -d "$work/build32" ] || (cd "$work/dxvk" && meson setup --cross-file build-win32.txt --buildtype release --strip \
  -Denable_d3d11=false -Denable_d3d10=false -Denable_d3d8=false -Denable_dxgi=false "$work/build32")
ninja -C "$work/build32"
cp "$work/build32/src/d3d9/d3d9.dll" "$out/dxvk.dll"
[ -f "$out/dxvk.conf" ] || echo "d3d9.pulse = True" > "$out/dxvk.conf"

if [ -z "${DLSS_SDK:-}" ]; then
  echo "DLSS_SDK is not set: no helper built, the game keeps its own anti-aliasing"
  exit
fi
x86_64-w64-mingw32-g++ -std=c++20 -O2 -Wall -Wno-unknown-pragmas -static -s -municode -mwindows \
  "$here/dlss/helper.cpp" -o "$out/pulse-dlss.exe" \
  -I"$work/dxvk/src/d3d9" -I"$work/dxvk/include/vulkan/include" -I"$DLSS_SDK/include" -ld3d12 -ldxgi
cp "$DLSS_SDK/lib/Windows_x86_64/rel/nvngx_dlss.dll" "$out/"
echo "nvngx_dlss.dll is NVIDIA's: keep it for your own installation, don't redistribute it or commit it"
