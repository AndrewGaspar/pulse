# Pulse

Enhancements for the Steam version of **Final Fantasy XIII** on Linux (Proton), aimed at
high-end PCs and ultrawide displays. You need your own copy of the game: this repo has no
game files, and nothing here changes the game's executable on disk or its Steam check.

## Status

| Goal | State |
|---|---|
| HUD kept inside the centred 16:9 area on ultrawide | working in the field, in battle and in menus |
| True HDR | working ([below](#hdr)); brightness defaults still being tuned |
| DLAA | works in a stand-alone test ([`experiments/dlss-helper`](experiments/dlss-helper)); the game now supplies the inputs it needs (jitter, depth, motion vectors: [`dxvk`](dxvk)), not joined up yet |
| Frame generation | works in the same test, not in the game yet |
| Stereo 3D | first proof, in development |
| Ambient occlusion, soft shadows | planned |

## Centred HUD

`novafix/` holds patches for [FF13NovaFix](https://github.com/Kartin8/FF13NovaFix), the
GPL-3.0 fix pack that provides ultrawide rendering and high frame rates. NovaFix spreads
parts of the HUD to the edges of a wide screen. The first patch adds a `CenterHud` setting
(off by default) that:

- keeps the minimap, area name, Paradigm Shift and Eidolon banners and the Gestalt gauge
  where they are on a 16:9 screen;
- does the same for the menus, shops, upgrade screens, battle results and mission pages;
- clips decorative strips that were drawn to run off a 16:9 screen;
- leaves damage numbers and enemy labels free to follow the world.

Checked at 5120x1440 in the lab, screen by screen. With the setting off, the same screens match
unpatched NovaFix. At 2560x1440, where it should change nothing, they match the version
published here before. Left as they are: the credits and licence panels are only 16:9 wide,
some shop artwork has visible edges, and a save station's label follows the object in the world.

## HDR

The game renders light brighter than white and then cuts it off. The second patch keeps it, and
shows it on an HDR display: lamps, spells, glows and reflections get brighter than white, while
everything up to white keeps the game's own look. The HUD has its own brightness. It is off
by default and changes nothing then.

It needs a display and desktop that are in HDR mode before the game starts, a Proton build with
Wine's Wayland driver (such as GE-Proton), and these launch options:

```sh
PROTON_ENABLE_WAYLAND=1 PROTON_USE_WOW64=1 WINEDLLOVERRIDES="d3d9=n,b" %command%
```

`PROTON_USE_WOW64=1` is for the Wayland driver: without it, the game sees no video memory and
won't start. In `NovaFix.ini`, levels are in nits:

```ini
[Graphics]
Hdr=On
HdrPaperWhite=300
HdrHudBrightness=400
HdrPeak=1000
```

Set `HdrPeak` to what your display can show in a small area. The three levels can also be changed
while playing (`F10`, Graphics). In the lab, at 5120x1440 on an RTX 5090, HDR didn't lower the
frame rate in battle; it used about 560 MB more video memory. If the display isn't in HDR mode, the
game runs as if it was off. Turning the desktop's HDR off during play isn't noticed until a restart.

### Build

Needs `clang`, `mingw-w64`, `cmake`, `ninja` and `git`:

```sh
novafix/build.sh
```

Put the resulting `d3d9.dll` next to `ffxiiiimg.exe` (in `white_data/prog/win/bin`), and
launch with `WINEDLLOVERRIDES="d3d9=n,b" %command%`. Then, for the centred HUD, set this in `NovaFix.ini`:

```ini
[Graphics]
CenterHud=On
```

## Licence

GPL-3.0, as NovaFix. The patches in `dxvk/` change [DXVK](https://github.com/doitsujin/dxvk),
which is under the zlib/libpng licence; the changed parts stay under it. Final Fantasy XIII belongs to Square Enix; this project isn't
affiliated with them.
