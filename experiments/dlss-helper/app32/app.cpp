// 32-bit D3D9 program for the cross-process test. See README.md for what each mode checks.
#include <windows.h>
#include <d3d9.h>
#include <d3dcompiler.h>
#include <math.h>
#include <mmsystem.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "../common/proto.h"
#include "d3d9_shared_sync.h"
#include "shaders.h"

static FILE* g_log;
static void logf(const char* fmt, ...) {
  char b[2048];
  va_list a;
  va_start(a, fmt);
  vsnprintf(b, sizeof b, fmt, a);
  va_end(a);
  printf("%s\n", b);
  fflush(stdout);
  if (g_log) fprintf(g_log, "%s\n", b), fflush(g_log);
}
[[noreturn]] static void die(const char* what, HRESULT hr) {
  logf("FAIL %s -> 0x%08lx", what, (unsigned long)hr);
  TerminateProcess(GetCurrentProcess(), 1);
  for (;;) {}
}
#define CHECK(x)                      \
  do {                                \
    HRESULT hr_ = (x);                \
    if (FAILED(hr_)) die(#x, hr_);    \
  } while (0)

static double qpcMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v; }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}
static double cpuMs(HANDLE h, bool thread) {
  FILETIME a, b, k, u;
  (thread ? GetThreadTimes : GetProcessTimes)(h, &a, &b, &k, &u);
  auto v = [](FILETIME f) { return double((ULONGLONG(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 1e4; };
  return v(k) + v(u);
}
static void waitUntil(double t) {
  for (;;) {
    const double left = t - qpcMs();
    if (left <= 0) return;
    if (left > 1.6) Sleep(DWORD(left - 1.2));
    else YieldProcessor();
  }
}
template <typename T, void (T::*F)()> static DWORD WINAPI threadEntry(void* p) {
  (static_cast<T*>(p)->*F)();
  return 0;
}
struct Dist {
  std::vector<double> v;
  void add(double x) { v.push_back(x); }
  double at(double q) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5))];
  }
  double mean() {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / double(v.size());
  }
  std::string str() {
    char b[160];
    snprintf(b, sizeof b, "median %.3f  p95 %.3f  p99 %.3f  mean %.3f  max %.3f  (n=%u)", at(.5), at(.95), at(.99), mean(), at(1),
             unsigned(v.size()));
    return b;
  }
};

struct Options {
  std::string mode = "verify";  // verify, perf, dlaa, fg
  UINT w = 5120, h = 1440;
  uint64_t frames = 1000, warm = 200;
  int hdr = 0, present = 0;
  double hold = 5, hangMs = 400;
  int helper = 1, wait = kWaitGpu, early = 1, latency = 1, pre = 0, post = 0;
  int resize = 0, restart = 0, fault = 0, breakIt = 0, badMv = 0, noJitter = 0, resetAlways = 0, jitterSign = 1;
  uint64_t faultFrame = 0;
  int delayUs = 0, preset = 11, gen = 1, cpuCheck = 0, dlaa = 0, still = 0, presentThread = 1;
  double cap = 0, speed = 1;
  std::string log = "app.log", dump, csv;
} opt;

// --- device --------------------------------------------------------------------------------------
static HWND g_wnd;
static IDirect3DDevice9* dev;
static ID3D9VkSharedSync* sync9;
static IDirect3DVertexShader9* vs;
static D3DPRESENT_PARAMETERS pp;
struct Ps {
  IDirect3DPixelShader9 *pattern, *verify, *local, *load, *scene, *sample, *tone, *copy;
} ps;

static IDirect3DPixelShader9* makePs(const char* src, const char* name) {
  ID3DBlob *code = nullptr, *err = nullptr;
  HRESULT hr = D3DCompile(src, strlen(src), name, nullptr, nullptr, "main", "ps_3_0", 0, 0, &code, &err);
  if (FAILED(hr)) {
    logf("%s: %s", name, err ? (char*)err->GetBufferPointer() : "?");
    die("D3DCompile", hr);
  }
  IDirect3DPixelShader9* p = nullptr;
  CHECK(dev->CreatePixelShader((DWORD*)code->GetBufferPointer(), &p));
  code->Release();
  return p;
}

static IDirect3DSurface9* surf(IDirect3DTexture9* t) {
  IDirect3DSurface9* s = nullptr;
  CHECK(t->GetSurfaceLevel(0, &s));
  s->Release();  // the texture keeps it alive
  return s;
}

