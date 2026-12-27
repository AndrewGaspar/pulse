#!/bin/bash
# Makes a Quiver mod package from the NovaFix build.
#   novafix/build.sh && quiver/package.sh [OUTDIR]
# then: quiver mods steam:292120 install OUTDIR
# LIVE=no: for a Quiver that can't change a running Steam game's settings yet, so
# that no option claims it can.
# DLAA=folder: adds DLAA and stereo 3D from the output folder of dxvk/build.sh,
# made with DLSS_SDK. That package holds NVIDIA's library: it is for your own
# installation and not for redistribution. Without DLAA=, neither is offered.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/.work/package}
dll=${DLL:-$here/../novafix/.work/build/d3d9.dll}
[ -f "$dll" ] || { echo "no $dll: run novafix/build.sh first" >&2; exit 1; }
bin=$out/files/white_data/prog/win/bin
mkdir -p "$bin"
# Left by a version from before pulse.ini
rm -f -- "$bin/NovaFix.ini"
cp "$dll" "$here/pulse.ini" "$bin/"
# The launcher's own settings, with "Do not show this window again" ticked
cp "$here/setup.xml" "$out/files/"
cp "$here/quiver-mod.toml" "$here/quiver-options.toml" "$out/"
dlaa_files="dxvk.dll dxvk.conf pulse-dlss.exe nvngx_dlss.dll"
for f in $dlaa_files; do rm -f -- "$bin/$f"; done
if [ -n "${DLAA:-}" ]; then
  for f in $dlaa_files; do
    [ -f "$DLAA/$f" ] || { echo "no $DLAA/$f: run dxvk/build.sh with DLSS_SDK set" >&2; exit 1; }
  done
  if grep -qi pulseTest "$DLAA/dxvk.conf"; then
    echo "$DLAA/dxvk.conf has test settings in it" >&2; exit 1
  fi
  for f in $dlaa_files; do cp "$DLAA/$f" "$bin/"; done
  echo "This package holds NVIDIA's nvngx_dlss.dll: for your own installation only." >&2
  echo "Don't redistribute it, and don't commit it." >&2
else
  sed -i '/value = "DLAA"/d; /^help = "DLAA /d' "$out/quiver-options.toml"
  # The 3D page and its options, each block up to the next header
  awk '/^\[\[page\]\]/ { held = $0; getline; drop = /^id = "stereo"/; if (!drop) print held }
       /^\[option\./ { drop = /^\[option\."Stereo\./ }
       !drop' "$out/quiver-options.toml" > "$out/options.tmp"
  mv "$out/options.tmp" "$out/quiver-options.toml"
  sed -i 's/HDR output, DLAA on NVIDIA RTX cards, stereo 3D (experimental), and/HDR output and/' "$out/quiver-mod.toml"
fi
if [ "${LIVE:-yes}" = no ]; then
  sed -i 's/^apply = "live"/apply = "restart"/' "$out/quiver-options.toml"
fi
echo "$out"
