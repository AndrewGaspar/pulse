// 64-bit helper: opens the images and fences of the 32-bit D3D9 program in a D3D12 device and runs
// the test transformation, DLAA and DLSS Frame Generation on them.
//   helper64.exe <file mapping name> <NGX directory>
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan.h>
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <vector>

#include "../common/proto.h"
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

static void logf(const char* fmt, ...) {
  va_list a;
  va_start(a, fmt);
  printf("[helper] ");
  vprintf(fmt, a);
  printf("\n");
  fflush(stdout);
  va_end(a);
}
#define CHECK(x)                                                                  \
  do {                                                                            \
    HRESULT hr_ = (x);                                                            \
    if (FAILED(hr_)) {                                                            \
      logf("FAIL %s -> 0x%08lx (line %d)", #x, (unsigned long)hr_, __LINE__);      \
      return false;                                                               \
    }                                                                             \
  } while (0)

template <typename T> void drop(T*& p) {
  if (p) p->Release();
  p = nullptr;
}

static const char* kTransformCs = R"(
Texture2D<float4> color : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float2> motion : register(t2);
RWTexture2D<float4> output : register(u0);
cbuffer C : register(b0) { float frame; };
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  float4 c = color.Load(int3(id.xy, 0));
  float d = depth.Load(int3(id.xy, 0)) * 4096.0;
  float2 m = motion.Load(int3(id.xy, 0)) * 4.0;
  output[id.xy] = float4(c.r + m.x, c.g + d - 512.0 * floor(d / 512.0), c.b * 2.0 + m.y, frame);
}
)";

static double qpcMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v; }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

constexpr int kSlots = 8;
constexpr UINT kDescriptors = 8;

// Shows generated and real frames in turn from the helper's own window, swap chain and queue.
struct Window {
  static constexpr int kBuffers = 4;
  Shared* sh = nullptr;
  ID3D12Device* dev = nullptr;
  ID3D12CommandQueue* q = nullptr;
  IDXGISwapChain3* sc = nullptr;
  ID3D12Resource* bb[kBuffers] = {};
  ID3D12CommandAllocator* alloc[kBuffers] = {};
  ID3D12GraphicsCommandList* cl = nullptr;
  ID3D12Fence* fence = nullptr;
  HANDLE event = nullptr;
  uint64_t value = 0, slotValue[kBuffers] = {};
  int slot = 0;
  ID3D12QueryHeap* ts = nullptr;
  ID3D12Resource* tsBuf = nullptr;
  uint64_t* tsMap = nullptr;
  double tsNs = 1, lastDue = 0;
  HWND wnd = nullptr;
  struct Shown { double call, held; int index; uint64_t gpu; };
  std::vector<Shown> shown;

  static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM a, LPARAM b) { return DefWindowProcW(w, m, a, b); }
  bool init(IDXGIFactory4* fac, UINT w, UINT h, DXGI_FORMAT format) {
    timeBeginPeriod(1);
    const auto type = sh->present == 2 ? D3D12_COMMAND_LIST_TYPE_COMPUTE : D3D12_COMMAND_LIST_TYPE_DIRECT;
    D3D12_COMMAND_QUEUE_DESC qd{type, D3D12_COMMAND_QUEUE_PRIORITY_HIGH};
    CHECK(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q));
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"ipctest-helper";
    RegisterClassW(&wc);
    wnd = CreateWindowExW(WS_EX_APPWINDOW, L"ipctest-helper", L"ipctest-helper", WS_POPUP | WS_VISIBLE, 0, 0,
                          int(w), int(h), nullptr, nullptr, nullptr, nullptr);
    SetForegroundWindow(wnd);
    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = w, d.Height = h, d.Format = format, d.SampleDesc.Count = 1, d.BufferCount = kBuffers;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    IDXGISwapChain1* s1 = nullptr;
    CHECK(fac->CreateSwapChainForHwnd(q, wnd, &d, nullptr, nullptr, &s1));
    CHECK(s1->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc));
    for (int i = 0; i < kBuffers; ++i) {
      CHECK(sc->GetBuffer(i, __uuidof(ID3D12Resource), (void**)&bb[i]));
      CHECK(dev->CreateCommandAllocator(type, __uuidof(ID3D12CommandAllocator), (void**)&alloc[i]));
    }
    CHECK(dev->CreateCommandList(0, type, alloc[0], nullptr, __uuidof(ID3D12GraphicsCommandList), (void**)&cl));
    CHECK(cl->Close());
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&fence));
    event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, kBuffers, 0};
    CHECK(dev->CreateQueryHeap(&qh, __uuidof(ID3D12QueryHeap), (void**)&ts));
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC b{};
    b.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    b.Width = kBuffers * 8;
    b.Height = b.DepthOrArraySize = b.MipLevels = 1;
    b.SampleDesc.Count = 1;
    b.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &b, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, __uuidof(ID3D12Resource), (void**)&tsBuf));
    CHECK(tsBuf->Map(0, nullptr, (void**)&tsMap));
    UINT64 f = 1;
    q->GetTimestampFrequency(&f);
    tsNs = 1e9 / double(f);
    return true;
  }
  void wait(uint64_t v) {
    if (fence->GetCompletedValue() >= v) return;
    fence->SetEventOnCompletion(v, event);
    WaitForSingleObject(event, 1000);
  }
  void collect(int s) {
    if (slotValue[s]) shown[slotValue[s] - 1].gpu = uint64_t(double(tsMap[s]) * tsNs);
  }
  void show(ID3D12Resource* picture, uint64_t frame, int index, double due) {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    slot = (slot + 1) % kBuffers;
    wait(slotValue[slot]);
    collect(slot);
    alloc[slot]->Reset();
    cl->Reset(alloc[slot], nullptr);
    ID3D12Resource* to = bb[sc->GetCurrentBackBufferIndex()];
    D3D12_RESOURCE_BARRIER b{};
    b.Transition = {to, 0, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST};
    cl->ResourceBarrier(1, &b);
    cl->CopyResource(to, picture);
    std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    cl->ResourceBarrier(1, &b);
    cl->EndQuery(ts, D3D12_QUERY_TYPE_TIMESTAMP, slot);
    cl->ResolveQueryData(ts, D3D12_QUERY_TYPE_TIMESTAMP, slot, 1, tsBuf, 8 * slot);
    cl->Close();
    while (due - qpcMs() > 1.6) Sleep(1);
    while (qpcMs() < due) YieldProcessor();
    const double call = qpcMs();
    ID3D12CommandList* l[] = {cl};
    q->ExecuteCommandLists(1, l);
    q->Signal(fence, slotValue[slot] = ++value);
    sc->Present(0, DXGI_PRESENT_ALLOW_TEARING);
    shown.push_back({call, call - sh->arrival[frame % kRing], index, 0});
  }
  static void line(const char* what, std::vector<double> v) {
    if (v.empty()) return;
    double m = 0, s = 0;
    for (double x : v) m += x / double(v.size());
    for (double x : v) s += (x - m) * (x - m) / double(v.size());
    std::sort(v.begin(), v.end());
    auto at = [&](double p) { return v[size_t(p * double(v.size() - 1))]; };
    logf("%s median %.3f  p95 %.3f  p99 %.3f  mean %.3f  max %.3f  (n=%zu)  sd %.3f", what, at(0.5), at(0.95), at(0.99), m, v.back(), v.size(), sqrt(s));
  }
  void report() {
    wait(value);
    for (int s = 0; s < kBuffers; ++s) collect(s);
    std::vector<double> call, gpu, held;
    for (size_t i = size_t(sh->presentWarm) * (sh->fgMax + 1) + 1; i < shown.size(); ++i) {
      call.push_back(shown[i].call - shown[i - 1].call);
      gpu.push_back(double(int64_t(shown[i].gpu - shown[i - 1].gpu)) / 1e6);
      if (shown[i].index == 0) held.push_back(shown[i].held);
    }
    line("present interval ms ", call);
    line("picture ready on GPU", gpu);
    line("real frame held ms  ", held);
  }
};

