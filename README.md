# Pulse

Enhancements for the Steam version of **Final Fantasy XIII** on Linux (Proton), aimed at
high-end PCs and ultrawide displays. You need your own copy of the game: this repo has no
game files, and nothing here changes the game's executable on disk or its Steam check.

## Status

| Goal | State |
|---|---|
| HUD kept inside the centred 16:9 area on ultrawide | working in the field and in battle; menus not yet |
| True HDR | in development |
| DLAA | works in a stand-alone test ([`experiments/dlss-helper`](experiments/dlss-helper)); the game now supplies the inputs it needs (jitter, depth, motion vectors: [`dxvk`](dxvk)), not joined up yet |
| Frame generation | works in the same test, not in the game yet |
| Stereo 3D | first proof, in development |
| Ambient occlusion, soft shadows | planned |

## Centred HUD

`novafix/` is a patch for [FF13NovaFix](https://github.com/Kartin8/FF13NovaFix), the
GPL-3.0 fix pack that provides ultrawide rendering and high frame rates. NovaFix spreads
parts of the HUD to the edges of a wide screen. The patch adds a `CenterHud` setting
(off by default) that:

- keeps the minimap, area name, Paradigm Shift and Eidolon banners and the Gestalt gauge
  where they are on a 16:9 screen;
- clips decorative strips that were drawn to run off a 16:9 screen;
- leaves damage numbers and enemy labels free to follow the world.

Checked at 5120x1440 against a 2560x1440 capture: battle HUD elements match with no offset.
The Eidolon banner and Gestalt gauge use the same code but haven't been seen in play yet.

### Build

Needs `clang`, `mingw-w64`, `cmake`, `ninja` and `git`:

```sh
novafix/build.sh
```

Put the resulting `d3d9.dll` next to `ffxiiiimg.exe` (in `white_data/prog/win/bin`), and
launch with `WINEDLLOVERRIDES="d3d9=n,b" %command%`. Then set this in `NovaFix.ini`:

```ini
[Graphics]
CenterHud=On
```

## Licence

GPL-3.0, as NovaFix. The patches in `dxvk/` change [DXVK](https://github.com/doitsujin/dxvk),
which is under the zlib/libpng licence; the changed parts stay under it. Final Fantasy XIII belongs to Square Enix; this project isn't
affiliated with them.