static void quad(UINT w, UINT h) {
  const float v[4][5] = {{-1, 1, 0, 0, 0}, {1, 1, 0, 1, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}};
  const float px[4] = {1.0f / float(w), 1.0f / float(h), 0, 0};
  dev->SetVertexShaderConstantF(0, px, 1);
  dev->SetVertexShader(vs);
  dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
  CHECK(dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]));
}
static void target(IDirect3DSurface9* a, IDirect3DSurface9* b = nullptr, IDirect3DSurface9* c = nullptr) {
  CHECK(dev->SetRenderTarget(0, a));
  CHECK(dev->SetRenderTarget(1, b));
  CHECK(dev->SetRenderTarget(2, c));
}
static void tex(int i, IDirect3DTexture9* t) {
  dev->SetTexture(i, t);
  dev->SetSamplerState(i, D3DSAMP_MINFILTER, D3DTEXF_POINT);
  dev->SetSamplerState(i, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
  dev->SetSamplerState(i, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
  dev->SetSamplerState(i, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}
static void constant(int r, float x, float y = 0, float z = 0, float w = 0) {
  const float v[4] = {x, y, z, w};
  dev->SetPixelShaderConstantF(r, v, 1);
}

static LRESULT CALLBACK wndProc(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcW(w, m, a, b); }

static void createDevice() {
  // Plain Direct3DCreate9, as the game does. The frame latency has to come from DXVK's configuration.
  char cfg[128];
  snprintf(cfg, sizeof cfg, "d3d9.maxFrameLatency = %d", opt.latency);
  SetEnvironmentVariableA("DXVK_CONFIG", cfg);
  char path[MAX_PATH];
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  *strrchr(path, '\\') = 0;
  HMODULE m = LoadLibraryA((std::string(path) + "\\d3d9.dll").c_str());
  if (!m) die("LoadLibrary d3d9.dll", GetLastError());
  auto create = (IDirect3D9 * (WINAPI*)(UINT))(void*)GetProcAddress(m, "Direct3DCreate9");
  IDirect3D9* d3d = create(D3D_SDK_VERSION);
  WNDCLASSW wc{};
  wc.lpfnWndProc = wndProc;
  wc.lpszClassName = L"ipctest";
  RegisterClassW(&wc);
  g_wnd = CreateWindowW(L"ipctest", L"ipctest", WS_POPUP | WS_VISIBLE, 0, 0, int(opt.w), int(opt.h), nullptr, nullptr, nullptr, nullptr);
  pp.BackBufferWidth = opt.w;
  pp.BackBufferHeight = opt.h;
  pp.BackBufferFormat = D3DFMT_X8R8G8B8;
  pp.BackBufferCount = opt.mode == "fg" ? 3 : 2;
  pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
  pp.hDeviceWindow = g_wnd;
  pp.Windowed = TRUE;
  pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  CHECK(d3d->CreateDevice(0, D3DDEVTYPE_HAL, g_wnd, D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED, &pp, &dev));
  HRESULT hr = dev->QueryInterface(__uuidof(ID3D9VkSharedSync), (void**)&sync9);
  if (FAILED(hr)) die("this d3d9.dll has no ID3D9VkSharedSync", hr);

  ID3DBlob *code = nullptr, *err = nullptr;
  hr = D3DCompile(kVs, strlen(kVs), "vs", nullptr, nullptr, "main", "vs_3_0", 0, 0, &code, &err);
  if (FAILED(hr)) die(err ? (char*)err->GetBufferPointer() : "vs", hr);
  CHECK(dev->CreateVertexShader((DWORD*)code->GetBufferPointer(), &vs));
  ps.load = makePs(kLoadPs, "load");
  ps.pattern = makePs(kPatternPs, "pattern");
  ps.verify = makePs(kVerifyPs, "verify");
  ps.local = makePs(kLocalPs, "local");
  ps.tone = makePs(opt.hdr ? kPqPs : kTonePs, "tone");
  ps.copy = makePs(kCopyPs, "copy");
  if (opt.mode == "dlaa" || opt.mode == "fg") {
    ps.scene = makePs(kScenePs, "scene");
    ps.sample = makePs(kSampleScenePs, "sample");
  }
  dev->SetRenderState(D3DRS_ZENABLE, FALSE);
  dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
}

// What is shown: 8-bit SDR, or 10-bit PQ as HDR frame generation needs it.
static D3DFORMAT ldrFormat() { return opt.hdr ? D3DFMT_A2B10G10R10 : D3DFMT_A8B8G8R8; }

// --- link to the helper ----------------------------------------------------------------------------
struct Link {
  Shared* sh = nullptr;
  HANDLE map = nullptr, wake = nullptr, process = nullptr, watchdog = nullptr;
  std::string mapName, wakeName;
  struct Set {
    IDirect3DTexture9 *color, *depth, *motion, *output, *final_, *gen[kMaxGen];
  } set[kSets] = {};
  UINT w = 0, h = 0;
  ID3D9VkSharedFence *in = nullptr, *out = nullptr;
  CRITICAL_SECTION lock;
  std::atomic<bool> alive{false}, stopping{false};
  uint64_t queued = 0;        // newest "out" value the GPU has been told to wait for
  double queuedAt = 0;
  std::atomic<int> deaths{0};

  void createShared() {
    InitializeCriticalSection(&lock);
    mapName = "Local\\ipctest-map-" + std::to_string(GetCurrentProcessId());
    wakeName = "Local\\ipctest-wake-" + std::to_string(GetCurrentProcessId());
    map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), mapName.c_str());
    sh = static_cast<Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    wake = CreateEventA(nullptr, FALSE, FALSE, wakeName.c_str());
    memset((void*)sh, 0, sizeof *sh);
    sh->magic = kMagic;
    sh->size = sizeof(Shared);
    sh->parentPid = GetCurrentProcessId();
    sh->work = opt.mode == "verify" || opt.mode == "perf" ? kTransform : 0;
    if (opt.mode == "dlaa" || opt.dlaa) sh->work |= kDlaa;
    if (opt.mode == "fg") sh->work |= kFrameGen;
    sh->waitMode = opt.wait;
    sh->preset = opt.preset;
    sh->badMv = opt.badMv;
    sh->fgMax = opt.gen;
    sh->fgHdr = opt.hdr;
    sh->present = opt.present;
    sh->presentWarm = uint32_t(opt.warm);
    sh->cap = opt.cap > 0 ? opt.cap : 80;
    sh->hold = opt.hold;
    sh->lastFrame = opt.frames;
    sh->delayUs = opt.delayUs;
    watchdog = CreateThread(nullptr, 0, threadEntry<Link, &Link::watch>, this, 0, nullptr);
  }

  void createTextures(UINT nw, UINT nh) {
    w = nw, h = nh;
    for (int s = 0; s < kSets; ++s) {
      auto make = [&](D3DFORMAT f, IDirect3DTexture9** t, uint32_t* handle) {
        if (*t) (*t)->Release();
        HANDLE hh = nullptr;
        CHECK(sync9->CreateSharedTexture(w, h, f, t, &hh));
        *handle = uint32_t(uintptr_t(hh));
      };
      make(D3DFMT_A16B16G16R16F, &set[s].color, &sh->color[s]);
      make(D3DFMT_R32F, &set[s].depth, &sh->depth[s]);
      make(D3DFMT_G16R16F, &set[s].motion, &sh->motion[s]);
      make(D3DFMT_A16B16G16R16F, &set[s].output, &sh->output[s]);
      if (opt.mode == "fg") {
        make(ldrFormat(), &set[s].final_, &sh->finalImage[s]);
        for (int g = 0; g < opt.gen; ++g) make(ldrFormat(), &set[s].gen[g], &sh->generated[s][g]);
      }
    }
  }

  bool startProcess() {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    *strrchr(path, '\\') = 0;
    std::string cmd = std::string("\"") + path + "\\helper64.exe\" " + mapName + " " + wakeName + " \"" + path + "\"";
    // vkd3d-proton's descriptor heap mode: DLSS Frame Generation creates two buffers that its default mode rejects.
    SetEnvironmentVariableA("VKD3D_CONFIG", "descriptor_heap");
    STARTUPINFOA si{sizeof si};
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE f = CreateFileA((opt.log + ".helper").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS, 0, nullptr);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = f;
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(f);
    if (!ok) return logf("cannot start the helper: %lu", GetLastError()), false;
    CloseHandle(pi.hThread);
    process = pi.hProcess;
    return true;
  }

  // Hands the current textures and new fences to the helper and waits for it to open them.
  bool newGeneration(uint64_t firstFrame) {
    EnterCriticalSection(&lock);
    alive = false;  // keeps the watchdog off the fences while they are replaced
    LeaveCriticalSection(&lock);
    if (in) in->Release();
    if (out) out->Release();
    CHECK(sync9->CreateSharedFence(midValue(firstFrame) - 1, &in));
    CHECK(sync9->CreateSharedFence(midValue(firstFrame) - 1, &out));
    auto give = [&](ID3D9VkSharedFence* f, uint32_t* to) {
      HANDLE mine = nullptr, theirs = nullptr;
      CHECK(f->GetSharedHandle(&mine));
      if (!DuplicateHandle(GetCurrentProcess(), mine, process, &theirs, 0, FALSE, DUPLICATE_SAME_ACCESS)) logf("DuplicateHandle: %lu", GetLastError());
      CloseHandle(mine);
      *to = uint32_t(uintptr_t(theirs));
    };
    give(in, &sh->fenceIn);
    give(out, &sh->fenceOut);
    sh->width = w, sh->height = h;
    sh->firstFrame = firstFrame;
    InterlockedExchange64(&sh->published, LONG64(firstFrame) - 1);
    const LONG g = InterlockedIncrement(&sh->generation);
    SetEvent(wake);
    const double until = qpcMs() + 30000;
    while (sh->ack != g) {
      if (sh->ack == -1 || WaitForSingleObject(process, 1) == WAIT_OBJECT_0 || qpcMs() > until) return logf("the helper did not open generation %ld", g), false;
    }
    if (!sh->ackOk) return logf("the helper refused generation %ld", g), false;
    EnterCriticalSection(&lock);
    queued = 0;
    alive = true;
    LeaveCriticalSection(&lock);
    return true;
  }

  // Releases the GPU when the helper dies or stops answering.
  void watch() {
    while (!stopping) {
      Sleep(5);
      if (!alive) continue;
      const bool dead = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
      EnterCriticalSection(&lock);
      if (!alive) {
        LeaveCriticalSection(&lock);
        continue;
      }
      const uint64_t done = out->GetCompletedValue();
      const bool hung = !dead && queued > done && qpcMs() - queuedAt > opt.hangMs;
      if (dead || hung) {
        const double t0 = qpcMs();
        alive = false;
        if (hung) {
          TerminateProcess(process, 9);
          WaitForSingleObject(process, 2000);
        }
        const HRESULT hr = queued > done ? out->SignalCpu(queued) : S_OK;
        ++deaths;
        logf("watchdog: helper %s; fence at %llu, released to %llu (0x%lx), %.2f ms", hung ? "hung, killed" : "gone",
             (unsigned long long)done, (unsigned long long)queued, (unsigned long)hr, qpcMs() - t0);
      }
      LeaveCriticalSection(&lock);
    }
  }

  FramePacket& packet(uint64_t n) { return sh->packet[n % kRing]; }
  void publish(uint64_t n) {
    InterlockedExchange64(&sh->published, LONG64(n));
    SetEvent(wake);
  }
  // Everything recorded so far -> helper -> everything recorded later. False when the helper is gone.
  bool handOff(uint64_t value, bool wait) {
    EnterCriticalSection(&lock);
    const bool ok = alive;
    if (ok) {
      CHECK(sync9->QueueSignal(in, value));
      if (wait) CHECK(sync9->QueueWait(out, value));
      queued = value;
      queuedAt = qpcMs();
    }
    LeaveCriticalSection(&lock);
    return ok;
  }
  void drain(uint64_t value) {
    if (alive) out->WaitCpu(value, 5000);
  }
  int stop() {
    DWORD code = 0;
    if (alive) {
      InterlockedExchange(&sh->quit, 1);
      stopping = true;
      alive = false;
      SetEvent(wake);
      if (WaitForSingleObject(process, 10000) != WAIT_OBJECT_0) {
        logf("helper did not exit, killing it");
        TerminateProcess(process, 9);
        return -1;
      }
      GetExitCodeProcess(process, &code);
    }
    stopping = true;
    WaitForSingleObject(watchdog, 1000);
    return int(code);
  }
};
static Link link_;

// --- scene ----------------------------------------------------------------------------------------
struct V3 {
  double x, y, z;
};
struct Camera {
  V3 pos, right, up, fwd;
};
static const double kFov = 45.0 * 3.14159265358979 / 180.0, kNear = 0.1;

static Camera cameraAt(double t) {
  t *= opt.speed;
  if (opt.still) t = 0;
  const double yaw = 0.25 * sin(t * 0.02), s = sin(yaw), c = cos(yaw);
  return {{0.03 * t - 3.0, 1.5, 0.0}, {c, 0, -s}, {0, 1, 0}, {s, 0, c}};
}
static void ballsAt(double t, float out[4][4]) {
  t *= opt.speed;
  if (opt.still == 1) t = 0;
  for (int i = 0; i < 4; ++i) {
    const double dir = i & 1 ? -1 : 1;
    out[i][0] = float(-4.5 + 3.0 * i + dir * 1.6 * sin(t * 0.03 + i));
    out[i][1] = float(0.9 + 0.25 * i);
    out[i][2] = float(5.0 + 1.7 * i);
    out[i][3] = float(0.55 + 0.1 * i);
  }
}
static void setScene(double t, double tprev, UINT w, UINT h, float jx, float jy) {
  const float f = float(h / 2.0 / tan(kFov / 2));
  const Camera c = cameraAt(t), p = cameraAt(tprev);
  constant(0, float(w), float(h), jx, jy);
  auto cam = [&](int r, const Camera& k) {
    constant(r, float(k.pos.x), float(k.pos.y), float(k.pos.z), f);
    constant(r + 1, float(k.right.x), float(k.right.y), float(k.right.z));
    constant(r + 2, float(k.up.x), float(k.up.y), float(k.up.z));
    constant(r + 3, float(k.fwd.x), float(k.fwd.y), float(k.fwd.z), float(kNear));
  };
  cam(1, c);
  cam(5, p);
  float b[4][4];
  ballsAt(t, b);
  dev->SetPixelShaderConstantF(10, b[0], 4);
  ballsAt(tprev, b);
  dev->SetPixelShaderConstantF(14, b[0], 4);
}

struct M4 {
  double m[4][4];
};
static M4 mul(const M4& a, const M4& b) {
  M4 r{};
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      for (int k = 0; k < 4; ++k) r.m[i][j] += a.m[i][k] * b.m[k][j];
  return r;
}
static M4 inverse(M4 a) {
  M4 r{};
  for (int i = 0; i < 4; ++i) r.m[i][i] = 1;
  for (int c = 0; c < 4; ++c) {
    int p = c;
    for (int i = c; i < 4; ++i)
      if (fabs(a.m[i][c]) > fabs(a.m[p][c])) p = i;
    std::swap(a.m[c], a.m[p]);
    std::swap(r.m[c], r.m[p]);
    const double d = a.m[c][c];
    for (int j = 0; j < 4; ++j) a.m[c][j] /= d, r.m[c][j] /= d;
    for (int i = 0; i < 4; ++i) {
      if (i == c) continue;
      const double k = a.m[i][c];
      for (int j = 0; j < 4; ++j) a.m[i][j] -= k * a.m[c][j], r.m[i][j] -= k * r.m[c][j];
    }
  }
  return r;
}
static M4 viewOf(const Camera& c) {  // row vectors
  auto dot = [](V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
  return {{{c.right.x, c.up.x, c.fwd.x, 0}, {c.right.y, c.up.y, c.fwd.y, 0}, {c.right.z, c.up.z, c.fwd.z, 0},
           {-dot(c.pos, c.right), -dot(c.pos, c.up), -dot(c.pos, c.fwd), 1}}};
}
static void fillPacket(FramePacket& p, uint64_t n, uint64_t start, UINT w, UINT h, float jx, float jy) {
  p.frame = n;
  p.reset = opt.resetAlways || n == start;
  p.fgCount = opt.mode == "fg" ? opt.gen : 0;
  p.jitter[0] = jx * float(opt.jitterSign), p.jitter[1] = jy * float(opt.jitterSign);
  const double f = h / 2.0 / tan(kFov / 2);
  const M4 proj = {{{f / (w / 2.0), 0, 0, 0}, {0, f / (h / 2.0), 0, 0}, {0, 0, 1, 1}, {0, 0, -kNear, 0}}};
  const Camera c = cameraAt(double(n)), q = cameraAt(double(n) - 1);
  const M4 vp = mul(viewOf(c), proj), vpPrev = mul(viewOf(q), proj);
  auto put = [](float* o, const M4& m) {
    for (int i = 0; i < 16; ++i) o[i] = float(m.m[i / 4][i % 4]);
  };
  put(p.viewToClip, proj);
  put(p.clipToView, inverse(proj));
  put(p.clipToPrev, mul(inverse(vp), vpPrev));
  put(p.prevToClip, mul(inverse(vpPrev), vp));
  auto v = [](float* o, V3 a) { o[0] = float(a.x), o[1] = float(a.y), o[2] = float(a.z); };
  v(p.camPos, c.pos), v(p.camRight, c.right), v(p.camUp, c.up), v(p.camFwd, c.fwd);
  p.camNear = float(kNear);
  p.camFov = float(kFov);
}
static float halton(uint64_t i, int b) {
  float f = 1, r = 0;
  for (i = i % 32 + 1; i; i /= b) f /= float(b), r += f * float(i % b);
  return r - 0.5f;
}

// --- readback and pictures ---------------------------------------------------------------------------
static float halfToFloat(uint16_t h) {
  const int e = (h >> 10) & 31, m = h & 1023;
  const float v = e == 0 ? ldexpf(float(m), -24) : e == 31 ? 1e9f : ldexpf(float(m + 1024), e - 25);
  return h & 0x8000 ? -v : v;
}
struct Image {
  UINT w = 0, h = 0;
  std::vector<float> px;  // rgb
};
static void readRaw(IDirect3DTexture9* t, D3DFORMAT f, UINT w, UINT h, void (*row)(void*, UINT, const void*), void* ctx) {
  static IDirect3DSurface9* sys[2] = {};
  static UINT sw[2], sh[2];
  const int k = f != D3DFMT_A16B16G16R16F;
  if (sys[k] && (sw[k] != w || sh[k] != h)) sys[k]->Release(), sys[k] = nullptr;
  if (!sys[k]) {
    CHECK(dev->CreateOffscreenPlainSurface(w, h, f, D3DPOOL_SYSTEMMEM, &sys[k], nullptr));
    sw[k] = w, sh[k] = h;
  }
  CHECK(dev->GetRenderTargetData(surf(t), sys[k]));
  D3DLOCKED_RECT lr;
  CHECK(sys[k]->LockRect(&lr, nullptr, D3DLOCK_READONLY));
  for (UINT y = 0; y < h; ++y) row(ctx, y, static_cast<char*>(lr.pBits) + y * lr.Pitch);
  sys[k]->UnlockRect();
}
static Image readLdr(IDirect3DTexture9* t, UINT w, UINT h) {
  Image im{w, h, std::vector<float>(size_t(w) * h * 3)};
  readRaw(t, ldrFormat(), w, h, [](void* c, UINT y, const void* p) {
    Image& i = *static_cast<Image*>(c);
    const uint8_t* s = static_cast<const uint8_t*>(p);
    if (opt.hdr) {
      const uint32_t* v = static_cast<const uint32_t*>(p);
      for (UINT x = 0; x < i.w; ++x)
        for (int k = 0; k < 3; ++k) i.px[(size_t(y) * i.w + x) * 3 + k] = float((v[x] >> (10 * k)) & 1023) * (255.0f / 1023.0f);
      return;
    }
    for (UINT x = 0; x < i.w; ++x)
      for (int k = 0; k < 3; ++k) i.px[(size_t(y) * i.w + x) * 3 + k] = s[x * 4 + k];
  }, &im);
  return im;
}
static double psnr(const Image& a, const Image& b, UINT border = 16) {
  double s = 0, n = 0;
  for (UINT y = border; y < a.h - border; ++y)
    for (UINT x = border; x < a.w - border; ++x)
      for (int k = 0; k < 3; ++k) {
        const size_t i = (size_t(y) * a.w + x) * 3 + k;
        const double d = a.px[i] - b.px[i];
        s += d * d, n += 1;
      }
  return 10 * log10(255.0 * 255.0 / std::max(s / n, 1e-9));
}
static void savePpm(const Image& im, const std::string& name) {
  FILE* f = fopen(name.c_str(), "wb");
  if (!f) return logf("cannot write %s", name.c_str());
  fprintf(f, "P6\n%u %u\n255\n", im.w, im.h);
  std::vector<uint8_t> b(im.px.size());
  for (size_t i = 0; i < b.size(); ++i) b[i] = uint8_t(std::min(255.0f, std::max(0.0f, im.px[i] + 0.5f)));
  fwrite(b.data(), 1, b.size(), f);
  fclose(f);
}

static IDirect3DTexture9 *accum, *toneTex, *loadTex, *localOut;
static void localTexture(IDirect3DTexture9** t, D3DFORMAT f, UINT w, UINT h) {
  if (*t) (*t)->Release();
  CHECK(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, t, nullptr));
}
static Image toned(IDirect3DTexture9* t, UINT w, UINT h) {
  target(surf(toneTex));
  dev->SetPixelShader(ps.tone);
  tex(0, t);
  quad(w, h);
  tex(0, nullptr);
  return readLdr(toneTex, w, h);
}
// The scene at time t with 256 samples per pixel, spread over one pixel.
static Image reference(double t, UINT w, UINT h) {
  if (!accum) localTexture(&accum, D3DFMT_A32B32G32R32F, w, h);
  target(surf(accum));
  dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1, 0);
  dev->SetPixelShader(ps.sample);
  dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
  dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_ONE);
  dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_ONE);
  constant(18, 1.0f / 256);
  for (int y = 0; y < 16; ++y)
    for (int x = 0; x < 16; ++x) {
      setScene(t, t, w, h, (float(x) + 0.5f) / 16 - 0.5f, (float(y) + 0.5f) / 16 - 0.5f);
      quad(w, h);
    }
  dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
  return toned(accum, w, h);
}

