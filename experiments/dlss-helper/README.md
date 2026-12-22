# 32-bit D3D9 game, 64-bit helper: does it work?

A stand-alone test of one design, with no game code in it: a 32-bit Direct3D 9 program on DXVK hands
its frame to a 64-bit helper process in the middle of the frame, the helper runs DLAA or DLSS Frame
Generation on it with Direct3D 12 (vkd3d-proton), and the program carries on with the result. NVIDIA
ships these features for 64-bit programs only, so a 32-bit game cannot run them itself.

**Result: it works.** A round trip in the middle of a frame adds about 0.2 ms at 5120x1440, every pixel
arrives, DLAA accumulates correctly, and frame generation makes correct in-between pictures. The program
survives the helper crashing, exiting or hanging. Even display of generated frames needs one extra
step (see "Showing the frames").

Tested on an RTX 5090 with driver 620.85.02, GE-Proton11-12 (its DXVK and vkd3d-proton commits), DLSS SDK
310.9.16 and a headless gamescope at 5120x1440, 240 Hz.

## How it fits together

    app32.exe (32-bit)                          helper64.exe (64-bit)
    D3D9 on patched DXVK                        D3D12 on vkd3d-proton
      renders colour, depth, motion
      signals "in"  ------------------------->  waits on the GPU, runs DLAA
      GPU waits for "out"  <------------------  signals "out"
      draws the HUD, tone maps ...
      signals "in" again at the end  -------->  generates the in-between frames

- **Images** are DXVK textures shared by D3DKMT handle and opened with `ID3D12Device::OpenSharedHandle`.
  Nothing is copied between the processes.
- **Fences** are two Vulkan timeline semaphores, one per direction, shared as `OPAQUE_WIN32`.
- **Per-frame data** (jitter, matrices, frame number) travels in a shared memory block, `common/proto.h`.
- **A watchdog** in the program raises `out` itself when the helper dies or stops answering, so the GPU is
  never left waiting. The program then goes on without the helper.

| Folder | What it is |
|---|---|
| `dxvk/` | The DXVK patch: a small interface, `ID3D9VkSharedSync`, for shared images and fences |
| `app32/` | The 32-bit program: test patterns, the moving scene, measurements |
| `helper64/` | The 64-bit helper |
| `common/` | What both sides share |
| `tools/compare.py` | Compares generated frames with the true in-between picture |

## Build and run

    NGX_INCLUDE=/path/to/DLSS/include ./build.sh out

Put `nvngx_dlss.dll` and `nvngx_dlssg.dll` from NVIDIA's DLSS SDK (https://github.com/NVIDIA/DLSS) in `out`;
they are not part of this repository. Then run `app32.exe` under Proton with `PROTON_ENABLE_NVAPI=1`.
Results go to `app.log`, the helper's to `app.log.helper`.

    app32.exe mode=verify frames=20000 cpucheck=1000 latency=3     every pixel, every frame
    app32.exe mode=verify frames=4000 resize=40                    new sizes every 40 frames
    app32.exe mode=verify fault=crash faultframe=700 restart=1     also fault=exit, fault=hang
    app32.exe mode=verify frames=60 break=1                        negative control, must fail
    app32.exe mode=perf pre=12 post=12                             timing; add helper=0 to compare
    app32.exe mode=dlaa preset=11 dump=k                           11=K, 12=L, 13=M; writes pictures
    app32.exe mode=fg gen=2 cap=80 dlaa=1 dump=fg                  gen=1 is 2x, gen=2 is 3x

`mode=fg` also takes `present=helper`, `present=helper-early`, `hdr=1` and `hold=MS`.

## 1. Sharing

The helper adds known numbers from the colour (FP16), depth (R32F) and motion (RG16F) images. The program
checks all 7,372,800 pixels of every frame on the GPU, and some frames on the CPU as well.

