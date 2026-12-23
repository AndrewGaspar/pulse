# DXVK patches for Final Fantasy XIII

In development: this makes the inputs for DLAA, frame generation and stereo, and changes nothing you'd want to play with yet. An altered version of DXVK, under DXVK's own zlib/libpng licence; not supported by its authors.

A 32-bit `d3d9.dll` for NovaFix's local DXVK slot (`D3D9Backend=LocalDXVK`): the DXVK of GE-Proton11-19 (`167f9de1`) plus three patches. `build.sh OUTDIR` builds `dxvk.dll` and a `dxvk.conf`; put both beside NovaFix's `d3d9.dll`.

| Patch | What it does |
|---|---|
| patches-dxvk/0001 | Images and timeline semaphores that a 64-bit helper process can open. Does nothing until the new interface is used |
| patches-dxvk/0002 | Vertex shaders can move every vertex by a value in push data: `clip.xy += a.xy * clip.w + a.zw`. Camera jitter uses `a.xy`; a stereo eye would use `a.x += s*P00*e/zc`, `a.z = -s*P00*e` |
| patches-dxvk/0003 | `d3d9.pulse = True`: finds the 3D scene, turns off multisampling, applies jitter, writes motion vectors, detects camera cuts |
| patches-dxbc-spirv/0001 | Room for a second set of vertex constants (last frame's) |

Without `d3d9.pulse` the picture and the shader cache keys are those of plain DXVK.

## How a frame looks
1. Two 4096² shadow maps.
2. Depth pre-pass into a full-size R32F target. Every opaque scene draw seen so far is in it.
3. Opaque scene, then blended effects, into a full-size target.
4. `StretchRect` of that target: the 3D picture is complete here, before bloom, colour grading and the HUD.

## Output at step 4
- Colour with jitter, no multisampling
- Depth: R32F, 0 near, 1 far, near plane 0.1
- Motion: G16R16F, in pixels, from a pixel to where it was in the last frame, without jitter
- The jitter of this frame and a reset flag

Motion is written during the pre-pass: the vertex shader runs a second time with the same object's constants from the last frame, so skinning is included. Pixels without an object, and objects without a match, get the camera's motion. Blended effects have no motion of their own.

## Control files for tests, beside the game's exe
- `pulse.cfg`: `NAME VALUE` pairs, read every 16 frames: `jitter N`, `motion 1`, `view 1`, `scale S`, `cameraonly 1`, `fixedx PX`, `fixedy PX`, `log 1`, `cutdump 1`
- `pulse.rec`: number of frames to record as text (`pulse_rec.txt`)
- `pulse.dump`: number of frames to save as raw images (`pulse_d*.raw`, `pulse_dump_done.txt`)

## Worth knowing
- NovaFix's `MSAA=0` still leaves the game with 2 samples, so the patch removes multisampling itself.
- DXVK uploads only the vertex constants it thinks a shader needs; its count for fixed ones uses the lowest set bit. Patch 0003 uploads all of them for the doubled shaders.
- A compute dispatch overwrites the graphics push data, so it is sent again afterwards.

## Checked
GE-Proton11-19, 5120x1440, RTX 5090:
- Features off: same picture as Proton's own DXVK at Lake Bresha, same speed (301.6 and 301.5 fps against 294.1 and 301.1, one launch each)
- Jitter costs nothing measurable; motion vectors about 0.2 ms per frame, 283 to 268 fps with both on. The CPU was the limit, so this is mostly CPU time
- Last frame warped by the motion vectors matches the next one at Lake Bresha, Palumpolum, Nautilus, the steppe and in a battle. Numbers: average brightness error, 0-255, on moving objects in a battle 1.5, against 21.8 without warping
- Camera cuts in a battle: five found, checked against a log of every frame, no false ones; motion was zero on the cut looked at
- Works with NovaFix's HDR: the scene target is then FP16
- The helper test (sharing patch) passes

Not checked: cutscenes, Eden, summons, a scene with pixels no object covers, changes of zoom without camera movement.
