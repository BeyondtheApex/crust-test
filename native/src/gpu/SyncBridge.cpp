/**
 * @file SyncBridge.cpp
 * @brief GPU 系统 C API 实现
 */

#include "gpu/SyncBridge.h"
#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ComputeEngine.h"

#include <cstring>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // C API 实现
    // ============================================================================

    CRUST_API int32_t crust_gpu_initialize()
    {
      // 初始化 VulkanCore
      GpuResult result = VulkanCore::instance().initialize();
      if (result != GpuResult::Success)
      {
        return static_cast<int32_t>(result);
      }

      // 初始化 ResourceSystem
      result = ResourceSystem::instance().initialize();
      if (result != GpuResult::Success)
      {
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
      }

      // 初始化 PipelineSystem
      result = PipelineSystem::instance().initialize();
      if (result != GpuResult::Success)
      {
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
      }

      // 初始化 ComputeEngine
      result = ComputeEngine::instance().initialize();
      if (result != GpuResult::Success)
      {
        PipelineSystem::instance().shutdown();
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
      }

      return 0;
    }

    CRUST_API void crust_gpu_shutdown()
    {
      ComputeEngine::instance().shutdown();
      PipelineSystem::instance().shutdown();
      ResourceSystem::instance().shutdown();
      VulkanCore::instance().shutdown();
    }

    CRUST_API int32_t crust_gpu_is_available()
    {
      return VulkanCore::instance().isInitialized() ? 1 : 0;
    }

    CRUST_API int32_t crust_gpu_get_device_name(char *buffer, int32_t bufferSize)
    {
      if (!VulkanCore::instance().isInitialized())
      {
        return 0;
      }

      const auto &caps = VulkanCore::instance().getDeviceCapabilities();
      size_t len = caps.deviceName.length();

      if (buffer && bufferSize > 0)
      {
        size_t copyLen = (len < static_cast<size_t>(bufferSize - 1)) ? len : (bufferSize - 1);
        memcpy(buffer, caps.deviceName.c_str(), copyLen);
        buffer[copyLen] = '\0';
        return static_cast<int32_t>(copyLen);
      }

      return static_cast<int32_t>(len);
    }

  } // namespace gpu
} // namespace crust

#else // !CRUST_USE_VULKAN

// Stub implementations when Vulkan is not available
extern "C" {
  CRUST_API int32_t crust_gpu_initialize() { return -1; }
  CRUST_API void crust_gpu_shutdown() {}
  CRUST_API int32_t crust_gpu_is_available() { return 0; }
  CRUST_API int32_t crust_gpu_get_device_name(char *, int32_t) { return 0; }
}

#endif // CRUST_USE_VULKAN
