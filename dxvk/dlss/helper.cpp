// pulse-dlss.exe: runs DLSS for a 32-bit game, which cannot load it itself.
//
// The game's d3d9.dll starts it, shares images and two fences with it, and sends one job per
// picture. The GPU does all the waiting in both processes. See d3d9_pulse_proto.h.
//   pulse-dlss.exe <file mapping name> <event name>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan.h>
#include <stdarg.h>
#include <stdio.h>

#include <string>

#include "d3d9_pulse_proto.h"
#include "ngx.h"

// vkd3d-proton's public interop interface (include/vkd3d_device_vkd3d_ext.idl).
MIDL_INTERFACE("39da4e09-bd1c-4198-9fae-86bbe3be41fd")
ID3D12DXVKInteropDevice : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE GetDXGIAdapter(REFIID, void**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetInstanceExtensions(UINT*, const char**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceExtensions(UINT*, const char**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFeatures(const VkPhysicalDeviceFeatures2**) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetVulkanHandles(VkInstance*, VkPhysicalDevice*, VkDevice*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetVulkanQueueInfo(ID3D12CommandQueue*, VkQueue*, UINT32*) = 0;
  virtual void STDMETHODCALLTYPE GetVulkanImageLayout(ID3D12Resource*, D3D12_RESOURCE_STATES, VkImageLayout*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetVulkanResourceInfo(ID3D12Resource*, UINT64*, UINT64*) = 0;
  virtual HRESULT STDMETHODCALLTYPE LockCommandQueue(ID3D12CommandQueue*) = 0;
  virtual HRESULT STDMETHODCALLTYPE UnlockCommandQueue(ID3D12CommandQueue*) = 0;
};
__CRT_UUID_DECL(ID3D12DXVKInteropDevice, 0x39da4e09, 0xbd1c, 0x4198, 0x9f, 0xae, 0x86, 0xbb, 0xe3, 0xbe, 0x41, 0xfd)

static FILE* logFile = nullptr;
static void logf(const char* fmt, ...) {
  if (!logFile) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  fprintf(logFile, "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  va_list a;
  va_start(a, fmt);
  vfprintf(logFile, fmt, a);
  va_end(a);
  fputc('\n', logFile);
  fflush(logFile);
}

// The driver takes everything back when a process ends. Tearing DLSS down first only adds ways to hang.
[[noreturn]] static void leave(UINT code) {
  TerminateProcess(GetCurrentProcess(), code);
  for (;;) Sleep(1000);
}
static LONG WINAPI onCrash(EXCEPTION_POINTERS* e) {
  logf("crashed: 0x%08lx at %p", e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress);
  leave(9);
}

#define CHECK(x)                                                                \
  do {                                                                          \
    HRESULT hr_ = (x);                                                          \
    if (FAILED(hr_)) {                                                          \
      logf("failed: %s -> 0x%08lx (line %d)", #x, (unsigned long)hr_, __LINE__); \
      return false;                                                             \
    }                                                                           \
  } while (0)

template <typename T> void drop(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

struct Helper {
  static constexpr int kSlots = 8;

  PulseShared* sh = nullptr;
  std::wstring folder;
  HANDLE wake = nullptr;

  ID3D12Device* dev = nullptr;
  ID3D12CommandQueue* q = nullptr;
  ID3D12GraphicsCommandList* cl = nullptr;
  struct Slot {
    ID3D12CommandAllocator* alloc;
    uint64_t busyUntil;
    bool timed;
  } slots[kSlots] = {};
  int slot = 0;
  ID3D12Fence* idle = nullptr;
  uint64_t idleValue = 0;
  ID3D12QueryHeap* times = nullptr;
  ID3D12Resource* timesBuffer = nullptr;
  uint64_t* timesMap = nullptr;
  double tickMicros = 1;

  // Vulkan side of the same queue. The fences are plain Vulkan timeline semaphores, because
  // Proton's emulation of shared D3D12 fences only works inside one process.
  ID3D12DXVKInteropDevice* interop = nullptr;
  VkDevice vkDev = VK_NULL_HANDLE;
  VkQueue vkQueue = VK_NULL_HANDLE;
  PFN_vkQueueSubmit2 vkSubmit = nullptr;
  PFN_vkCreateSemaphore vkCreateSem = nullptr;
  PFN_vkDestroySemaphore vkDestroySem = nullptr;
  PFN_vkImportSemaphoreWin32HandleKHR vkImportSem = nullptr;
  VkSemaphore in = VK_NULL_HANDLE, out = VK_NULL_HANDLE;

  Ngx ngx;
  // Each view has a DLSS feature of its own, because that is what holds the history.
  struct View {
    ID3D12Resource *color, *depth, *motion, *output;
    UINT width, height;
    NgxParams params;
    NVSDK_NGX_Handle* feature;
    bool first;
  } views[PulseMaxViews] = {};

  bool init() {
    IDXGIFactory4* factory = nullptr;
    CHECK(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&factory));
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
      DXGI_ADAPTER_DESC1 d;
      adapter->GetDesc1(&d);
      if (d.VendorId == 0x10de) {
        logf("adapter: %ls", d.Description);
        break;
      }
      drop(adapter);
    }
    if (!adapter) return logf("no NVIDIA adapter"), false;
    CHECK(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), (void**)&dev));
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q));
    for (auto& s : slots)
      CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&s.alloc));
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slots[0].alloc, nullptr,
                                 __uuidof(ID3D12GraphicsCommandList), (void**)&cl));
    CHECK(cl->Close());
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&idle));

    D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kSlots, 0};
    CHECK(dev->CreateQueryHeap(&qh, __uuidof(ID3D12QueryHeap), (void**)&times));
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 2 * kSlots * 8;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                       __uuidof(ID3D12Resource), (void**)&timesBuffer));
    CHECK(timesBuffer->Map(0, nullptr, (void**)&timesMap));
    UINT64 frequency = 1;
    q->GetTimestampFrequency(&frequency);
    tickMicros = 1e6 / double(frequency);

    CHECK(dev->QueryInterface(__uuidof(ID3D12DXVKInteropDevice), (void**)&interop));
    VkInstance instance;
    VkPhysicalDevice physical;
    UINT32 family;
    CHECK(interop->GetVulkanHandles(&instance, &physical, &vkDev));
    CHECK(interop->GetVulkanQueueInfo(q, &vkQueue, &family));
    HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
    auto address = vk ? (PFN_vkGetDeviceProcAddr)(void*)GetProcAddress(vk, "vkGetDeviceProcAddr") : nullptr;
    if (!address) return logf("no Vulkan loader"), false;
    vkSubmit = (PFN_vkQueueSubmit2)address(vkDev, "vkQueueSubmit2");
    vkCreateSem = (PFN_vkCreateSemaphore)address(vkDev, "vkCreateSemaphore");
    vkDestroySem = (PFN_vkDestroySemaphore)address(vkDev, "vkDestroySemaphore");
    vkImportSem = (PFN_vkImportSemaphoreWin32HandleKHR)address(vkDev, "vkImportSemaphoreWin32HandleKHR");
    if (!vkSubmit || !vkCreateSem || !vkDestroySem || !vkImportSem) return logf("missing Vulkan functions"), false;

    if (GetFileAttributesW((folder + L"\\nvngx_dlss.dll").c_str()) == INVALID_FILE_ATTRIBUTES)
      return logf("nvngx_dlss.dll is not beside this program"), false;
    NVSDK_NGX_Result r{};
    if (!ngx.load(dev, folder, &r)) return logf("NVIDIA's NGX did not start: 0x%x", r), false;
    NgxParams caps;
    if (NVSDK_NGX_FAILED(ngx.caps(&caps.p)) || caps.geti(NVSDK_NGX_Parameter_SuperSampling_Available) != 1)
      return logf("DLSS is not available with this card or driver"), false;
    return true;
  }

  void waitFor(uint64_t value) {
    if (idle->GetCompletedValue() < value)
      idle->SetEventOnCompletion(value, nullptr);  // no event: returns when it is reached
  }

  void begin() {
    slot = (slot + 1) % kSlots;
    Slot& s = slots[slot];
    waitFor(s.busyUntil);
    if (s.timed) InterlockedExchange(&sh->gpuMicros, LONG(double(timesMap[2 * slot + 1] - timesMap[2 * slot]) * tickMicros));
    s.timed = false;
    s.alloc->Reset();
    cl->Reset(s.alloc, nullptr);
  }

  void execute() {
    HRESULT hr = cl->Close();
    if (FAILED(hr)) logf("Close -> 0x%08lx", (unsigned long)hr);
    ID3D12CommandList* l[] = {cl};
    q->ExecuteCommandLists(1, l);
  }

  void finish() {
    slots[slot].busyUntil = ++idleValue;
    q->Signal(idle, idleValue);
  }

  // A Vulkan submission on the D3D12 queue, in order with ExecuteCommandLists. A wait holds back
  // everything submitted later; a signal follows everything submitted earlier.
  void semaphore(VkSemaphore sem, uint64_t value, bool wait) {
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    w.semaphore = sem;
    w.value = value;
    w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    (wait ? si.waitSemaphoreInfoCount : si.signalSemaphoreInfoCount) = 1;
    (wait ? si.pWaitSemaphoreInfos : si.pSignalSemaphoreInfos) = &w;
    interop->LockCommandQueue(q);
    const VkResult vr = vkSubmit(vkQueue, 1, &si, VK_NULL_HANDLE);
    interop->UnlockCommandQueue(q);
    if (vr) {
      logf("%s %llu: vkQueueSubmit2 -> %d, leaving", wait ? "wait" : "signal", (unsigned long long)value, vr);
      leave(4);
    }
  }

  void releaseGeneration() {
    for (auto& v : views) {
      if (v.feature) ngx.release(v.feature);
      v.feature = nullptr;
      drop(v.color), drop(v.depth), drop(v.motion), drop(v.output);
      v.width = v.height = 0;
    }
    for (VkSemaphore* s : {&in, &out}) {
      if (*s) vkDestroySem(vkDev, *s, nullptr);
      *s = VK_NULL_HANDLE;
    }
  }

  bool openGeneration() {
    waitFor(idleValue);
    releaseGeneration();

    auto import = [&](uint32_t handle, VkSemaphore* sem) {
      VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
      t.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
      VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
      VkResult vr = vkCreateSem(vkDev, &ci, nullptr, sem);
      VkImportSemaphoreWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
      ii.semaphore = *sem;
      ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
      ii.handle = HANDLE(uintptr_t(handle));
      if (!vr) vr = vkImportSem(vkDev, &ii);
      CloseHandle(ii.handle);
      if (vr) logf("cannot open a fence: %d", vr);
      return !vr;
    };
    const bool fences[] = {import(sh->fenceIn, &in), import(sh->fenceOut, &out)};
    if (!fences[0] || !fences[1]) return false;

    for (uint32_t i = 0; i < PulseMaxViews; ++i) {
      const PulseViewImages& p = sh->view[i];
      if (!p.width) continue;
      View& v = views[i];
      auto open = [&](uint32_t handle, ID3D12Resource** r, const char* what) {
        HRESULT hr = dev->OpenSharedHandle(HANDLE(uintptr_t(handle)), __uuidof(ID3D12Resource), (void**)r);
        if (FAILED(hr)) logf("cannot open the %s image of view %u: 0x%08lx", what, i, (unsigned long)hr);
        return SUCCEEDED(hr);
      };
      if (!open(p.color, &v.color, "colour") || !open(p.depth, &v.depth, "depth") ||
          !open(p.motion, &v.motion, "motion") || !open(p.output, &v.output, "output"))
        return false;
      v.width = p.width, v.height = p.height;
      if (!createFeature(v)) return false;
    }
    return true;
  }

  bool createFeature(View& v) {
    if (!v.params.p && NVSDK_NGX_FAILED(ngx.alloc(&v.params.p))) return logf("no NGX parameters"), false;
    NgxParams& p = v.params;
    p.reset();
    p.ui(NVSDK_NGX_Parameter_CreationNodeMask, 1);
    p.ui(NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
    p.ui(NVSDK_NGX_Parameter_Width, v.width);
    p.ui(NVSDK_NGX_Parameter_Height, v.height);
    p.ui(NVSDK_NGX_Parameter_OutWidth, v.width);
    p.ui(NVSDK_NGX_Parameter_OutHeight, v.height);
    p.i(NVSDK_NGX_Parameter_PerfQualityValue, NVSDK_NGX_PerfQuality_Value_DLAA);
    p.i(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
        NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
            (sh->linear ? NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure : 0));
    p.ui(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, sh->preset);
    begin();
    const NVSDK_NGX_Result r = ngx.create(cl, NVSDK_NGX_Feature_SuperSampling, p.p, &v.feature);
    execute();
    finish();
    waitFor(idleValue);
    logf("DLAA %ux%u, preset %c, %s: 0x%x", v.width, v.height, char('A' + sh->preset - 1), sh->linear ? "linear light" : "values as displayed", r);
    v.first = true;
    return NVSDK_NGX_SUCCEED(r);
  }

  void dlaa(const PulseJob& job) {
    View& v = views[job.view % PulseMaxViews];
    if (!v.feature) return;
    NgxParams& p = v.params;
    p.res(NVSDK_NGX_Parameter_Color, v.color);
    p.res(NVSDK_NGX_Parameter_Depth, v.depth);
    p.res(NVSDK_NGX_Parameter_MotionVectors, v.motion);
    p.res(NVSDK_NGX_Parameter_Output, v.output);
    p.f(NVSDK_NGX_Parameter_Jitter_Offset_X, job.jitter[0]);
    p.f(NVSDK_NGX_Parameter_Jitter_Offset_Y, job.jitter[1]);
    p.f(NVSDK_NGX_Parameter_MV_Scale_X, 1.0f);
    p.f(NVSDK_NGX_Parameter_MV_Scale_Y, 1.0f);
    p.f(NVSDK_NGX_Parameter_Sharpness, 0.0f);
    p.i(NVSDK_NGX_Parameter_Reset, v.first || job.reset);
    p.ui(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, v.width);
    p.ui(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, v.height);
    p.f(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
    p.f(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
    const NVSDK_NGX_Result r = ngx.eval(cl, v.feature, p.p, nullptr);
    if (NVSDK_NGX_FAILED(r)) {
      logf("DLAA failed in job %u: 0x%x, leaving", job.number, r);
      leave(5);
    }
    v.first = false;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = v.output;
    cl->ResourceBarrier(1, &b);
  }

  void run(const PulseJob& job) {
    begin();
    cl->EndQuery(times, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot);
    if (job.type == PulseJobDlaa) dlaa(job);
    cl->EndQuery(times, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot + 1);
    cl->ResolveQueryData(times, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot, 2, timesBuffer, 16 * slot);
    slots[slot].timed = true;
    // A lost device releases every fence, so the game would not notice. It does notice when we leave.
    const HRESULT hr = dev->GetDeviceRemovedReason();
    if (FAILED(hr)) {
      logf("device lost: 0x%08lx, leaving", (unsigned long)hr);
      leave(4);
    }
    semaphore(in, job.number, true);
    execute();
    semaphore(out, job.number, false);
    finish();
  }

  void loop() {
    LONG generation = 0;
    uint32_t next = 1;
    while (!sh->quit) {
      const LONG g = InterlockedCompareExchange(&sh->generation, 0, 0);
      if (g != generation) {
        // The game waits for its jobs before it asks for a new generation
        const bool ok = openGeneration();
        generation = g;
        next = sh->firstJob;
        InterlockedExchange(&sh->ackOk, ok);
        InterlockedExchange(&sh->ack, g);
        if (!ok) leave(2);
        continue;
      }
      if (generation && LONG(InterlockedCompareExchange(&sh->published, 0, 0) - LONG(next)) >= 0) {
        run(PulseJob(sh->job[next % PulseJobRing]));
        ++next;
        continue;
      }
      WaitForSingleObject(wake, 1000);
    }
    logf("told to leave");
  }
};

static HANDLE parent = nullptr;
static DWORD WINAPI watchParent(void*) {
  WaitForSingleObject(parent, INFINITE);
  logf("the game is gone, leaving");
  leave(0);
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  SetUnhandledExceptionFilter(onCrash);
  if (__argc < 3) return 1;
  static Helper h;
  HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, __wargv[1]);
  h.sh = map ? static_cast<PulseShared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(PulseShared))) : nullptr;
  if (!h.sh) return 1;
  parent = OpenProcess(SYNCHRONIZE, FALSE, h.sh->parentPid);
  if (!parent || !CreateThread(nullptr, 0, watchParent, nullptr, 0, nullptr)) return 1;

  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  h.folder = path;
  h.folder.resize(h.folder.find_last_of(L'\\'));
  logFile = _wfopen((h.folder + L"\\pulse-dlss.log").c_str(), h.sh->starts > 1 ? L"a" : L"w");

  h.wake = OpenEventW(SYNCHRONIZE, FALSE, __wargv[2]);
  const bool ok = h.sh->magic == PulseMagic && h.sh->size == sizeof(PulseShared) && h.wake ? h.init()
                                                                                          : (logf("this helper does not fit the game's dxvk.dll"), false);
  InterlockedExchange(&h.sh->status, ok ? PulseHelperReady : PulseHelperFailed);
  if (!ok) leave(2);
  logf("ready");
  h.loop();
  leave(0);
}