// --- GPU timing -------------------------------------------------------------------------------------
struct Stamp {
  IDirect3DQuery9* q[4] = {};
  IDirect3DQuery9* occ = nullptr;
  uint64_t frame = 0;
  bool viaHelper = false;
  double presentCall = 0;
};
static Stamp stamps[32];
static double g_tickNs = 1;
static void stamp(Stamp& s, int i) { s.q[i]->Issue(D3DISSUE_END); }
static uint64_t readStamp(IDirect3DQuery9* q) {
  UINT64 v = 0;
  while (q->GetData(&v, sizeof v, D3DGETDATA_FLUSH) == S_FALSE) Sleep(0);
  return uint64_t(double(v) * g_tickNs);
}

// --- presenting generated and real frames in turn -----------------------------------------------------
struct Presenter {
  HANDLE thread = nullptr, work = nullptr, done = nullptr;
  std::atomic<uint64_t> submitted{0}, presented{0};
  std::atomic<bool> quit{false};
  double lastDue = 0, interval = 12;
  double arrival[kRing] = {};
  struct Shown {
    uint64_t frame;
    int index;  // 0 real, 1.. generated
    double due, call, ret, readyWait, held;
    uint64_t gpu;
  };
  std::vector<Shown> shown;
  std::vector<IDirect3DQuery9*> queries;

