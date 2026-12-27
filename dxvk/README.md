# DXVK patches for Final Fantasy XIII

DLAA for the game: DXVK finds the 3D scene, gives it camera jitter and motion vectors, and has a 64-bit helper program run DLSS on it before bloom and HUD are drawn. It also draws the game in stereo. Frame generation is to use the same parts. An altered version of DXVK, under DXVK's own zlib/libpng licence; not supported by its authors.

A 32-bit `d3d9.dll` for NovaFix's local DXVK slot (`D3D9Backend=LocalDXVK`): the DXVK of GE-Proton11-19 (`167f9de1`) plus thirteen patches, and `pulse-dlss.exe` (see [dlss/](dlss/README.md)).

## Build and use
`DLSS_SDK=/path/to/DLSS ./build.sh OUTDIR` makes `dxvk.dll`, `dxvk.conf`, `pulse-dlss.exe` and a copy of NVIDIA's `nvngx_dlss.dll`. Put all four beside NovaFix's `d3d9.dll`. NVIDIA's files are not in this repository.

- With a `NovaFix.ini`: `D3D9Backend=LocalDXVK`, and `MSAA=4` for when DLSS can't be used
- With a `pulse.ini` (the packaged mod): `AntiAliasing=DLAA`. The mod then loads `dxvk.dll` by itself; with any other value it uses the system's Direct3D 9
- NVAPI must be on. Proton 9 and later turn it on for NVIDIA cards; for an older one set `PROTON_ENABLE_NVAPI=1` and `DXVK_ENABLE_NVAPI=1`

`nvngx_dlss.dll` is NVIDIA's, under NVIDIA's licence: the copy is for your own installation, not for passing on.

| Option in dxvk.conf | |
|---|---|
| `d3d9.pulse` | `True` turns all of this on. Off, the picture and the shader cache keys are those of plain DXVK |
| `d3d9.pulsePreset` | DLSS model, `K` (default), `L` or `M` |
| `d3d9.pulseMipBias` | Sharper scene textures, default `-0.5`. HUD, bloom and shadow maps are not changed |
| `d3d9.pulseTest` | `True` reads the control files below. Only for tests |

There is no sharpening.

## When the helper fails
- **DLSS can't be used at the start** (no helper, no NVIDIA card, no `nvngx_dlss.dll`): the game keeps its own multisampling for the whole session, without jitter. A slow start is waited for, 60 seconds at most: the first one, and the first after an update of the driver or of DLSS, takes longer because the driver compiles DLSS's programs.
- **The helper dies or hangs during play:** the frame shows the scene as drawn and the game goes on. There is no anti-aliasing until the helper is back, about 2 seconds later. After three restarts it stays away until the next launch; a minute of normal work clears the count.
- **The game ends, in any way:** the helper ends too.

