// SPDX-License-Identifier: GPL-2.0-or-later
// gp7video::GetShaderCacheInfo: what the renderer's shader cache files are tied to (see
// video_core.hpp), so the host can tell when the driver-specific files no longer match.
#include "gp7video/video_core.hpp"

#include <algorithm>

#include <fmt/format.h>

#include "VideoCommon/GXPipelineTypes.h"
#include "VideoCommon/ShaderGenCommon.h"
#include "VideoCommon/VideoBackendBase.h"
#include "VideoCommon/VideoConfig.h"

#ifdef HAS_VULKAN
#include "VideoBackends/Vulkan/VulkanContext.h"
#endif

#ifdef _WIN32
#include <windows.h>
#include <dxgi.h>
#endif

namespace gp7video
{
namespace
{
#ifdef _WIN32
// Adapter name, ids and user-mode driver version of the DXGI adapter the D3D backends use
// (g_Config.iAdapter). dxgi.dll is loaded here, as Dolphin's D3DCommon does.
std::string DxgiAdapterDescription(int index)
{
  using CreateFactory = HRESULT(WINAPI*)(REFIID, void**);
  HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
  if (!dxgi)
    return "dxgi unavailable";
  std::string out = "adapter unknown";
  const auto create = reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory1"));
  IDXGIFactory1* factory = nullptr;
  if (create && SUCCEEDED(create(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))))
  {
    IDXGIAdapter1* adapter = nullptr;
    if (factory->EnumAdapters1(static_cast<UINT>(std::max(index, 0)), &adapter) == S_OK ||
        factory->EnumAdapters1(0, &adapter) == S_OK)
    {
      DXGI_ADAPTER_DESC1 desc{};
      adapter->GetDesc1(&desc);
      char name[256] = {};
      WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr,
                          nullptr);
      LARGE_INTEGER umd{};
      std::string driver = "unknown";
      if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
      {
        const auto v = static_cast<unsigned long long>(umd.QuadPart);
        driver = fmt::format("{}.{}.{}.{}", v >> 48, (v >> 32) & 0xFFFF, (v >> 16) & 0xFFFF,
                             v & 0xFFFF);
      }
      out = fmt::format("{} vendor {:04X} device {:04X} subsys {:08X} rev {} driver {}", name,
                        desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Revision, driver);
      adapter->Release();
    }
    factory->Release();
  }
  FreeLibrary(dxgi);
  return out;
}
#endif
}  // namespace

ShaderCacheInfo GetShaderCacheInfo()
{
  ShaderCacheInfo info;
  if (!g_video_backend)
    return info;
  info.backend = g_video_backend->GetConfigName();
  info.uid_version = VideoCommon::GX_PIPELINE_UID_VERSION;
  info.host_config = fmt::format("{:06X}", ShaderHostConfig::GetCurrent().bits);
  switch (g_backend_info.api_type)
  {
  case APIType::Vulkan:
    info.api = "Vulkan";
#ifdef HAS_VULKAN
    if (Vulkan::g_vulkan_context)
    {
      const auto& d = Vulkan::g_vulkan_context->GetDeviceInfo();
      std::string uuid;
      for (u8 b : d.pipelineCacheUUID)
        uuid += fmt::format("{:02x}", b);
      // pipelineCacheUUID is what a driver's pipeline cache is valid for (it changes with the
      // driver build); Dolphin's PhysicalDeviceInfo leaves driverVersion unset.
      info.device = fmt::format("{} vendor {:04X} device {:04X} pipeline cache {}", d.deviceName,
                                d.vendorID, d.deviceID, uuid);
    }
#endif
    break;
  case APIType::D3D:
    info.api = "D3D";
#ifdef _WIN32
    info.device = DxgiAdapterDescription(g_Config.iAdapter);
#endif
    break;
  case APIType::Metal:
    info.api = "Metal";
    if (const auto index = static_cast<size_t>(std::max(g_Config.iAdapter, 0));
        index < g_backend_info.Adapters.size())
      info.device = g_backend_info.Adapters[index];
    break;
  default:
    info.api = "";  // Null: no cache files
    break;
  }
  return info;
}
UidCacheFormat GetUidCacheFormat()
{
  UidCacheFormat format;
  format.version = VideoCommon::GX_PIPELINE_UID_VERSION;
  format.magic = 0x44495550;       // PUID, ShaderCache::LoadPipelineUIDCache
  format.uber_magic = 0x44495555;  // UUID, ShaderCache::LoadUberPipelineUIDCache
  format.record_size = sizeof(VideoCommon::SerializedGXPipelineUid);
  format.uber_record_size = sizeof(VideoCommon::SerializedGXUberPipelineUid);
  return format;
}
}  // namespace gp7video
