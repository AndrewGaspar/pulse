#!/bin/sh
# Builds the test: patched 32-bit DXVK, the 32-bit program and the 64-bit helper.
#   ./build.sh OUTDIR
# Needs git, meson, ninja, glslang, MinGW-w64 GCC for i686 and x86_64, and:
#   NGX_INCLUDE     NVIDIA DLSS SDK "include" directory (https://github.com/NVIDIA/DLSS)
#   VULKAN_INCLUDE  Vulkan headers "include" directory (default: the ones in the DXVK checkout)
# NVIDIA's DLLs are not built or copied: put nvngx_dlss.dll and nvngx_dlssg.dll from the same
# SDK beside the programs yourself.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: build.sh OUTDIR}
: "${NGX_INCLUDE:?set NGX_INCLUDE to the DLSS SDK include directory}"
work=${WORK:-$here/.work}
dxvk_commit=f863776806824486d709fee16ea619c03e22def4  # the DXVK in GE-Proton11-12
mkdir -p "$out" "$work"

if [ ! -d "$work/dxvk" ]; then
  git clone https://github.com/doitsujin/dxvk "$work/dxvk"
  git -C "$work/dxvk" checkout "$dxvk_commit"
  git -C "$work/dxvk" submodule update --init --recursive
  git -C "$work/dxvk" apply "$here/dxvk/0001-d3d9-shared-images-and-fences.patch"
fi
[ -d "$work/build32" ] || (cd "$work/dxvk" && meson setup --cross-file build-win32.txt --buildtype release --strip \
  -Denable_d3d11=false -Denable_d3d10=false -Denable_d3d8=false -Denable_dxgi=false "$work/build32")
ninja -C "$work/build32"
cp "$work/build32/src/d3d9/d3d9.dll" "$out/d3d9.dll"

vk=${VULKAN_INCLUDE:-$work/dxvk/include/vulkan/include}
flags="-std=c++20 -O2 -Wall -Wno-unknown-pragmas -static"
i686-w64-mingw32-g++ $flags -msse2 -mfpmath=sse "$here/app32/app.cpp" -o "$out/app32.exe" \
  -I"$work/dxvk/src/d3d9" -ld3dcompiler_47 -lgdi32 -lwinmm
x86_64-w64-mingw32-g++ $flags -municode "$here/helper64/helper.cpp" -o "$out/helper64.exe" \
  -I"$NGX_INCLUDE" -I"$vk" -lwinmm -ld3d12 -ldxgi -ld3dcompiler_47