## Patches
| Patch | What it does |
|---|---|
| patches-dxvk/0001 | Images and timeline semaphores that a 64-bit helper process can open. Does nothing until the new interface is used |
| patches-dxvk/0002 | Vertex shaders can move every vertex by a value in push data: `clip.xy += a.xy * clip.w + a.zw`. Camera jitter uses `a.xy`; a stereo eye could use `a.x += s*P00*e/zc`, `a.z = -s*P00*e` |
| patches-dxvk/0003 | Finds the 3D scene, turns off multisampling, applies jitter, writes motion vectors, detects camera cuts |
| patches-dxvk/0004 | Sends the scene to the helper and puts the result in its place; the options above |
| patches-dxvk/0005 | What else changes without multisampling: hair, depth of field, HDR marks, frames without `Present` |
| patches-dxvk/0006 | Waits up to a minute for the first start of the helper |
| patches-dxvk/0007 | Keeps thin hair whole while the camera moves |
| patches-dxvk/0008 | Measures small camera turns without rounding, so that a resting camera counts as resting at any frame rate |
| patches-dxvk/0009 | Stereo: draws the scene for both eyes from one frame, finds camera cuts, limits the depth, shows the eyes side by side |
| patches-dxvk/0010 | Stereo: takes the lens from the camera, and sees cuts that only change it |
| patches-dxvk/0011 | Stereo: HUD parts at a depth the game's side gives; a new shot's nearest distance is read at once |
| patches-dxvk/0012 | Stereo: the near limit holds for those HUD parts too |
| patches-dxvk/0013 | Stereo: reads `pulse.ini` beside the DLL. Steam starts the game in another folder |
| patches-dxbc-spirv/0001 | Room for a second set of vertex constants (last frame's) |

## How a frame looks
1. Two 4096² shadow maps.
2. Depth pre-pass into a full-size R32F target. Every opaque scene draw seen so far is in it.
3. Opaque scene, then blended effects, into a full-size target.
4. `StretchRect` of that target: the 3D picture is complete here, before bloom, colour grading and the HUD.

DLAA runs at step 4. The game's own bloom, grading and HUD then work on the result.

## What the helper gets
- Colour with jitter, no multisampling
- Depth: R32F, 0 near, 1 far, near plane 0.1
- Motion: G16R16F, in pixels, from a pixel to where it was in the last frame, without jitter
- The jitter of this frame and a reset flag

Motion is written during the pre-pass: the vertex shader runs a second time with the same object's constants from the last frame, so skinning is included. Pixels without an object, and objects without a match, get the camera's motion. Blended effects have no motion of their own.

The picture goes to DLSS as displayed (gamma), not in linear light. HDR scenes are divided by 4 first and multiplied afterwards: in linear light DLSS makes small lamps darker. In a test with lamps 1.5 to 8 pixels wide, preset K kept 46 to 82% of their brightness in linear light and 99 to 101% this way.

## What else had to change without multisampling
- **Hair, lashes, some leaves:** the game draws them with alpha to coverage and an alpha reference of 0. With one sample that becomes a plain alpha test, and every faint strand is drawn solid: thick clumps and black lash lines. These draws now test against a reference that differs for each pixel and frame, evenly spread from 1 to 255, and DLSS averages that to fine strands.
- **Depth of field:** the game picks the sharp or the blurred picture for each pixel by its depth, after DLAA. Depth has one sample and moves with the jitter, which put bright steps back into smooth outlines. "How far out of focus" is now smoothed over time as well, and the game's shader gets a depth made from that.
- **The HDR mod's highlight marks** (sky and crystals, in the scene's alpha) pass through DLAA. Their edges are smoothed over time in the same way. All other alpha stays exactly as drawn.
- **Frames that are never shown:** at the end of a cutscene's shot NovaFix leaves out `Present` for some frames. The next frame is then recognised by its pre-pass; before that, the first picture of each new shot had no DLAA.

## Stereo
Read from `[Stereo]` in `pulse.ini`; without that file there is no stereo. Every draw of the scene is made twice, the second time into a second set of targets, with the camera's matrices in the shader constants moved to the other eye. The game's own thread does its work once. Shadow maps are shared. The nearest distance in the depth picture is read back for the limits. More depth for near things works like more separation, with the screen's distance changed in step so that the horizon stays where it is. DLAA is off while stereo is on: its history and helper know one view.

## Control files for tests, beside the game's exe
Read only with `d3d9.pulseTest = True`.
- `pulse.cfg`: `NAME VALUE` pairs, read every 16 frames
  - DLAA: `dlaa 0`, `preset N` (11 K, 12 L, 13 M), `mipbias B`, `linear 1` (linear light), `hdrscale S` (divide the HDR scene by S), `bypass 1` (convert and send back without DLSS), `dither 0`, `focus 0`, `marks 0` (leave out the changes above)
  - Inputs: `jitter N` (length of the pattern, 0 off), `jittersign -1`, `motion 0`, `cameraonly 1`, `fixedx PX`, `fixedy PX`, `view 1`, `scale S` (show the motion vectors)
  - Output: `log 1` (`pulse_log.csv`, one line per frame; `shown` is 0 for frames without `Present`), `cutdump 1`, `coloronly 1` (dump no depth and motion), `back 1` (dump the finished picture instead)
- `pulse.rec`: number of frames to record as text (`pulse_rec.txt`)
- `pulse.dump`: number of frames to save as raw images (`pulse_d*.raw`, `pulse_dump_done.txt`)

## Known faults
- No anti-aliasing after the helper fails during play, until it is back
- Presets L and M shimmer on still pictures
- Thin loose hair is a little fuller while the camera moves than when it rests (patch 0007; without it, most of it is lost in motion)

## Worth knowing
- NovaFix's `MSAA=0` still leaves the game with 2 samples, so the patch removes multisampling itself.
- DXVK uploads only the vertex constants it thinks a shader needs; its count for fixed ones uses the lowest set bit. Patch 0003 uploads all of them for the doubled shaders.
- A compute dispatch overwrites the graphics push data, so it is sent again afterwards.

## Results
GE-Proton11-19, RTX 5090, 5120x1440. "Ideal" is the average of 32 jittered pictures without anti-aliasing. "Changing" is the share of pixels that move by more than 16 of 255 levels in 60 frames of a still camera (wind and particles included).

