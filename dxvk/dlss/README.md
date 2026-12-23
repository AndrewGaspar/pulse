# DLSS helper

`pulse-dlss.exe` is a 64-bit program that runs DLSS for the 32-bit game. The patched `dxvk.dll` starts it, shares images and two fences with it, and sends it one job per picture. The GPU does the waiting in both programs; the only cost on the CPU is one more submission.

`../build.sh` builds it when `DLSS_SDK` points to NVIDIA's DLSS SDK. `pulse-dlss.exe` and NVIDIA's `nvngx_dlss.dll` go beside `dxvk.dll`. The game needs Proton with NVAPI on, as Proton 9 and later have it on NVIDIA cards.

- `helper.cpp`: opens the shared images in a D3D12 device and runs DLSS on them. One DLSS feature per view, because a feature holds the history of one camera
- `ngx.h`: calls NVIDIA's NGX core from the driver without its import library
- The layout of the shared memory is in `d3d9_pulse_proto.h` in the DXVK patch

It ends with the game in any case: a thread waits for the end of the game's process, and the helper is in a job object that closes with the game. It writes `pulse-dlss.log` beside itself.