// The same, with a Vulkan swap chain. Every picture is copied into its swap chain image as soon as it
// exists, so that nothing but the flip is left to do when it is due. With a D3D swap chain the copy
// happens inside Present, and then waits behind whatever the GPU is rendering at that moment.
struct EarlyWindow {
  static constexpr int kPictures = 8;
  Shared* sh = nullptr;
  ID3D12Device* dev = nullptr;
  ID3D12DXVKInteropDevice* interop = nullptr;
  ID3D12CommandQueue* q = nullptr;
  VkInstance inst = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice vk = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  VkSwapchainKHR sc = VK_NULL_HANDLE;
  VkExtent2D size{};
  std::vector<VkImage> images;
  std::vector<VkSemaphore> copied;  // one per swap chain image
  VkCommandPool pool = VK_NULL_HANDLE;
  struct Picture {
    VkCommandBuffer cb;
    VkFence acquired, done;
    uint32_t image;
    bool used;
  } pic[kPictures] = {};
  uint64_t next = 0, id = 0;
  std::vector<double> call, held, flip;
  size_t readyInTime = 0, total = 0;
#define VKFN(f) PFN_##f f = nullptr
  VKFN(vkCreateWin32SurfaceKHR); VKFN(vkGetPhysicalDeviceSurfaceFormatsKHR); VKFN(vkGetPhysicalDeviceSurfaceSupportKHR);
  VKFN(vkCreateSwapchainKHR); VKFN(vkGetSwapchainImagesKHR); VKFN(vkAcquireNextImageKHR); VKFN(vkQueuePresentKHR);
  VKFN(vkWaitForPresentKHR); VKFN(vkCreateCommandPool); VKFN(vkAllocateCommandBuffers); VKFN(vkBeginCommandBuffer);
  VKFN(vkEndCommandBuffer); VKFN(vkCmdPipelineBarrier2); VKFN(vkCmdBlitImage); VKFN(vkCreateFence); VKFN(vkWaitForFences);
  VKFN(vkResetFences); VKFN(vkGetFenceStatus); VKFN(vkCreateSemaphore); VKFN(vkQueueSubmit2);
#undef VKFN

  bool init(UINT w, UINT h, DXGI_FORMAT format) {
    timeBeginPeriod(1);
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_QUEUE_PRIORITY_HIGH};
    CHECK(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q));
    UINT32 family = 0;
    CHECK(interop->GetVulkanHandles(&inst, &phys, &vk));
    CHECK(interop->GetVulkanQueueInfo(q, &queue, &family));
    HMODULE m = LoadLibraryW(L"vulkan-1.dll");
    auto gipa = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(m, "vkGetInstanceProcAddr");
    auto gdpa = (PFN_vkGetDeviceProcAddr)(void*)GetProcAddress(m, "vkGetDeviceProcAddr");
#define I(f) if (!(f = (PFN_##f)gipa(inst, #f))) return logf("no " #f), false
#define D(f) if (!(f = (PFN_##f)gdpa(vk, #f))) return logf("no " #f), false
    I(vkCreateWin32SurfaceKHR); I(vkGetPhysicalDeviceSurfaceFormatsKHR); I(vkGetPhysicalDeviceSurfaceSupportKHR);
    D(vkCreateSwapchainKHR); D(vkGetSwapchainImagesKHR); D(vkAcquireNextImageKHR); D(vkQueuePresentKHR); D(vkWaitForPresentKHR);
    D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdPipelineBarrier2);
    D(vkCmdBlitImage); D(vkCreateFence); D(vkWaitForFences); D(vkResetFences); D(vkGetFenceStatus); D(vkCreateSemaphore); D(vkQueueSubmit2);
