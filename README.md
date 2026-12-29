# Pulse

Enhancements for the Steam version of **Final Fantasy XIII** on Linux (Proton), aimed at
high-end PCs and ultrawide displays. You need your own copy of the game: this repo has no
game files, and nothing here changes the game's executable on disk or its Steam check.

## Status

| Goal | State |
|---|---|
| HUD kept inside the centred 16:9 area on ultrawide | working in the field, in battle and in menus |
| True HDR | working ([below](#hdr)), with optional brighter sky, sun and crystal highlights |
| Settings in [Quiver](https://github.com/AndrewGaspar/quiver), no launcher window | working ([below](#quiver-mod)); changing them while a Steam game runs is new and not confirmed in play yet |
| DLAA | working, as an anti-aliasing choice for NVIDIA RTX cards ([below](#dlaa)); 4x MSAA is still the default |
| Frame generation | works in a stand-alone test ([`experiments/dlss-helper`](experiments/dlss-helper)), not in the game yet |
| Stereo 3D | working, experimental ([below](#stereo-3d)); movies are still flat |
| Ambient occlusion, soft shadows | planned |

## Centred HUD

`novafix/` holds a series of patches for [FF13NovaFix](https://github.com/Kartin8/FF13NovaFix), the
GPL-3.0 fix pack that provides ultrawide rendering and high frame rates. NovaFix spreads
parts of the HUD to the edges of a wide screen. The first patch adds a setting
(`Centred` in `pulse.ini`, `CenterHud` in `NovaFix.ini`) that:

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
won't start.

**Saves:** with `PROTON_USE_WOW64=1`, Proton can give the game an old name in its list of saves. In
tests that crashed the game after a few saves in one session, with or without mods, and it could make
a used slot look free. Patch 0016 corrects the list; don't use that setting with this game without
it. It was seen with a stand-in for Steam; whether the real client triggers it isn't known.

If the display isn't in HDR mode, the game runs as if HDR was off. Turning the
desktop's HDR off during play isn't noticed until a restart.

The settings are in `pulse.ini` beside `d3d9.dll` ([`quiver/pulse.ini`](quiver/pulse.ini) lists
them all). Those marked "live" change within a second of saving the file. The HDR ones:

- **Levels** in nits: white in the picture, white in the HUD, and the most your display can show
  in a small area.
- **Mid-tones:** lifts what lies between black and white, for a brighter picture with the same
  highlights.
- **Sky and sun, crystal sparkle:** highlights the game never had. Off by default.
- **HUD lights:** the stars on the results screen, the ATB, chain and TP gauges and the selected
  command shine a little above the HUD's white.
- **Compare:** a split screen or the whole picture as SDR, switched instantly. `F11`, or X in the
  in-game menu (`F10`, or press both sticks).

In the lab, at 5120x1440 on an RTX 5090, basic HDR didn't lower the frame rate in battle; it used
about 560 MB more video memory. The later extras cost about 0.1 ms a frame.

## The freeze in movies

Without the 60 fps limit, the game could stand still for good in a movie. So far it was only seen in the one after the start.
At the end of each frame it asks a timer thread for a signal and waits. That thread signals first and ticks off the request
afterwards, so when a whole frame fits in between, the next request is wiped out and its signal never comes.
Patch 0019 swaps the two steps.

In the lab, a development build without the patch froze in 3 of 11 runs of the first movie; the one freeze whose timer state was
recorded showed exactly this. With the patch it froze in none of 12.

## DLAA

NVIDIA's DLSS at full resolution in place of the game's MSAA. The game is 32-bit and DLSS isn't, so a changed
[DXVK](dxvk) passes the 3D scene to a small 64-bit helper program and puts the result back before the HUD is drawn.

RTX 5090, 5120x1440, HDR with all extras, no frame limit:

| | field | battle | card's power (field) |
|---|---|---|---|
| 4x MSAA | 296 fps | 260 fps | 289 W |
| 8x MSAA | 296 fps | 263 fps | 336 W |
| DLAA | 274 fps | 248 fps | 426 W |

With a still camera, hair and leaves are smoother than with 8x MSAA. Known faults:

- Thin loose hair looks a little fuller while the camera moves than when it rests. (Before 0.4.1 it was mostly lost in motion.)
- The first start with DLAA shows its first picture about 6 seconds later, while the driver compiles DLSS's programs.
- In the lab, the game sometimes stood still for 1 to 5 seconds inside the graphics driver, and one start with DLAA
  hung. The short stops happened with MSAA as well. The cause isn't known.

"16x MSAA" is gone from the settings: on this card the game made 8x of it.

## Stereo 3D

The changed [DXVK](dxvk) draws every 3D object once for each eye, both from the same game frame, and puts the two pictures
side by side: for 3D glasses, glasses-free 3D screens and Quiver's 3D streams. Off by default (`[Stereo]` in `pulse.ini`,
the "3D" page in Quiver). With `Mode=Auto` it comes on when Quiver runs the game for a side-by-side display
(`QUIVER_DISPLAY_STEREO=sbs`), and the game plays as usual everywhere else.

- **Depth**, the **distance of the screen** and the **depth of near things** are separate and change live. The last one makes
  people near the camera stand out more or less, and leaves the horizon where it is.
- **Limits:** cutscene close-ups come much closer than anything in the field. The most that things may stand in front of the
  screen is 9% of the picture's width by default, which is a lot; lower it if your eyes disagree.
- Damage numbers, target markers and skill labels are at their enemy's depth. Menus, gauges and subtitles are at the screen.

RTX 5090, 4x MSAA, two eyes of 2560x1440: 290 fps in the field in HDR, against 310 with one eye.

Known limits:

- No DLAA in 3D: the game's own MSAA is used.
- Movies are flat, the same picture for both eyes.
- For one frame after a cut the depth can be smaller than in the rest of the shot.
- Tried on 3D glasses in one session so far, and at length only in the lab.

## Quiver mod

`quiver/` makes a mod package for Quiver, with all settings on the mod's options page. It also
skips the launcher's window, using the launcher's own "Do not show this window again":

```sh
novafix/build.sh && quiver/package.sh
quiver mods steam:292120 install quiver/.work/package
```

For DLAA and stereo 3D, build `dxvk/` too (see [its notes](dxvk/README.md)) and add its output folder. That package holds
NVIDIA's `nvngx_dlss.dll`, so it is for your own installation, not for passing on:

```sh
DLSS_SDK=/path/to/DLSS dxvk/build.sh OUTDIR
DLAA=OUTDIR quiver/package.sh
```

With a Quiver that can't change a running Steam game's settings yet, package with
`LIVE=no quiver/package.sh`.

### Build

Needs `clang`, `mingw-w64`, `cmake`, `ninja` and `git`:

```sh
novafix/build.sh
```

Put the resulting `d3d9.dll` next to `ffxiiiimg.exe` (in `white_data/prog/win/bin`), and
launch with `WINEDLLOVERRIDES="d3d9=n,b" %command%`. Without Quiver, copy
[`quiver/pulse.ini`](quiver/pulse.ini) there too and edit it. The centred HUD is on in it; HDR is off. Without a `pulse.ini`, NovaFix's own `NovaFix.ini` and menu are used.

## Licence

GPL-3.0, as NovaFix. The patches in `dxvk/` change [DXVK](https://github.com/doitsujin/dxvk),
which is under the zlib/libpng licence; the changed parts stay under it. Final Fantasy XIII belongs to Square Enix; this project isn't
affiliated with them.