| Check | Result |
|---|---|
| 20,000 frames, up to 3 in flight | no wrong pixel |
| Helper late by a random 0-12 ms | no wrong pixel |
| 40 passes of GPU load around it, 5,000 frames | no wrong pixel |
| 99 resizes in 4,000 frames, repeated 4 times | no wrong pixel |
| Helper crashes, exits or hangs | the 3-4 frames in flight show an old picture, all others are right |
| The same with `restart=1` | the new helper takes over, all later frames are right |
| Expecting the wrong frame number (`break=1`) | every frame fails, as it should |
| Program ends first | the helper leaves too |

## 2. Cost of one round trip

GPU timestamps, one frame in flight, 1,300-5,800 frames per run, no other game on the GPU. Two runs each;
one run each for the last column.
"Load" is the GPU time per frame without a helper. Milliseconds: median / p95 / p99.

| Load | GPU idle added, waiting on the GPU | Whole frame, without -> with helper (median) | GPU idle added, waiting on the CPU |
|---|---|---|---|
| 0.1 | 0.19 / 0.20 / 0.21 | 0.16 -> 0.37 | 0.30 / 0.33 / 0.35 |
| 2.1 | 0.19 / 0.21 / 0.21 | 2.12 -> 2.33 | 0.33 / 0.35 / 0.58 |
| 4.8 | 0.19 / 0.21 / 0.21-0.33 | 4.87 -> 5.06 | 0.30 / 0.35 / 0.37 |
| 4.8, most of it before the trip | 0.19 / 0.21 / 0.21-0.37 | 4.89 -> 5.08 | 0.24 / 0.36 / 0.49 |
| 10.0 | 0.20 / 0.21 / 0.21 | 10.01 -> 10.24 | 0.28 / 0.36 / 0.43 |

- About half of the added time is spent on each side of the trip.
- The longest single gap in a run was 0.3-0.5 ms at real loads, and up to 1.8 ms at no load.
- The hand-off costs the render thread 0.002 ms. The helper uses 0.1-0.6 ms of its own CPU core per frame
  (1.5 ms in the 2.1 ms load), nearly all of it in the driver.
- With another game running on the same GPU, p95 rose to 1-1.2 ms: while this queue is empty, the
  GPU gives its time to somebody else.

## 3. DLAA

A moving camera over a scene full of thin lines, with four balls moving on their own. Depth and motion
are exact. The result is compared with the same moment drawn with 256 samples per pixel.

| Setup (preset K unless named) | Likeness after 300 frames (PSNR) |
|---|---|
| One sample per pixel, no DLAA | 31.9 dB |
| **DLAA, presets K / L / M** | **37.6 / 37.8 / 37.6 dB** |
| The same, camera and balls still | 47.0 dB |
| History thrown away every frame | 32.8 dB |
| Motion vectors zeroed | 32.7 dB |
| Jitter sign reversed | 34.2 dB |

Quality climbs from 33.2 dB in frame 1 to 37.8 dB in frame 8, so it is accumulating. The pictures agree:
smooth edges and a calm floor when set up correctly, jagged edges with zeroed vectors or no history, blur
with the wrong jitter sign.

| GPU time at 5120x1440 | DLAA | Together with the round trip |
|---|---|---|
| K | 0.79 ms | 0.97 ms |
| M | 2.6-2.7 ms | 2.8-2.9 ms |
| L | 3.5-3.6 ms | 3.7-3.8 ms |

## 4. Frame generation

Generated frames compared with the true picture at that moment, only where the picture moves
(`tools/compare.py`):

| | Generated | Blend of both frames | Previous frame |
|---|---|---|---|
| 2x | 25.0 dB | 16.9 dB | 15.3 dB |
| 3x, first and second | 24.7 and 25.2 dB | 16.7 and 16.8 dB | 15.5 and 15.1 dB |
| 3x on top of DLAA | 29.6 and 30.0 dB | 17.9 and 18.0 dB | 16.9 and 16.4 dB |
| 3x, HDR input (10-bit PQ) | 31.3 and 31.6 dB | 22.7 and 23.1 dB | 22.1 and 19.3 dB |