#undef I
#undef D
    WNDCLASSW wc{};
    wc.lpfnWndProc = Window::proc;
    wc.lpszClassName = L"ipctest-helper";
    RegisterClassW(&wc);
    HWND wnd = CreateWindowExW(WS_EX_APPWINDOW, L"ipctest-helper", L"ipctest-helper", WS_POPUP | WS_VISIBLE,
                               0, 0, int(w), int(h), nullptr, nullptr, nullptr, nullptr);
    SetForegroundWindow(wnd);
    VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    si.hinstance = GetModuleHandleW(nullptr);
    si.hwnd = wnd;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkResult vr = vkCreateWin32SurfaceKHR(inst, &si, nullptr, &surface);
    if (vr) return logf("vkCreateWin32SurfaceKHR -> %d", vr), false;
    VkBool32 ok = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(phys, family, surface, &ok);
    if (!ok) return logf("this queue cannot present"), false;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fs(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &n, fs.data());
    const bool ten = format == DXGI_FORMAT_R10G10B10A2_UNORM || format == DXGI_FORMAT_R10G10B10A2_TYPELESS;
    VkSurfaceFormatKHR use = fs[0];
    for (auto& f : fs)
      if (f.format == (ten ? VK_FORMAT_A2B10G10R10_UNORM_PACK32 : VK_FORMAT_B8G8R8A8_UNORM) &&
          f.colorSpace == (ten ? VK_COLOR_SPACE_HDR10_ST2084_EXT : VK_COLOR_SPACE_SRGB_NONLINEAR_KHR))
        use = f;
    size = {w, h};
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = 6;
    ci.imageFormat = use.format, ci.imageColorSpace = use.colorSpace;
    ci.imageExtent = size;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    ci.clipped = VK_TRUE;
    vr = vkCreateSwapchainKHR(vk, &ci, nullptr, &sc);
    if (vr) return logf("vkCreateSwapchainKHR -> %d", vr), false;
    vkGetSwapchainImagesKHR(vk, sc, &n, nullptr);
    images.resize(n), copied.resize(n);
    vkGetSwapchainImagesKHR(vk, sc, &n, images.data());
    logf("Vulkan swap chain: %u images, format %d, colour space %d", n, use.format, use.colorSpace);
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : copied) vkCreateSemaphore(vk, &sci, nullptr, &s);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    vkCreateCommandPool(vk, &pi, nullptr, &pool);
    for (auto& p : pic) {
      VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
      vkAllocateCommandBuffers(vk, &ai, &p.cb);
      VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      vkCreateFence(vk, &fi, nullptr, &p.acquired);
      vkCreateFence(vk, &fi, nullptr, &p.done);
    }
    CreateThread(nullptr, 0, watchEntry, this, 0, nullptr);
    return true;
  }

  // Notes when each picture was really shown, as far as the window system reports it.
  std::atomic<uint64_t> presentedId{0};
  static DWORD WINAPI watchEntry(void* p) {
    auto* w = static_cast<EarlyWindow*>(p);
    double last = 0;
    for (uint64_t i = 1;; ++i) {
      while (w->presentedId < i) Sleep(0);
      const VkResult vr = w->vkWaitForPresentKHR(w->vk, w->sc, i, 1000000000);
      const double now = qpcMs();
      if (vr == VK_SUCCESS && last > 0 && i > uint64_t(w->sh->presentWarm) * (w->sh->fgMax + 1)) w->flip.push_back(now - last);
      last = vr == VK_SUCCESS ? now : 0;
    }
  }

  static VkImageMemoryBarrier2 barrier(VkImage i, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from, b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = i;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
  }

  // Copies a finished picture into the next swap chain image.
  Picture* copy(ID3D12Resource* from) {
    Picture& p = pic[next++ % kPictures];
    if (p.used) {
      vkWaitForFences(vk, 1, &p.done, VK_TRUE, 1000000000);
      vkResetFences(vk, 1, &p.done);
    }
    p.used = true;
    VkResult vr = vkAcquireNextImageKHR(vk, sc, 1000000000, VK_NULL_HANDLE, p.acquired, &p.image);
    if (vr < 0 || vr == VK_TIMEOUT) logf("vkAcquireNextImageKHR -> %d", vr);
    vkWaitForFences(vk, 1, &p.acquired, VK_TRUE, 1000000000);
    vkResetFences(vk, 1, &p.acquired);
    UINT64 handle = 0, offset = 0;
    interop->GetVulkanResourceInfo(from, &handle, &offset);
    VkImage src = (VkImage)(uintptr_t)handle, dst = images[p.image];
    VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL;
    interop->GetVulkanImageLayout(from, D3D12_RESOURCE_STATE_COMMON, &layout);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(p.cb, &bi);
    VkImageMemoryBarrier2 b[2] = {barrier(src, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL),
                                  barrier(dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 2;
    d.pImageMemoryBarriers = b;
    vkCmdPipelineBarrier2(p.cb, &d);
    VkImageBlit r{};
    r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.srcOffsets[1] = r.dstOffsets[1] = {int32_t(size.width), int32_t(size.height), 1};
    vkCmdBlitImage(p.cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r, VK_FILTER_NEAREST);
    b[0] = barrier(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);
    b[1] = barrier(dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkCmdPipelineBarrier2(p.cb, &d);
    vkEndCommandBuffer(p.cb);
    VkCommandBufferSubmitInfo c{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    c.commandBuffer = p.cb;
    VkSemaphoreSubmitInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    s.semaphore = copied[p.image];
    s.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = si.signalSemaphoreInfoCount = 1;
    si.pCommandBufferInfos = &c;
    si.pSignalSemaphoreInfos = &s;
    interop->LockCommandQueue(q);
    vr = vkQueueSubmit2(queue, 1, &si, p.done);
    interop->UnlockCommandQueue(q);
    if (vr) logf("copy: vkQueueSubmit2 -> %d", vr);
    return &p;
  }
  void show(Picture* p, uint64_t frame, bool real, double due) {
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    while (due - qpcMs() > 1.6) Sleep(1);
    while (qpcMs() < due) YieldProcessor();
    const bool ready = vkGetFenceStatus(vk, p->done) == VK_SUCCESS;
    ++id;
    VkPresentIdKHR pid{VK_STRUCTURE_TYPE_PRESENT_ID_KHR, nullptr, 1, &id};
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, &pid};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &copied[p->image];
    pi.swapchainCount = 1;
    pi.pSwapchains = &sc;
    pi.pImageIndices = &p->image;
    static double last = 0;
    const double now = qpcMs();
    interop->LockCommandQueue(q);
    const VkResult vr = vkQueuePresentKHR(queue, &pi);
    interop->UnlockCommandQueue(q);
    if (vr < 0) logf("vkQueuePresentKHR -> %d", vr);
    presentedId = id;
    if (id > uint64_t(sh->presentWarm) * (sh->fgMax + 1)) {
      call.push_back(now - last);
      if (real) held.push_back(now - sh->arrival[frame % kRing]);
      ++total;
      readyInTime += ready;
    }
    last = now;
  }
  void report() {
    Sleep(50);
    Window::line("present interval ms ", call);
    Window::line("shown interval ms   ", flip);
    Window::line("real frame held ms  ", held);
    logf("pictures finished before they were due: %zu of %zu", readyInTime, total);
  }
};

struct Helper {
  Shared* sh = nullptr;
  std::wstring ngxDir;
  HANDLE parent = nullptr, wake = nullptr;
  ID3D12Device* dev = nullptr;
  ID3D12CommandQueue* q = nullptr;
  ID3D12GraphicsCommandList* cl = nullptr;
  ID3D12CommandAllocator* alloc[kSlots] = {};
  uint64_t slotValue[kSlots] = {};
  uint64_t slotFrame[kSlots] = {};
  int slotKind[kSlots] = {};
  ID3D12Fence* idle = nullptr;
  HANDLE idleEvent = nullptr;
  uint64_t idleValue = 0;
  int slot = 0;
  ID3D12QueryHeap* ts = nullptr;
  ID3D12Resource* tsBuf = nullptr;
  uint64_t* tsMap = nullptr;
  double tsNs = 1;
  ID3D12RootSignature* rs = nullptr;
  ID3D12PipelineState* transform = nullptr;
  ID3D12DescriptorHeap* heap = nullptr;

  // Vulkan side of the same queue. The fences are plain Vulkan timeline semaphores (OPAQUE_WIN32),
  // because Proton's emulation of D3D12-type fences only works inside one process.
  ID3D12DXVKInteropDevice* interop = nullptr;
  VkDevice vkDev = VK_NULL_HANDLE;
  VkQueue vkQueue = VK_NULL_HANDLE;
  PFN_vkQueueSubmit2 vkSubmit = nullptr;
  PFN_vkCreateSemaphore vkCreateSem = nullptr;
  PFN_vkDestroySemaphore vkDestroySem = nullptr;
  PFN_vkImportSemaphoreWin32HandleKHR vkImportSem = nullptr;
  PFN_vkDeviceWaitIdle vkIdle = nullptr;
  PFN_vkWaitSemaphores vkWaitSem = nullptr;
  VkSemaphore vkIn = VK_NULL_HANDLE, vkOut = VK_NULL_HANDLE;

  // One generation of shared objects.
  struct Set {
    ID3D12Resource *color, *depth, *motion, *output, *final_, *gen[kMaxGen];
  } set[kSets] = {};
  UINT W = 0, H = 0;

  Ngx ngx;
  bool ngxReady = false;
  NgxParams srParams, fgParams;
  NVSDK_NGX_Handle *sr = nullptr, *fg = nullptr;
  bool srFirst = true, fgFirst = true;
  IDXGIFactory4* fac = nullptr;
  Window window;
  EarlyWindow early;
  HANDLE windowWork = nullptr;
  std::atomic<uint64_t> generated{0};
  uint64_t endDone[kRing] = {};  // `idle` value after each frame's generated pictures

  bool init() {
    CHECK(CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&fac));
    IDXGIAdapter1* ad = nullptr;
    for (UINT i = 0; fac->EnumAdapters1(i, &ad) != DXGI_ERROR_NOT_FOUND; ++i) {
      DXGI_ADAPTER_DESC1 d;
      ad->GetDesc1(&d);
      if (d.VendorId == 0x10de) {
        logf("adapter %ls", d.Description);
        break;
      }
      drop(ad);
    }
    if (!ad) return logf("no NVIDIA adapter"), false;
    CHECK(D3D12CreateDevice(ad, D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), (void**)&dev));
    D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT};
    CHECK(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&q));
    for (auto& a : alloc)
      CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void**)&a));
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc[0], nullptr,
                                 __uuidof(ID3D12GraphicsCommandList), (void**)&cl));
    CHECK(cl->Close());
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&idle));
    idleEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    D3D12_QUERY_HEAP_DESC qh{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kSlots, 0};
    CHECK(dev->CreateQueryHeap(&qh, __uuidof(ID3D12QueryHeap), (void**)&ts));
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_READBACK};
    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = 2 * kSlots * 8;
    bd.Height = bd.DepthOrArraySize = bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                       __uuidof(ID3D12Resource), (void**)&tsBuf));
    CHECK(tsBuf->Map(0, nullptr, (void**)&tsMap));
    UINT64 freq = 1;
    q->GetTimestampFrequency(&freq);
    tsNs = 1e9 / double(freq);

    if (sh->work & kTransform) {
      ID3DBlob *code = nullptr, *err = nullptr;
      HRESULT hr = D3DCompile(kTransformCs, strlen(kTransformCs), "cs", nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &err);
      if (FAILED(hr)) return logf("cs: 0x%lx %s", (unsigned long)hr, err ? (char*)err->GetBufferPointer() : ""), false;
      D3D12_DESCRIPTOR_RANGE r[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0}, {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 3}};
      D3D12_ROOT_PARAMETER rp[2] = {};
      rp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      rp[0].DescriptorTable = {2, r};
      rp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      rp[1].Constants = {0, 0, 1};
      D3D12_ROOT_SIGNATURE_DESC rd{2, rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
      ID3DBlob* sig = nullptr;
      CHECK(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err));
      CHECK(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), __uuidof(ID3D12RootSignature), (void**)&rs));
      D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
      pd.pRootSignature = rs;
      pd.CS = {code->GetBufferPointer(), code->GetBufferSize()};
      CHECK(dev->CreateComputePipelineState(&pd, __uuidof(ID3D12PipelineState), (void**)&transform));
      D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kSets * kDescriptors, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
      CHECK(dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&heap));
    }

    {
      CHECK(dev->QueryInterface(__uuidof(ID3D12DXVKInteropDevice), (void**)&interop));
      VkInstance inst;
      VkPhysicalDevice phys;
      UINT32 family;
      CHECK(interop->GetVulkanHandles(&inst, &phys, &vkDev));
      CHECK(interop->GetVulkanQueueInfo(q, &vkQueue, &family));
      HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
      auto gdpa = (PFN_vkGetDeviceProcAddr)(void*)GetProcAddress(vk, "vkGetDeviceProcAddr");
      vkSubmit = (PFN_vkQueueSubmit2)gdpa(vkDev, "vkQueueSubmit2");
      vkCreateSem = (PFN_vkCreateSemaphore)gdpa(vkDev, "vkCreateSemaphore");
      vkDestroySem = (PFN_vkDestroySemaphore)gdpa(vkDev, "vkDestroySemaphore");
      vkImportSem = (PFN_vkImportSemaphoreWin32HandleKHR)gdpa(vkDev, "vkImportSemaphoreWin32HandleKHR");
      vkWaitSem = (PFN_vkWaitSemaphores)gdpa(vkDev, "vkWaitSemaphores");
      vkIdle = (PFN_vkDeviceWaitIdle)gdpa(vkDev, "vkDeviceWaitIdle");
      if (!vkSubmit || !vkCreateSem || !vkImportSem || !vkWaitSem) return logf("missing Vulkan entry points"), false;
    }

    if (sh->work & (kDlaa | kFrameGen)) {
      NVSDK_NGX_Result r{};
      if (!ngx.load(dev, ngxDir, &r)) return logf("NGX init failed 0x%x", r), false;
      NgxParams caps;
      ngx.caps(&caps.p);
      logf("NGX ready: SuperSampling.Available=%d FrameGeneration.Available=%d",
           caps.geti(NVSDK_NGX_Parameter_SuperSampling_Available), caps.geti(NVSDK_NGX_Parameter_FrameGeneration_Available));
      ngxReady = true;
    }
    return true;
  }

  // Waits for all our submitted work; false if the parent goes away first.
  void waitIdle() {
    ++idleValue;
    q->Signal(idle, idleValue);
    waitFor(idleValue);
  }
  void waitFor(uint64_t v) {
    while (idle->GetCompletedValue() < v) {
      idle->SetEventOnCompletion(v, idleEvent);
      HANDLE h[2] = {idleEvent, parent};
      if (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) TerminateProcess(GetCurrentProcess(), 3);
    }
  }

  void collect(int s) {
    if (!slotFrame[s]) return;
    FrameStats& st = sh->stats[slotFrame[s] % kRing];
    const uint64_t a = uint64_t(double(tsMap[2 * s]) * tsNs), b = uint64_t(double(tsMap[2 * s + 1]) * tsNs);
    if (slotKind[s] == 0) {
      st.midStart = a;
      st.midEnd = b;
      st.endStart = st.endEnd = 0;
      MemoryBarrier();
      st.frame = slotFrame[s];
    } else {
      st.endStart = a;
      st.endEnd = b;
      if (st.frame != slotFrame[s]) {  // no mid-frame work
        st.midStart = st.midEnd = 0;
        MemoryBarrier();
        st.frame = slotFrame[s];
      }
    }
    slotFrame[s] = 0;
  }

  void begin(uint64_t frame, int kind) {
    slot = (slot + 1) % kSlots;
    waitFor(slotValue[slot]);
    collect(slot);
    slotFrame[slot] = frame;
    slotKind[slot] = kind;
    alloc[slot]->Reset();
    cl->Reset(alloc[slot], nullptr);
    cl->EndQuery(ts, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot);
  }

  // A Vulkan submission on the D3D12 queue, in order with ExecuteCommandLists. A wait holds back
  // everything submitted later; a signal follows everything submitted earlier.
  void queueSemaphore(VkSemaphore sem, uint64_t value, bool wait) {
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    w.semaphore = sem;
    w.value = value;
    w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    (wait ? si.waitSemaphoreInfoCount : si.signalSemaphoreInfoCount) = 1;
    (wait ? si.pWaitSemaphoreInfos : si.pSignalSemaphoreInfos) = &w;
    interop->LockCommandQueue(q);
    VkResult vr = vkSubmit(vkQueue, 1, &si, VK_NULL_HANDLE);
    interop->UnlockCommandQueue(q);
    if (vr) logf("vkQueueSubmit2 (%s %llu) -> %d", wait ? "wait" : "signal", (unsigned long long)value, vr);
  }
  void waitForProgram(uint64_t value) {
    if (sh->waitMode == kWaitGpu) return queueSemaphore(vkIn, value, true);
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &vkIn;
    wi.pValues = &value;
    while (vkWaitSem(vkDev, &wi, 100000000) == VK_TIMEOUT)
      if (WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) TerminateProcess(GetCurrentProcess(), 3);
  }

  void submit(uint64_t waitValue, uint64_t signalValue) {
    cl->EndQuery(ts, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot + 1);
    cl->ResolveQueryData(ts, D3D12_QUERY_TYPE_TIMESTAMP, 2 * slot, 2, tsBuf, 16 * slot);
    HRESULT hr = cl->Close();
    if (FAILED(hr)) logf("Close -> 0x%lx", (unsigned long)hr);
    // A lost device releases every fence, so the program would not notice. Leave: it watches for that.
    if (FAILED(hr = dev->GetDeviceRemovedReason())) {
      logf("device lost: 0x%lx, leaving", (unsigned long)hr);
      TerminateProcess(GetCurrentProcess(), 4);
    }
    waitForProgram(waitValue);
    ID3D12CommandList* l[] = {cl};
    q->ExecuteCommandLists(1, l);
    queueSemaphore(vkOut, signalValue, false);
    slotValue[slot] = ++idleValue;
    q->Signal(idle, idleValue);
  }

  void uavBarrier(ID3D12Resource* r) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = r;
    cl->ResourceBarrier(1, &b);
  }

  void releaseGeneration() {
    if (sr) ngx.release(sr);
    if (fg) ngx.release(fg);
    sr = fg = nullptr;
    for (auto& s : set) {
      drop(s.color), drop(s.depth), drop(s.motion), drop(s.output), drop(s.final_);
      for (auto& g : s.gen) drop(g);
    }
    for (VkSemaphore* v : {&vkIn, &vkOut}) {
      if (*v) vkDestroySem(vkDev, *v, nullptr);
      *v = VK_NULL_HANDLE;
    }
  }

  bool openGeneration() {
    waitIdle();
    for (int s = 0; s < kSlots; ++s) collect(s);
    releaseGeneration();
    W = sh->width, H = sh->height;
    auto open = [&](uint32_t handle, ID3D12Resource** r, const char* what, int s) {
      if (!handle) return true;
      HRESULT hr = dev->OpenSharedHandle((HANDLE)(uintptr_t)handle, __uuidof(ID3D12Resource), (void**)r);
      if (FAILED(hr)) return logf("OpenSharedHandle(%s %d, 0x%x) -> 0x%lx", what, s, handle, (unsigned long)hr), false;
      D3D12_RESOURCE_DESC d = (*r)->GetDesc();
      if (s == 0) logf("opened %s: %llux%u fmt %d flags 0x%x", what, (unsigned long long)d.Width, d.Height, d.Format, d.Flags);
      return true;
    };
    for (int s = 0; s < kSets; ++s) {
      if (!open(sh->color[s], &set[s].color, "color", s) || !open(sh->depth[s], &set[s].depth, "depth", s) ||
          !open(sh->motion[s], &set[s].motion, "motion", s) || !open(sh->output[s], &set[s].output, "output", s) ||
          !open(sh->finalImage[s], &set[s].final_, "final", s))
        return false;
      for (int g = 0; g < kMaxGen; ++g)
        if (!open(sh->generated[s][g], &set[s].gen[g], "generated", s)) return false;
    }
    HANDLE hIn = (HANDLE)(uintptr_t)sh->fenceIn, hOut = (HANDLE)(uintptr_t)sh->fenceOut;
    auto import = [&](HANDLE h, VkSemaphore* sem) {
      VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
      t.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
      VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
      VkResult vr = vkCreateSem(vkDev, &ci, nullptr, sem);
      VkImportSemaphoreWin32HandleInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
      ii.semaphore = *sem;
      ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
      ii.handle = h;
      if (!vr) vr = vkImportSem(vkDev, &ii);
      if (vr) logf("import semaphore -> %d", vr);
      return !vr;
    };
    if (!import(hIn, &vkIn) || !import(hOut, &vkOut)) return false;
    CloseHandle(hIn);
    CloseHandle(hOut);

    if (heap) {
      const UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      for (int s = 0; s < kSets; ++s) {
        D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(s) * kDescriptors * inc;
        for (ID3D12Resource* r : {set[s].color, set[s].depth, set[s].motion}) {
          dev->CreateShaderResourceView(r, nullptr, h);
          h.ptr += inc;
        }
        dev->CreateUnorderedAccessView(set[s].output, nullptr, nullptr, h);
      }
    }
    return createFeatures();
  }

  bool createFeatures() {
    if (!ngxReady) return true;
    slot = (slot + 1) % kSlots;
    waitFor(slotValue[slot]);
    slotFrame[slot] = 0;
    alloc[slot]->Reset();
    cl->Reset(alloc[slot], nullptr);
    if (sh->work & kDlaa) {
      if (!srParams.p) ngx.alloc(&srParams.p);
      srParams.reset();
      srParams.ui(NVSDK_NGX_Parameter_CreationNodeMask, 1);
      srParams.ui(NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
      srParams.ui(NVSDK_NGX_Parameter_Width, W);
      srParams.ui(NVSDK_NGX_Parameter_Height, H);
      srParams.ui(NVSDK_NGX_Parameter_OutWidth, W);
      srParams.ui(NVSDK_NGX_Parameter_OutHeight, H);
      srParams.i(NVSDK_NGX_Parameter_PerfQualityValue, NVSDK_NGX_PerfQuality_Value_DLAA);
      srParams.i(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                 NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
                     NVSDK_NGX_DLSS_Feature_Flags_AutoExposure);
      srParams.ui(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, sh->preset);
      NVSDK_NGX_Result r = ngx.create(cl, NVSDK_NGX_Feature_SuperSampling, srParams.p, &sr);
      logf("DLAA feature %ux%u preset %u -> 0x%x", W, H, sh->preset, r);
      if (NVSDK_NGX_FAILED(r)) return false;
      srFirst = true;
    }
    if (sh->work & kFrameGen) {
      if (!fgParams.p) ngx.alloc(&fgParams.p);
      fgParams.reset();
      fgParams.ui(NVSDK_NGX_Parameter_CreationNodeMask, 1);
      fgParams.ui(NVSDK_NGX_Parameter_VisibilityNodeMask, 1);
      fgParams.ui(NVSDK_NGX_Parameter_Width, W);
      fgParams.ui(NVSDK_NGX_Parameter_Height, H);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_Width, W);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_Height, H);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_BackbufferFormat, set[0].final_->GetDesc().Format);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_InternalWidth, W);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_InternalHeight, H);
      fgParams.ui(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, sh->fgMax);
      NVSDK_NGX_Result r = ngx.create(cl, NVSDK_NGX_Feature_FrameGeneration, fgParams.p, &fg);
      logf("frame generation feature, up to %u generated -> 0x%x", sh->fgMax, r);
      if (NVSDK_NGX_FAILED(r)) return false;
      fgFirst = true;
    }
    cl->Close();
    ID3D12CommandList* l[] = {cl};
    q->ExecuteCommandLists(1, l);
    slotValue[slot] = ++idleValue;
    q->Signal(idle, idleValue);
    waitFor(idleValue);
    return true;
  }

  void midFrame(const FramePacket& p) {
    Set& s = set[p.frame % kSets];
    begin(p.frame, 0);
    if (sh->work & kTransform) {
      const UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      cl->SetDescriptorHeaps(1, &heap);
      cl->SetComputeRootSignature(rs);
      cl->SetPipelineState(transform);
      D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
      h.ptr += UINT64(p.frame % kSets) * kDescriptors * inc;
      cl->SetComputeRootDescriptorTable(0, h);
      const float n = float(p.frame % 1024);
      cl->SetComputeRoot32BitConstants(1, 1, &n, 0);
      cl->Dispatch((W + 7) / 8, (H + 7) / 8, 1);
      uavBarrier(s.output);
    }
    if (sh->work & kDlaa) {
      srParams.res(NVSDK_NGX_Parameter_Color, s.color);
      srParams.res(NVSDK_NGX_Parameter_Depth, s.depth);
      srParams.res(NVSDK_NGX_Parameter_MotionVectors, s.motion);
      srParams.res(NVSDK_NGX_Parameter_Output, s.output);
      srParams.f(NVSDK_NGX_Parameter_Jitter_Offset_X, p.jitter[0]);
      srParams.f(NVSDK_NGX_Parameter_Jitter_Offset_Y, p.jitter[1]);
      const float mv = sh->badMv == 1 ? 0.0f : sh->badMv == 2 ? -1.0f : 1.0f;
      srParams.f(NVSDK_NGX_Parameter_MV_Scale_X, mv);
      srParams.f(NVSDK_NGX_Parameter_MV_Scale_Y, mv);
      srParams.f(NVSDK_NGX_Parameter_Sharpness, 0.0f);
      srParams.i(NVSDK_NGX_Parameter_Reset, srFirst || p.reset);
      srParams.ui(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, W);
      srParams.ui(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, H);
      srParams.f(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0f);
      srParams.f(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0f);
      NVSDK_NGX_Result r = ngx.eval(cl, sr, srParams.p, nullptr);
      if (NVSDK_NGX_FAILED(r)) logf("DLAA evaluate -> 0x%x (frame %llu)", r, (unsigned long long)p.frame);
      srFirst = false;
      uavBarrier(s.output);
    }
    submit(midValue(p.frame), midValue(p.frame));
  }

  void endFrame(const FramePacket& p) {
    Set& s = set[p.frame % kSets];
    begin(p.frame, 1);
    static float m[5][16];
    memcpy(m[0], p.viewToClip, 64);
    memcpy(m[1], p.clipToView, 64);
    memcpy(m[2], p.clipToPrev, 64);
    memcpy(m[3], p.prevToClip, 64);
    static float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    for (unsigned i = 1; i <= p.fgCount; ++i) {
      NgxParams& g = fgParams;
      g.reset();
      g.res(NVSDK_NGX_DLSSG_Parameter_Backbuffer, s.final_);
      g.res(NVSDK_NGX_DLSSG_Parameter_Depth, s.depth);
      g.res(NVSDK_NGX_DLSSG_Parameter_MVecs, s.motion);
      g.res(NVSDK_NGX_DLSSG_Parameter_OutputInterpolated, s.gen[i - 1]);
      g.ui(NVSDK_NGX_DLSSG_Parameter_MultiFrameCount, p.fgCount);
      g.ui(NVSDK_NGX_DLSSG_Parameter_MultiFrameIndex, i);
      g.ptr(NVSDK_NGX_DLSSG_Parameter_CameraViewToClip, m[0]);
      g.ptr(NVSDK_NGX_DLSSG_Parameter_ClipToCameraView, m[1]);
      g.ptr(NVSDK_NGX_DLSSG_Parameter_ClipToLensClip, ident);
      g.ptr(NVSDK_NGX_DLSSG_Parameter_ClipToPrevClip, m[2]);
      g.ptr(NVSDK_NGX_DLSSG_Parameter_PrevClipToClip, m[3]);
      g.f(NVSDK_NGX_DLSSG_Parameter_MvecScaleX, sh->badMv == 1 ? 0.0f : sh->badMv == 2 ? -1.0f : 1.0f);  // vectors are in pixels
      g.f(NVSDK_NGX_DLSSG_Parameter_MvecScaleY, sh->badMv == 1 ? 0.0f : sh->badMv == 2 ? -1.0f : 1.0f);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraPosX, p.camPos[0]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraPosY, p.camPos[1]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraPosZ, p.camPos[2]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraRightX, p.camRight[0]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraRightY, p.camRight[1]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraRightZ, p.camRight[2]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraUpX, p.camUp[0]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraUpY, p.camUp[1]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraUpZ, p.camUp[2]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraFwdX, p.camFwd[0]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraFwdY, p.camFwd[1]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraFwdZ, p.camFwd[2]);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraNear, p.camNear);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraFar, 100000.0f);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraFOV, p.camFov);
      g.f(NVSDK_NGX_DLSSG_Parameter_CameraAspectRatio, float(W) / float(H));
      g.f(NVSDK_NGX_DLSSG_Parameter_MvecInvalidValue, 1.17549435e-38f);
      g.ui(NVSDK_NGX_DLSSG_Parameter_CameraMotionIncluded, 1);
      g.ui(NVSDK_NGX_DLSSG_Parameter_ColorBuffersHDR, sh->fgHdr);
      g.ui(NVSDK_NGX_DLSSG_Parameter_Reset, fgFirst || p.reset);
      g.ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectWidth, W);
      g.ui(NVSDK_NGX_DLSSG_Parameter_MVecsSubrectHeight, H);
      g.ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectWidth, W);
      g.ui(NVSDK_NGX_DLSSG_Parameter_DepthSubrectHeight, H);
      g.ull(NVSDK_NGX_DLSSG_Parameter_BackbufferFrameID, p.frame);
      NVSDK_NGX_Result r = ngx.eval(cl, fg, g.p, nullptr);
      if (NVSDK_NGX_FAILED(r)) logf("frame generation evaluate -> 0x%x (frame %llu)", r, (unsigned long long)p.frame);
      uavBarrier(s.gen[i - 1]);
    }
    fgFirst = false;
    submit(endValue(p.frame), endValue(p.frame));
    if (!sh->present) return;
    endDone[p.frame % kRing] = idleValue;
    generated = p.frame;
    SetEvent(windowWork);
  }

  // Thread that owns the helper's window. Same pacing as the program's own presenter.
  static DWORD WINAPI showEntry(void* p) {
    static_cast<Helper*>(p)->showFrames();
    return 0;
  }
  void showFrames() {
    window.sh = sh;
    window.dev = dev;
    const bool ahead = sh->present == 3;
    early.sh = sh, early.dev = dev, early.interop = interop;
    if (ahead ? !early.init(W, H, set[0].final_->GetDesc().Format) : !window.init(fac, W, H, set[0].final_->GetDesc().Format)) return;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const double step = 1000.0 / sh->cap / (sh->fgMax + 1);
    double lastDue = 0;
    for (uint64_t n = sh->firstFrame; n <= sh->lastFrame; ++n) {
      while (generated < n) WaitForSingleObject(windowWork, 20);
      const uint64_t v = endDone[n % kRing];
      if (idle->GetCompletedValue() < v) {
        idle->SetEventOnCompletion(v, ready);
        WaitForSingleObject(ready, 1000);
      }
      EarlyWindow::Picture* copies[kMaxGen + 1] = {};
      if (ahead)
        for (unsigned g = 0; g <= sh->fgMax; ++g) copies[g] = early.copy(g < sh->fgMax ? set[n % kSets].gen[g] : set[n % kSets].final_);
      const double error = sh->arrival[n % kRing] + sh->hold - (lastDue + step);
      lastDue += fabs(error) > 40 ? error : std::max(-0.04 * step, std::min(0.04 * step, 0.1 * error));
      for (unsigned g = 0; g <= sh->fgMax; ++g) {
        lastDue = std::max(lastDue + step, qpcMs());
        if (ahead) early.show(copies[g], n, g == sh->fgMax, lastDue);
        else window.show(g < sh->fgMax ? set[n % kSets].gen[g] : set[n % kSets].final_, n, g < sh->fgMax ? int(g) + 1 : 0, lastDue);
      }
      if (!ahead) window.wait(window.value);  // the pictures may be overwritten after this
      InterlockedExchange64(&sh->presented, LONG64(n));
    }
    ahead ? early.report() : window.report();
  }

  void updateCpu() {
    FILETIME a, b, k, u;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    auto v = [](FILETIME f) { return (LONG64(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    InterlockedExchange64(&sh->helperCpu100ns, v(k) + v(u));
  }

  HANDLE showThread = nullptr;
  int run() {
    LONG gen = 0;
    uint64_t next = 1;
    uint32_t rnd = 12345;
    for (;;) {
      if (sh->quit) break;
      const LONG g = InterlockedCompareExchange(&sh->generation, 0, 0);
      if (g != gen) {
        const bool ok = openGeneration();
        gen = g;
        next = sh->firstFrame;
        if (ok && sh->present && !windowWork) {  // this path does not follow a resize
          windowWork = CreateEventW(nullptr, FALSE, FALSE, nullptr);
          InterlockedExchange64(&sh->presented, LONG64(next) - 1);
          showThread = CreateThread(nullptr, 0, showEntry, this, 0, nullptr);
        }
        InterlockedExchange(&sh->ackOk, ok);
        InterlockedExchange(&sh->ack, g);
        if (!ok) return 2;
        continue;
      }
      const uint64_t published = uint64_t(InterlockedCompareExchange64(&sh->published, 0, 0));
      if (gen && next <= published) {
        const FramePacket p = sh->packet[next % kRing];
        if (sh->fault && p.frame == sh->faultFrame) {
          logf("injected fault %u at frame %llu", sh->fault, (unsigned long long)p.frame);
          if (sh->fault == kCrash) *(volatile int*)nullptr = 1;
          if (sh->fault == kExit) TerminateProcess(GetCurrentProcess(), 7);
          if (sh->fault == kHang) Sleep(INFINITE);
        }
        if (sh->delayUs) {  // random lateness, to provoke ordering mistakes
          rnd = rnd * 1664525u + 1013904223u;
          const uint32_t us = (rnd >> 8) % sh->delayUs;
          if (us >= 1000) Sleep(us / 1000);
        }
        if (sh->work & (kTransform | kDlaa)) midFrame(p);
        if (sh->work & kFrameGen) endFrame(p);
        ++next;
        if ((next & 31) == 0) updateCpu();
        continue;
      }
      HANDLE h[2] = {wake, parent};
      if (WaitForMultipleObjects(2, h, FALSE, 1000) == WAIT_OBJECT_0 + 1) {
        logf("the program is gone, leaving");
        TerminateProcess(GetCurrentProcess(), 0);
      }
    }
    if (showThread) WaitForSingleObject(showThread, 3000);
    waitIdle();
    for (int s = 0; s < kSlots; ++s) collect(s);
    updateCpu();
    releaseGeneration();
    logf("clean exit after frame %llu", (unsigned long long)(next - 1));
    return 0;
  }
};

int wmain(int argc, wchar_t** argv) {
  if (argc < 4) return 1;
  static Helper h;
  HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, argv[1]);
  h.sh = map ? static_cast<Shared*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared))) : nullptr;
  if (!h.sh || h.sh->magic != kMagic || h.sh->size != sizeof(Shared)) return logf("bad mapping"), 1;
  h.wake = OpenEventW(SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, argv[2]);
  h.parent = OpenProcess(SYNCHRONIZE, FALSE, h.sh->parentPid);
  h.ngxDir = argv[3];
  if (!h.wake || !h.parent) return logf("bad handles"), 1;
  if (!h.init()) {
    InterlockedExchange(&h.sh->ackOk, 0);
    InterlockedExchange(&h.sh->ack, -1);
    return 2;
  }
  const int rc = h.run();
  // Skip D3D12 and NGX teardown at exit: the process ends here and the driver reclaims everything.
  fflush(stdout);
  TerminateProcess(GetCurrentProcess(), rc);
  return rc;
}
