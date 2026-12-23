#!/bin/sh
# Builds the 32-bit d3d9.dll (named dxvk.dll) for NovaFix's local DXVK slot.
#   ./build.sh OUTDIR
# Needs git, meson, ninja, glslang and MinGW-w64 GCC for i686.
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