The pictures show moving objects a half, a third and two thirds of the way, with clean edges. With
zeroed vectors the edges of a fast ball tear, and with reversed vectors it appears twice.

GPU time per rendered frame, with an otherwise idle GPU: 1.8 ms for 2x, 2.5-3.0 ms for 3x, 3.8 ms for 4x.
Under a game-like load: 1.6 ms for 2x and 2.3 ms for 3x (less, probably because the GPU then runs at higher clocks).

### Showing the frames

Calls to Present are perfectly even either way: 240 per second, 4.167 ms apart (p99 4.171). That says
little, because a D3D swap chain copies the picture inside Present, and that copy queues up behind the
next frame, which the GPU is already drawing. So three ways of showing the frames were compared, with DLAA
and a game-like load. Two runs each, 1,500-2,400 pictures per run, with a screenshot of every run.

| Who shows the frames | What was measured | 3x from 80 fps | 2x from 120 fps |
|---|---|---|---|
| The program, D3D9 (`present` not set) | gap between finished pictures: median / p95, spread (SD) | 3.6 / 7.6 ms, 2.6 ms | 5.4 / 5.6 ms, 1.4 ms |
| The helper, D3D12 (`helper`) | the same | 4.0 / 5.2 ms, 0.76 ms | 4.2 / 4.5 ms, 0.43 ms |
| The helper, copied early (`helper-early`) | pictures finished before they were due | 4,800 of 4,800 | 3,197 of 3,200 |
| | gap between pictures as shown, reported by the compositor: median / p95, spread | 3.8 / 5.2 ms, 0.74 ms | 4.1-4.2 / 4.6 ms, 0.39-0.44 ms |

- Showing them from the busy D3D9 queue is uneven and not good enough.
- `helper-early` copies each picture into its swap chain image as soon as it exists, so only the flip is left
  when it is due. The pictures are ready in time. The unevenness that remains is in what happens after that:
  the present itself, or the compositor here, which must draw every picture on the same busy GPU. A
  full-screen game that is scanned out directly skips that step; this setup cannot show it.
- The real frame appears 18.8 ms after it was submitted at 3x from 80 fps, and 11.2 ms at 2x from 120 fps.
  That includes drawing it, generating, and waiting for its turn.
- The last-moment waiting time (`hold`) must be longer than drawing plus generating, or the rhythm breaks.

## What went wrong on the way

- **D3D12-type fences do not work between processes.** Proton emulates them with a pointer that is only
  valid in the process that made the fence; the 64-bit side crashed on import. Plain Vulkan timeline
  semaphores (`OPAQUE_WIN32`) work. The helper submits its waits and signals to the Vulkan queue under its
  D3D12 queue, through vkd3d-proton's `ID3D12DXVKInteropDevice`.
- **A D3D12 swap chain on a compute queue** in the helper lost the device every time. Not looked into further.
- **DXVK gives up after 5 seconds.** If the GPU waits longer than that for the helper, DXVK declares its
  device lost and the program cannot recover. The watchdog has to act well before: 0.4 s is used here, 3.5 s
  still worked, 7 s did not.
- **A lost device in the helper** releases its fences but leaves the process running. The helper now checks
  for it and exits, so that the watchdog notices.
- **Restarting the helper** takes over a second (loading NGX and creating the features). This test
  does it in the render loop, where it shows as one long pause. A game has to do it in the background.

## Not shown here

- Anything about a real monitor: variable refresh, direct scan-out, tearing, real HDR output, latency from
  input to light. There is no screen in this setup.
- A real game's depth, motion vectors, jitter, transparency and HUD. The scene here is ideal input.
- Frame generation following a resize while the helper presents.
- Other GPUs, drivers, Proton versions, or Windows.

`helper64/ngx.h` is reused from the author's own `ac-dlss` project.
