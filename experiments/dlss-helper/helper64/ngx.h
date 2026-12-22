#pragma once
// Minimal NGX access without NVIDIA's import library: the core DLL is loaded from the driver's
// location and NVSDK_NGX_Parameter is called through its (MSVC-ordered) vtable, which a MinGW
// build cannot do through the SDK's class declaration.
// Reused from the author's `ac-dlss` project (tools/interop-test/dlssg_d3d12_test.cpp, src/dlss/ngx.cpp).
#include <windows.h>
#include <d3d12.h>
#include <nvsdk_ngx_defs.h>
#include <nvsdk_ngx_defs_dlssg.h>
#include <nvsdk_ngx_params.h>
#include <string>

struct NgxParams {
  NVSDK_NGX_Parameter* p = nullptr;
  template <typename F> F* slot(int i) const { return reinterpret_cast<F*>((*reinterpret_cast<void***>(p))[i]); }
  using P = NVSDK_NGX_Parameter*;
  void ptr(const char* n, void* v) { slot<void(P, const char*, void*)>(0)(p, n, v); }
  void res(const char* n, ID3D12Resource* v) { slot<void(P, const char*, ID3D12Resource*)>(1)(p, n, v); }
  void i(const char* n, int v) { slot<void(P, const char*, int)>(3)(p, n, v); }
  void ui(const char* n, unsigned v) { slot<void(P, const char*, unsigned)>(4)(p, n, v); }
  void f(const char* n, float v) { slot<void(P, const char*, float)>(6)(p, n, v); }
  void ull(const char* n, unsigned long long v) { slot<void(P, const char*, unsigned long long)>(7)(p, n, v); }
  int geti(const char* n) {
    int v = -1;
    slot<NVSDK_NGX_Result(P, const char*, int*)>(11)(p, n, &v);
    return v;
  }
  void reset() { slot<void(P)>(16)(p); }
};

struct Ngx {
  using Init = NVSDK_NGX_Result(__cdecl*)(unsigned long long, const wchar_t*, ID3D12Device*, NVSDK_NGX_Version,
                                          const NVSDK_NGX_FeatureCommonInfo*);  // order of the core's export
  using GetParams = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Parameter**);
  using Create = NVSDK_NGX_Result(__cdecl*)(ID3D12GraphicsCommandList*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*,
                                            NVSDK_NGX_Handle**);
  using Eval = NVSDK_NGX_Result(__cdecl*)(ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*,
                                          const NVSDK_NGX_Parameter*, void*);
  using Release = NVSDK_NGX_Result(__cdecl*)(NVSDK_NGX_Handle*);
  HMODULE dll = nullptr;
  Init init = nullptr;
  GetParams caps = nullptr, alloc = nullptr;
  Create create = nullptr;
  Eval eval = nullptr;
  Release release = nullptr;

  bool load(ID3D12Device* dev, const std::wstring& dir, NVSDK_NGX_Result* result) {
    wchar_t path[MAX_PATH];
    DWORD size = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", L"FullPath", RRF_RT_REG_SZ,
                     nullptr, path, &size) == ERROR_SUCCESS)
      dll = LoadLibraryW((std::wstring(path) + L"\\_nvngx.dll").c_str());
    if (!dll) dll = LoadLibraryW(L"_nvngx.dll");
    if (!dll) return false;
    auto get = [&](auto& fn, const char* n) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(dll, n)));
      return fn != nullptr;
    };
    if (!get(init, "NVSDK_NGX_D3D12_Init") || !get(caps, "NVSDK_NGX_D3D12_GetCapabilityParameters") ||
        !get(alloc, "NVSDK_NGX_D3D12_AllocateParameters") || !get(create, "NVSDK_NGX_D3D12_CreateFeature") ||
        !get(eval, "NVSDK_NGX_D3D12_EvaluateFeature") || !get(release, "NVSDK_NGX_D3D12_ReleaseFeature"))
      return false;
    const wchar_t* paths[] = {dir.c_str()};
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo.Path = paths;
    common.PathListInfo.Length = 1;
    *result = init(0x49504354455354ull, dir.c_str(), dev, NVSDK_NGX_Version_API, &common);
    return NVSDK_NGX_SUCCEED(*result);
  }
};