  void start() {
    work = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    queries.resize(64);
    for (auto& q : queries) CHECK(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q));
    thread = CreateThread(nullptr, 0, threadEntry<Presenter, &Presenter::run>, this, 0, nullptr);
    SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL);
  }
  void show(IDirect3DTexture9* t, uint64_t frame, int index, double due, double readyWait) {
    waitUntil(due);
    IDirect3DSurface9* bb = nullptr;
    Shown s{frame, index, due, qpcMs(), 0, readyWait, 0, 0};
    s.held = s.call - arrival[frame % kRing];
    CHECK(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb));
    CHECK(dev->StretchRect(surf(t), nullptr, bb, nullptr, D3DTEXF_NONE));
    bb->Release();
    IDirect3DQuery9* q = queries[shown.size() % queries.size()];
    if (shown.size() >= queries.size()) shown[shown.size() - queries.size()].gpu = readStamp(q);
    q->Issue(D3DISSUE_END);
    dev->Present(nullptr, nullptr, nullptr, nullptr);
    s.ret = qpcMs();
    shown.push_back(s);
  }
  void run() {
    for (uint64_t n = 1;; ++n) {
      while (submitted < n) {
        if (quit) return;
        WaitForSingleObject(work, 50);
      }
      Link::Set& s = link_.set[n % kSets];
      const double t0 = qpcMs();
      const bool have = link_.alive && link_.out->WaitCpu(endValue(n), 1000) == S_OK && link_.alive;
      const double waited = qpcMs() - t0;
      if (n > 2) {
        const double d = arrival[n % kRing] - arrival[(n - 1) % kRing];
        if (d < 100) interval += (d - interval) * 0.05;
      }
      const double step = (opt.cap > 0 ? 1000.0 / opt.cap : interval * 0.985) / (opt.gen + 1);
      // The first picture of this frame should appear `hold` ms after the frame was submitted: long enough for
      // the GPU to finish it. Move there slowly, so that one late frame does not disturb the rhythm.
      const double error = arrival[n % kRing] + opt.hold - (lastDue + step);
      lastDue += fabs(error) > 40 ? error : std::max(-0.04 * step, std::min(0.04 * step, 0.1 * error));
      if (have)
        for (int g = 0; g < opt.gen; ++g) {
          lastDue = std::max(lastDue + step, qpcMs());
          show(s.gen[g], n, g + 1, lastDue, waited);
        }
      lastDue = std::max(lastDue + step, qpcMs());
      show(s.final_, n, 0, lastDue, 0);
      presented = n;
      SetEvent(done);
    }
  }
};
static Presenter presenter;

