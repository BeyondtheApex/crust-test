/**
 * @file SyncBridge.h
 * @brief GPU 系统 C API — 供 Java FFM 调用
 *
 * 仅保留初始化/关闭/查询 C API。
 * 内部直接调用 VulkanCore / ResourceSystem / PipelineSystem / ComputeEngine。
 */

#pragma once

#include "GpuCommon.h"
#include "crust_core.h"

#ifdef CRUST_USE_VULKAN

#include <cstdint>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // C API（供 FFM 调用）
    // ============================================================================

    extern "C"
    {

      /**
       * @brief 初始化 GPU 系统（VulkanCore → ResourceSystem → PipelineSystem → ComputeEngine）
       * @return 0 成功，非 0 失败
       */
      CRUST_API int32_t crust_gpu_initialize();

      /**
       * @brief 关闭 GPU 系统
       */
      CRUST_API void crust_gpu_shutdown();

      /**
       * @brief 检查 GPU 是否可用
       * @return 1 可用，0 不可用
       */
      CRUST_API int32_t crust_gpu_is_available();

      /**
       * @brief 获取 GPU 设备名称
       * @param buffer 输出缓冲区
       * @param bufferSize 缓冲区大小
       * @return 实际写入的字节数
       */
      CRUST_API int32_t crust_gpu_get_device_name(char *buffer, int32_t bufferSize);

    } // extern "C"

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
