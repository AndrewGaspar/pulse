#!/bin/bash
# Makes a Quiver mod package from the NovaFix build.
#   novafix/build.sh && quiver/package.sh [OUTDIR]
# then: quiver mods steam:292120 install OUTDIR
# LIVE=no: for a Quiver that can't change a running Steam game's settings yet, so
# that no option claims it can.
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
if [ "${LIVE:-yes}" = no ]; then
  sed -i 's/^apply = "live"/apply = "restart"/' "$out/quiver-options.toml"
fi
echo "$out"