static void parse(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i], k = a.substr(0, a.find('=')), v = a.find('=') == std::string::npos ? "1" : a.substr(a.find('=') + 1);
    auto n = [&] { return atoi(v.c_str()); };
    if (k == "mode") opt.mode = v;
    else if (k == "w") opt.w = n();
    else if (k == "h") opt.h = n();
    else if (k == "frames") opt.frames = n();
    else if (k == "warm") opt.warm = n();
    else if (k == "helper") opt.helper = n();
    else if (k == "wait") opt.wait = v == "cpu" ? kWaitCpu : kWaitGpu;
    else if (k == "early") opt.early = n();
    else if (k == "latency") opt.latency = n();
    else if (k == "pre") opt.pre = n();
    else if (k == "post") opt.post = n();
    else if (k == "resize") opt.resize = n();
    else if (k == "restart") opt.restart = n();
    else if (k == "fault") opt.fault = v == "crash" ? kCrash : v == "exit" ? kExit : kHang;
    else if (k == "faultframe") opt.faultFrame = n();
    else if (k == "break") opt.breakIt = n();
    else if (k == "badmv") opt.badMv = n();
    else if (k == "nojitter") opt.noJitter = n();
    else if (k == "reset") opt.resetAlways = n();
    else if (k == "jittersign") opt.jitterSign = n();
    else if (k == "delay") opt.delayUs = n();
    else if (k == "preset") opt.preset = n();
    else if (k == "gen") opt.gen = std::min(n(), kMaxGen);
    else if (k == "cpucheck") opt.cpuCheck = n();
    else if (k == "hdr") opt.hdr = n();
    else if (k == "present") opt.present = v == "helper" ? 1 : v == "helper-compute" ? 2 : v == "helper-early" ? 3 : 0;
    else if (k == "hangms") opt.hangMs = atof(v.c_str());
    else if (k == "hold") opt.hold = atof(v.c_str());
    else if (k == "dlaa") opt.dlaa = n();
    else if (k == "still") opt.still = n();
    else if (k == "cap") opt.cap = atof(v.c_str());
    else if (k == "speed") opt.speed = atof(v.c_str());
    else if (k == "log") opt.log = v;
    else if (k == "dump") opt.dump = v;
    else if (k == "csv") opt.csv = v;
    else printf("unknown option %s\n", k.c_str()), exit(2);
  }
}

