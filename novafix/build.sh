#!/bin/bash
# Builds NovaFix (GPL-3.0, https://github.com/Kartin8/FF13NovaFix) with our patches, on Linux,
# using the system clang and mingw-w64. Output: $OUT/d3d9.dll
# usage: build.sh [work dir]
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${1:-$here/.work}; src=$work/src; tc=$work/toolchain; OUT=$work/build
commit=62a4430
mkdir -p "$tc"
for x in clang clang++; do
  printf '#!/bin/sh\nexec /usr/bin/%s --target=i686-w64-mingw32 "$@" -Wno-error\n' "$x" > "$tc/i686-w64-mingw32-$x"
done
printf '#!/bin/sh\nexec /usr/bin/i686-w64-mingw32-windres "$@"\n' > "$tc/i686-w64-mingw32-windres"
chmod +x "$tc"/*; ln -sf /usr/bin/clang++ "$tc/clang++"
if [ ! -d "$src" ]; then
  git clone -q https://github.com/Kartin8/FF13NovaFix "$src"
  git -C "$src" checkout -q "$commit"
  git -C "$src" apply "$here"/patches/*.patch
fi
export PATH=$tc:$PATH
cmake --preset llvm-mingw-x86 -S "$src" -B "$OUT" \
  -DCMAKE_CXX_STANDARD_LIBRARIES="-lkernel32 -luser32 -lgdi32 -lwinspool -lshell32 -lole32 -loleaut32 -luuid -lcomdlg32 -ladvapi32 -lstdc++ -lpthread" >/dev/null
ninja -C "$OUT" -j "$(( $(nproc) * 2 / 3 ))"
ls -la "$OUT/d3d9.dll"