| | Bresha: near ideal | Bresha: changing | Steppe: near ideal | Steppe: changing | GPU time |
|---|---|---|---|---|---|
| no anti-aliasing | 34.3 dB | 0.62% | 25.0 dB | 1.45% | - |
| game's 4x MSAA | 30.8 dB | 0.61% | 33.4 dB | 1.63% | |
| **DLAA K** | **44.1 dB** | **0.38%** | **33.9 dB** | **0.77%** | 0.8 ms |
| DLAA L | 40.3 dB | 1.00% | 33.4 dB | 0.85% | 4.2 ms |
| DLAA M | 39.6 dB | 2.33% | 31.3 dB | 3.41% | 3.0 ms |

With MSAA the game draws hair and leaves with a dither pattern, so part of its distance from the ideal is a different look, not worse edges. The gain is largest on grass, thin blades and hair.

Mip bias: -0.5 is best on the steppe (33.9 dB, against 30.9 at 0 and 31.2 at -1.0); at Bresha the three are within 1 dB.

With HDR (white 300 nits, HUD 400, peak 1000), flicker of the finished picture with a still camera, in 255 levels up to 1000 nits:

| | frame to frame | pixels changing |
|---|---|---|
| Bresha, highlight marks on, edges as drawn | 0.77 | 2.8% |
| **Bresha, highlight marks on, edges smoothed** | **0.10** | **0.2%** |
| Steppe, grass with a plain alpha test | 0.28-0.31 | 4.7% |
| **Steppe, grass with the dithered test** | **0.28** | **3.6%** |

The Bresha rows are a part of the picture without characters. The smoothed one is also nearer to the ideal (34.6 against 33.6 dB). The steppe has wind.

Lamps in HDR at Nautilus: 31 small ones that do not move keep their level (average 1.000 of the reference, peak 1.016, lowest peak 0.975).

Failures, in the game:
- Helper killed: one frame of about 150 ms when the new one starts, no black frame, DLAA back after 2.2 s
- Helper stopped (hangs): one frame of 430 ms, then the same
- Killed four times: the game goes on without anti-aliasing
- Game killed or asked to end: the helper is gone within 250 ms
- No helper, or no `nvngx_dlss.dll`: the game's own 4x MSAA

## Checked
GE-Proton11-19, 5120x1440, RTX 5090:
- Features off: same picture as Proton's own DXVK at Lake Bresha, same speed (301.6 and 301.5 fps against 294.1 and 301.1, one launch each)
- Jitter costs nothing measurable; motion vectors about 0.2 ms per frame, 283 to 268 fps with both on. The CPU was the limit, so this is mostly CPU time
- Last frame warped by the motion vectors matches the next one at Lake Bresha, Palumpolum, Nautilus, the steppe and in a battle. Numbers: average brightness error, 0-255, on moving objects in a battle 1.5, against 21.8 without warping
- Camera cuts in a battle: five found, checked against a log of every frame, no false ones; motion was zero on the cut looked at
- Works with NovaFix's HDR: the scene target is then FP16
- The helper test (sharing patch) passes
- With the packaged mod (`pulse.ini`) in HDR, highlight marks off and on: both kinds of mark come through DLAA
- Cutscenes at the Vile Peaks, Palumpolum, Nautilus and in a passage full of crystal, and Odin's arrival and fight: 75 cuts with frames that were never shown, no shown picture without DLAA, no ghosting seen. Signs, railings, stairs, hair and lashes look at least as good as with 4x MSAA
- The comb edge on strongly blurred objects in cutscenes is the game's own blur: it looks the same with 4x MSAA

Speed in HDR with the highlight extras, no frame limit, two launches each:

| | field | 1% low | battle | 1% low | GPU load, field | video memory, field |
|---|---|---|---|---|---|---|
| 4x MSAA | 296 fps | 213 | 260 fps | 196 | 52% | 4685 MiB |
| 8x MSAA | 296 fps | 211 | 263 fps | 202 | 69% | 5059 MiB |
| DLAA K | 274 fps | 198 | 248 fps | 202 | 82% | 5432 MiB |

A later flicker measurement, with characters in the picture and other weather, found no clear difference at Bresha and less strong flicker with DLAA at the steppe (4.3-4.5% of pixels, against 5.7-6.8% with MSAA).

Not checked: a summon called by the player, NVIDIA cards that DLSS refuses, a scene with pixels no object covers, changes of zoom without camera movement.
