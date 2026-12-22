#pragma once
// What the 32-bit D3D9 program and the 64-bit helper share. Same layout in both.
#include <windows.h>
#include <stdint.h>

constexpr uint32_t kMagic = 0x31435049;  // "IPC1"
constexpr int kSets = 2;                 // texture sets, used in turn
constexpr int kMaxGen = 5;               // generated frames per rendered frame
constexpr int kRing = 64;

enum Work : uint32_t {
  kTransform = 1,  // exact arithmetic on the inputs, so every pixel can be checked
  kDlaa = 2,
  kFrameGen = 4,
};
enum WaitMode : uint32_t {
  kWaitCpu = 0,  // the helper waits on the CPU, then submits
  kWaitGpu = 1,  // the wait goes to the GPU queue ahead of the work
};
enum Fault : uint32_t { kNoFault = 0, kCrash = 1, kExit = 2, kHang = 3 };

// Fence values: "in" is signaled by the program, "out" by the helper. One fence per direction.
inline uint64_t midValue(uint64_t frame) { return 2 * frame - 1; }  // mid-frame hand-off
inline uint64_t endValue(uint64_t frame) { return 2 * frame; }      // end of frame (frame generation)

struct FramePacket {
  uint64_t frame;
  uint32_t reset;
  uint32_t fgCount;
  float jitter[2];
  float clipToPrev[16];
  float prevToClip[16];
  float viewToClip[16];
  float clipToView[16];
  float camPos[3], camRight[3], camUp[3], camFwd[3];
  float camNear, camFov;
  float pad[2];
};

struct FrameStats {
  uint64_t frame;
  uint64_t midStart, midEnd;  // GPU timestamps, ns
  uint64_t endStart, endEnd;
};

struct Shared {
  uint32_t magic;
  uint32_t size;  // sizeof(Shared), checked by the helper
  uint32_t parentPid;
  uint32_t pad0;
  uint32_t work, waitMode, preset, badMv;
  uint32_t fault, delayUs;
  uint64_t faultFrame;
  uint32_t fgMax, fgHdr;
  uint32_t present;     // 0: the program shows the frames, 1: the helper with a D3D12 swap chain on a direct
                        // queue, 2: the same on a compute queue, 3: the helper with a Vulkan swap chain, copied early
  uint32_t presentWarm; // frames left out of the helper's pacing numbers
  double cap, hold;     // base frames per second, and ms from submission to the first picture shown
  double arrival[kRing];          // when each frame was submitted (QPC, ms)
  volatile LONG64 presented;      // newest frame whose pictures have all been shown by the helper
  // A generation is one set of textures and fences. The program fills it in, then raises
  // `generation`; the helper opens everything and copies the number to `ack`.
  volatile LONG generation, ack;
  volatile LONG ackOk;
  uint32_t width, height;
  uint32_t color[kSets], depth[kSets], motion[kSets], output[kSets];  // D3DKMT global handles
  uint32_t finalImage[kSets], generated[kSets][kMaxGen];
  uint32_t fenceIn, fenceOut;  // NT handles, already duplicated into the helper
  uint64_t firstFrame;

  uint64_t lastFrame;
  volatile LONG64 published;  // newest frame whose packet is complete
  volatile LONG quit;
  volatile LONG64 helperCpu100ns;  // helper process CPU time
  FramePacket packet[kRing];
  FrameStats stats[kRing];
};