int main(int argc, char** argv) {
  parse(argc, argv);
  g_log = fopen(opt.log.c_str(), "w");
  DeleteFileA((opt.log + ".helper").c_str());
  std::string line;
  for (int i = 1; i < argc; ++i) line += std::string(" ") + argv[i];
  logf("options:%s", line.c_str());
  timeBeginPeriod(1);
  createDevice();
  const bool scene = opt.mode == "dlaa" || opt.mode == "fg", verify = opt.mode == "verify", fg = opt.mode == "fg";
  const bool useHelper = opt.helper != 0;
  {
    IDirect3DQuery9* f = nullptr;
    UINT64 hz = 1000000000;
    CHECK(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &f));
    f->Issue(D3DISSUE_END);
    while (f->GetData(&hz, sizeof hz, D3DGETDATA_FLUSH) == S_FALSE) {}
    g_tickNs = 1e9 / double(hz);
    logf("D3D9 timestamp tick %.3f ns", g_tickNs);
  }
  for (auto& s : stamps) {
    for (auto& q : s.q) CHECK(dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q));
    CHECK(dev->CreateQuery(D3DQUERYTYPE_OCCLUSION, &s.occ));
  }
  UINT W = opt.w, H = opt.h;
  link_.createShared();
  link_.createTextures(W, H);
  if (opt.fault) link_.sh->fault = opt.fault, link_.sh->faultFrame = opt.faultFrame;
  if (useHelper && (!link_.startProcess() || !link_.newGeneration(1))) die("helper start", E_FAIL);
  localTexture(&loadTex, D3DFMT_A16B16G16R16F, W, H);
  localTexture(&toneTex, ldrFormat(), W, H);
  localTexture(&localOut, D3DFMT_A16B16G16R16F, W, H);
  if (fg && !opt.present) presenter.start();
  if (fg && opt.present) FreeConsole(), ShowWindow(g_wnd, SW_HIDE);  // the helper's window takes its place

  Dist gap, helperBusy, idle, go, back, frameMs, gpuFrame, signalCpu, endBusy;
  uint64_t checked = 0, wrongFrames = 0, wrongPixels = 0, viaHelper = 0, without = 0, cpuBad = 0, cpuChecked = 0, resizes = 0, restarts = 0;
  double last = 0, cpu0 = 0, proc0 = 0, wall0 = 0, helper0 = 0;
  uint64_t genStart = 1;
  FILE* csv = opt.csv.empty() ? nullptr : fopen(opt.csv.c_str(), "w");
  if (csv) fprintf(csv, "frame,frame_ms,gap_us,helper_us,idle_us,go_us,back_us,end_us\n");
  double stallMax = 0;

  auto load = [&](int n, uint64_t frame) {
    if (!n) return;
    target(surf(loadTex));
    dev->SetPixelShader(ps.load);
    constant(1, float(frame % 97) * 0.01f, 0.3f, 0.1f, 0.7f);
    for (int i = 0; i < n; ++i) quad(W, H);
  };
  auto finish = [&](Stamp& s) {
    if (!s.frame) return;
    if (verify) {
      DWORD good = 0;
      while (s.occ->GetData(&good, sizeof good, D3DGETDATA_FLUSH) == S_FALSE) Sleep(0);
      ++checked;
      // Resizing changes W and H only after everything has been collected.
      if (good != W * H) {
        if (wrongFrames < 5) logf("frame %llu: %lu of %u pixels right", (unsigned long long)s.frame, good, W * H);
        ++wrongFrames, wrongPixels += W * H - good;
      }
    }
    if (s.frame > opt.warm) {
      uint64_t t[4];
      for (int i = 0; i < 4; ++i) t[i] = readStamp(s.q[i]);
      const double g = double(int64_t(t[2] - t[1])) / 1e6;
      gpuFrame.add(double(int64_t(t[3] - t[0])) / 1e6);
      gap.add(g);
      const FrameStats st = link_.sh->stats[s.frame % kRing];
      if (s.viaHelper && st.frame == s.frame) {
        const double busy = double(int64_t(st.midEnd - st.midStart)) / 1e6;
        helperBusy.add(busy);
        idle.add(g - busy);
        go.add(double(int64_t(st.midStart - t[1])) / 1e6);
        back.add(double(int64_t(t[2] - st.midEnd)) / 1e6);
        if (st.endEnd) endBusy.add(double(int64_t(st.endEnd - st.endStart)) / 1e6);
        if (csv)
          fprintf(csv, "%llu,%.4f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n", (unsigned long long)s.frame, s.presentCall, g * 1e3, busy * 1e3,
                  (g - busy) * 1e3, double(int64_t(st.midStart - t[1])) / 1e3, double(int64_t(t[2] - st.midEnd)) / 1e3,
                  st.endEnd ? double(int64_t(st.endEnd - st.endStart)) / 1e3 : 0.0);
      } else if (st.frame == s.frame && st.endEnd) {
        endBusy.add(double(int64_t(st.endEnd - st.endStart)) / 1e6);
      } else if (csv) {
        fprintf(csv, "%llu,%.4f,%.2f,,,,,\n", (unsigned long long)s.frame, s.presentCall, g * 1e3);
      }
    }
    s.frame = 0;
  };

  double nextStart = 0;
  Image keepReal;
  for (uint64_t n = 1; n <= opt.frames; ++n) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);

    if (opt.restart && useHelper && !link_.alive) {
      // A new process, new fences, the same textures.
      logf("restarting the helper before frame %llu", (unsigned long long)n);
      link_.sh->fault = 0;
      InterlockedExchange(&link_.sh->ack, 0);
      if (link_.startProcess() && link_.newGeneration(n)) ++restarts, genStart = n;
      last = 0;
    }
    if (opt.resize && n > 1 && (n - 1) % opt.resize == 0) {
      if (useHelper) link_.drain(midValue(n - 1));
      for (auto& s : stamps) finish(s);
      static const UINT sizes[][2] = {{5120, 1440}, {2560, 1440}, {3440, 1440}, {1920, 1080}, {3840, 2160}};
      const UINT* z = sizes[(n - 1) / opt.resize % 5];
      W = z[0], H = z[1];
      for (int i = 0; i < 4; ++i) dev->SetTexture(i, nullptr);
      IDirect3DSurface9* bb = nullptr;
      dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
      target(bb);
      bb->Release();
      link_.createTextures(W, H);
      localTexture(&loadTex, D3DFMT_A16B16G16R16F, W, H);
      localTexture(&localOut, D3DFMT_A16B16G16R16F, W, H);
      if (useHelper && link_.alive && !link_.newGeneration(n)) die("resize", E_FAIL);
      genStart = n;
      ++resizes;
      last = 0;
    }
    if (fg) {
      if (opt.present) {
        while (link_.alive && uint64_t(link_.sh->presented) + kSets < n) Sleep(0);
      } else {
        while (presenter.presented + kSets < n) WaitForSingleObject(presenter.done, 50);
      }
      if (opt.cap > 0) {
        nextStart = std::max(nextStart + 1000.0 / opt.cap, qpcMs() - 1);
        waitUntil(nextStart);
      }
    }
    Stamp& st = stamps[n % 32];
    finish(st);
    if (n == opt.warm + 1) {
      cpu0 = cpuMs(GetCurrentThread(), true), proc0 = cpuMs(GetCurrentProcess(), false), wall0 = qpcMs();
      helper0 = double(link_.sh->helperCpu100ns) / 1e4;
    }
    const float jx = scene && !opt.noJitter ? halton(n, 2) : 0, jy = scene && !opt.noJitter ? halton(n, 3) : 0;
    Link::Set& s = link_.set[n % kSets];
    fillPacket(link_.packet(n), n, genStart, W, H, jx, jy);
    if (useHelper && opt.early) link_.publish(n);

    CHECK(dev->BeginScene());
    stamp(st, 0);
    load(opt.pre, n);
    target(surf(s.color), surf(s.depth), surf(s.motion));
    if (scene) {
      setScene(double(n), double(n) - 1, W, H, jx, jy);
      dev->SetPixelShader(ps.scene);
    } else {
      constant(0, float(W), float(H));
      constant(1, float(n % 1024));
      dev->SetPixelShader(ps.pattern);
    }
    quad(W, H);
    target(surf(loadTex));
    stamp(st, 1);
    bool helped = false;
    const bool mid = !fg || opt.dlaa;
    if (useHelper && !opt.early) link_.publish(n);
    if (useHelper && mid) {
      const double t0 = qpcMs();
      helped = link_.handOff(midValue(n), true);
      if (n > opt.warm) signalCpu.add(qpcMs() - t0);
    }
    IDirect3DTexture9* result = s.output;
    if (!helped && !scene) {
      target(surf(localOut));
      dev->SetPixelShader(ps.local);
      constant(1, float(n % 1024));
      tex(0, s.color), tex(1, s.depth), tex(2, s.motion);
      quad(W, H);
      tex(1, nullptr), tex(2, nullptr);
      result = localOut;
    } else if (!helped || !mid) {
      result = s.color;
    }
    helped ? ++viaHelper : ++without;
    stamp(st, 2);
    st.frame = n;
    st.viaHelper = helped;
    load(opt.post, n + 31);

    IDirect3DSurface9* bb = nullptr;
    if (fg) {
      target(surf(s.final_));
    } else {
      CHECK(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb));
      target(opt.resize ? surf(loadTex) : bb);
    }
    tex(0, result);
    if (verify) {
      dev->SetPixelShader(ps.verify);
      constant(0, float(W), float(H));
      constant(1, float((n + (opt.breakIt ? 1 : 0)) % 1024));
      st.occ->Issue(D3DISSUE_BEGIN);
      quad(W, H);
      st.occ->Issue(D3DISSUE_END);
    } else {
      dev->SetPixelShader(scene ? ps.tone : ps.copy);
      quad(W, H);
    }
    tex(0, nullptr);
    if (bb) bb->Release();
    stamp(st, 3);
    CHECK(dev->EndScene());

    if (verify && opt.cpuCheck && n % opt.cpuCheck == 0) {
      struct C { UINT w; double n; uint64_t bad; } c{W, double(n % 1024), 0};
      readRaw(result, D3DFMT_A16B16G16R16F, W, H, [](void* p, UINT y, const void* row) {
        C& c = *static_cast<C*>(p);
        const uint16_t* v = static_cast<const uint16_t*>(row);
        auto wrap = [](double a, double m) { return a - m * floor(a / m); };
        for (UINT x = 0; x < c.w; ++x) {
          const double d = wrap(7.0 * x + 3.0 * y + c.n, 4096);
          const double e[4] = {wrap(x + 3.0 * y + 7 * c.n, 1024) + wrap(x + c.n, 512) - 256, wrap(5.0 * x + y + c.n, 1024) + wrap(d, 512),
                               wrap(y + 11 * c.n, 512) * 2 + wrap(y + 2 * c.n, 512) - 256, c.n};
          for (int k = 0; k < 4; ++k)
            if (halfToFloat(v[x * 4 + k]) != float(e[k])) { ++c.bad; break; }
        }
      }, &c);
      ++cpuChecked;
      cpuBad += c.bad;
      if (c.bad) logf("frame %llu: CPU check found %llu wrong pixels", (unsigned long long)n, (unsigned long long)c.bad);
      last = 0;
    }

    if (fg) {
      // Real and generated frames are presented by the other thread.
      if (!link_.handOff(endValue(n), false) && useHelper && n == 1) die("hand-off", E_FAIL);
      presenter.arrival[n % kRing] = link_.sh->arrival[n % kRing] = qpcMs();
      link_.sh->stats[n % kRing].endStart = link_.sh->stats[n % kRing].endEnd = 0;
      presenter.submitted = n;
      if (!opt.present) SetEvent(presenter.work);
    } else {
      HRESULT hr = dev->Present(nullptr, nullptr, nullptr, nullptr);
      if (FAILED(hr)) die("Present", hr);
    }
    const double now = qpcMs();
    if (last > 0 && n > opt.warm + 1) frameMs.add(now - last);
    if (last > 0 && n > 20) stallMax = std::max(stallMax, now - last);
    st.presentCall = last > 0 ? now - last : 0;
    last = now;

    // Pictures and picture quality, taken from the last frames.
    if (scene && !opt.dump.empty()) {
      if (fg && n == opt.frames - 1) {
        while (opt.present ? uint64_t(link_.sh->presented) < n && link_.alive : presenter.presented < n) Sleep(1);
        keepReal = readLdr(s.final_, W, H);
      }
      if (fg && n == opt.frames) {
        while (opt.present ? uint64_t(link_.sh->presented) < n && link_.alive : presenter.presented < n) Sleep(1);
        Image real = readLdr(s.final_, W, H);
        savePpm(keepReal, opt.dump + "-real0.ppm");
        savePpm(real, opt.dump + "-real1.ppm");
        for (int g = 0; g < opt.gen; ++g) {
          Image gen = readLdr(s.gen[g], W, H);
          const double t = double(n) - 1 + double(g + 1) / (opt.gen + 1);
          Image truth = reference(t, W, H), blend = keepReal;
          for (size_t i = 0; i < blend.px.size(); ++i) blend.px[i] += (real.px[i] - blend.px[i]) * float(g + 1) / float(opt.gen + 1);
          logf("generated %d of %d against the true picture at that moment: PSNR %.2f dB  (previous real frame %.2f, next real frame %.2f, plain blend %.2f)",
               g + 1, opt.gen, psnr(gen, truth), psnr(keepReal, truth), psnr(real, truth), psnr(blend, truth));
          savePpm(gen, opt.dump + "-gen" + std::to_string(g + 1) + ".ppm");
          savePpm(truth, opt.dump + "-truth" + std::to_string(g + 1) + ".ppm");
        }
      }
      if (!fg && (n == opt.frames || n == 1 || n == 2 || n == 4 || n == 8 || n == 16 || n == 32 || n == 64)) {
        link_.drain(midValue(n));
        Image out = toned(result, W, H), raw = toned(s.color, W, H), ref = reference(double(n), W, H);
        logf("frame %llu: PSNR against 256 samples per pixel: one sample %.2f dB, result %.2f dB", (unsigned long long)n, psnr(raw, ref), psnr(out, ref));
        if (n == opt.frames) {
          savePpm(out, opt.dump + "-result.ppm");
          savePpm(raw, opt.dump + "-raw.ppm");
          savePpm(ref, opt.dump + "-ref.ppm");
        }
        last = 0;
      }
    }
  }
  const double wall = qpcMs() - wall0, cpu = cpuMs(GetCurrentThread(), true) - cpu0, proc = cpuMs(GetCurrentProcess(), false) - proc0;
  const double count = double(opt.frames - opt.warm);
  if (useHelper) link_.drain(fg ? endValue(opt.frames) : midValue(opt.frames));
  if (fg && opt.present) {
    while (link_.alive && uint64_t(link_.sh->presented) < opt.frames) Sleep(1);
  } else if (fg) {
    while (presenter.presented < opt.frames) WaitForSingleObject(presenter.done, 50);
    presenter.quit = true;
    WaitForSingleObject(presenter.thread, 1000);
  }
  const double helperCpu = double(link_.sh->helperCpu100ns) / 1e4 - helper0;
  const int rc = useHelper ? link_.stop() : 0;
  for (uint64_t n = opt.frames - 31 > opt.frames ? 1 : opt.frames - 31; n <= opt.frames; ++n) finish(stamps[n % 32]);
  if (csv) fclose(csv);

  logf("frames %llu: through the helper %llu, without %llu; helper exit code %d, deaths %d, restarts %llu, resizes %llu; longest frame %.1f ms",
       (unsigned long long)opt.frames, (unsigned long long)viaHelper, (unsigned long long)without, rc, int(link_.deaths),
       (unsigned long long)restarts, (unsigned long long)resizes, stallMax);
  if (verify)
    logf("VERIFY %s: %llu frames checked on the GPU, %llu wrong (%llu pixels); %llu frames checked on the CPU, %llu wrong pixels",
         wrongFrames || cpuBad ? "FAILED" : "PASSED", (unsigned long long)checked, (unsigned long long)wrongFrames,
         (unsigned long long)wrongPixels, (unsigned long long)cpuChecked, (unsigned long long)cpuBad);
  if (count > 10) {
    logf("frame time ms        %s", frameMs.str().c_str());
    logf("GPU frame ms         %s", gpuFrame.str().c_str());
    logf("middle gap ms        %s", gap.str().c_str());
    if (!helperBusy.v.empty()) {
      logf("helper GPU ms        %s", helperBusy.str().c_str());
      logf("added GPU idle ms    %s", idle.str().c_str());
      logf("  program -> helper  %s", go.str().c_str());
      logf("  helper -> program  %s", back.str().c_str());
      logf("hand-off call ms     %s", signalCpu.str().c_str());
    }
    if (!endBusy.v.empty()) logf("frame gen GPU ms     %s", endBusy.str().c_str());
    logf("CPU per frame ms: render thread %.3f, program %.3f, helper %.3f; %.1f rendered frames/s", cpu / count, proc / count, helperCpu / count,
         1000.0 * count / wall);
  }
  if (fg && !opt.present) {
    Dist call, gpu, late, ready, held;
    auto& v = presenter.shown;
    for (size_t i = opt.warm * (opt.gen + 1) + 1; i + presenter.queries.size() < v.size(); ++i) {
      call.add(v[i].call - v[i - 1].call);
      gpu.add(double(int64_t(v[i].gpu - v[i - 1].gpu)) / 1e6);
      late.add(v[i].call - v[i].due);
      if (v[i].index == 1) ready.add(v[i].readyWait);
      if (v[i].index == 0) held.add(v[i].held);
    }
    double sd = 0, sdg = 0;
    for (double x : call.v) sd += (x - call.mean()) * (x - call.mean());
    for (double x : gpu.v) sdg += (x - gpu.mean()) * (x - gpu.mean());
    logf("presents: %.1f/s", 1000.0 / call.mean());
    logf("present interval ms  %s  sd %.3f", call.str().c_str(), sqrt(sd / double(call.v.size())));
    logf("picture ready on GPU %s  sd %.3f", gpu.str().c_str(), sqrt(sdg / double(gpu.v.size())));
    logf("real frame held ms   %s", held.str().c_str());
    logf("wait for generation  %s", ready.str().c_str());
  }
  logf("END");
  TerminateProcess(GetCurrentProcess(), wrongFrames || cpuBad ? 3 : 0);
}
