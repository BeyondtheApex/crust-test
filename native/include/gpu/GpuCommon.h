/**
 * @file GpuCommon.h
 * @brief GPU 模块公共头文件 - 类型定义与前向声明
 *
 * 本文件定义 GPU 计算模块的公共类型、错误码和宏。
 * 所有 GPU 子模块都应该包含此头文件。
 */

#pragma once

#ifdef CRUST_USE_VULKAN

// ============================================================================
// Vulkan 头文件配置 - 必须在包含 vulkan.h 之前
// ============================================================================

// 使用 VOLK 作为函数加载器，禁用 Vulkan 原型声明
#define VK_NO_PROTOTYPES

// 平台特定定义
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#elif defined(__linux__)
#define VK_USE_PLATFORM_XLIB_KHR
#elif defined(__APPLE__)
#define VK_USE_PLATFORM_METAL_EXT
#endif

// VOLK - Vulkan 函数加载器 (必须首先包含)
#include <volk.h>

// VMA - Vulkan Memory Allocator
#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#include <vk_mem_alloc.h>

// GLM - 数学库 (与 GLSL 兼容)
#define GLM_FORCE_RADIANS
#define GLM_FORCE_DEPTH_ZERO_TO_ONE // Vulkan 使用 0-1 深度范围
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

// Vulkan-Hpp RAII 包装器 (可选)
#ifdef CRUST_HAS_VULKAN_HPP
#define VULKAN_HPP_DISPATCH_LOADER_DYNAMIC 1
#define VULKAN_HPP_NO_CONSTRUCTORS
#include <vulkan/vulkan.hpp>
#include <vulkan/vulkan_raii.hpp>
#endif

#include <cstdint>
#include <string>
#include <memory>
#include <vector>
#include <functional>
#include <optional>

// 包含 Logger 用于 GPU 模块日志
#include "../Logger.h"

// ============================================================================
// GPU 模块日志宏 - 使用统一的 "GPU" 类别
// ============================================================================

// GPU_LOG_DEBUG 宏在 Release 模式下完全消除，避免参数求值开销
// 使用 NDEBUG 標準宏判斷（CMake Release/RelWithDebInfo 會自動定義 NDEBUG）
#ifdef NDEBUG
// Release 模式: GPU_LOG_DEBUG 完全消除，連參數都不求值
// 使用 do {} while(0) 確保語法正確且編譯器可完全優化掉
#define GPU_LOG_DEBUG(fmt, ...) \
  do                            \
  {                             \
    (void)sizeof(fmt);          \
  } while (0)
#else
// Debug 模式: 正常輸出 DEBUG 級別日誌
#define GPU_LOG_DEBUG(fmt, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_DEBUG, "GPU", fmt, ##__VA_ARGS__)
#endif

#define GPU_LOG_INFO(fmt, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_INFO, "GPU", fmt, ##__VA_ARGS__)
#define GPU_LOG_WARN(fmt, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_WARN, "GPU", fmt, ##__VA_ARGS__)
#define GPU_LOG_ERROR(fmt, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_ERROR, "GPU", fmt, ##__VA_ARGS__)

// ============================================================================
// GPU Debug 配置
// ============================================================================

/**
 * @brief 啟用 GPU debug readback 模式
 *
 * 當設為 1 時:
 *   - 中間數據 SSBO 使用 HostVisible，允許 CPU 讀取 debug
 *   - Phase 1/2/3 分段提交等待，便於定位問題
 *   - RegionPool 使用 HostVisible 持久映射
 *
 * 當設為 0 時 (Production/Release):
 *   - 中間數據 SSBO 使用 Device Local (GPU Only)，性能最優
 *   - Phase 1/2/3 串聯執行，無需 CPU 介入
 *   - RegionPool 使用 Device Local
 *
 * 注意：此宏由 CMake 的 CRUST_GPU_DEBUG_READBACK 選項控制
 *       僅在 CMake 未定義時才使用下面的預設值
 */
#ifndef CRUST_GPU_DEBUG_READBACK
#define CRUST_GPU_DEBUG_READBACK 0 // Production 模式: 禁用中間數據讀回，GPU 串聯執行
#endif

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 错误码定义
    // ============================================================================

    /**
     * @brief GPU 操作结果码
     */
    enum class GpuResult : int32_t
    {
      Success = 0, // 操作成功

      // 初始化错误 (1xx)
      ErrorNotInitialized = 100,     // GPU 系统未初始化
      ErrorVulkanNotAvailable = 101, // Vulkan 运行时不可用
      ErrorNoSuitableDevice = 102,   // 没有找到合适的 GPU
      ErrorDeviceLost = 103,         // GPU 设备丢失
      ErrorOutOfDeviceMemory = 104,  // GPU 显存不足
      ErrorOutOfHostMemory = 105,    // CPU 内存不足
      ErrorInvalidParameter = 106,   // 无效的参数

      // Shader 错误 (2xx)
      ErrorShaderCompileFailed = 200,  // Shader 编译失败
      ErrorShaderLinkFailed = 201,     // Shader 链接失败
      ErrorPipelineCreateFailed = 202, // 管线创建失败
      ErrorInvalidSPIRV = 203,         // 无效的 SPIR-V 代码

      // 资源错误 (3xx)
      ErrorBufferAllocationFailed = 300,  // Buffer 分配失败
      ErrorDescriptorPoolExhausted = 301, // 描述符池耗尽
      ErrorInvalidResource = 302,         // 无效的资源句柄

      // 执行错误 (4xx)
      ErrorCommandBufferFailed = 400, // 命令缓冲区录制失败
      ErrorSubmitFailed = 401,        // 提交失败
      ErrorTimeout = 402,             // 等待超时
      ErrorFenceSignalFailed = 403,   // Fence 信号失败

      // 通用错误
      ErrorUnknown = -1 // 未知错误
    };

    /**
     * @brief 将 VkResult 转换为 GpuResult
     */
    inline GpuResult fromVkResult(VkResult vkResult)
    {
      switch (vkResult)
      {
      case VK_SUCCESS:
      case VK_SUBOPTIMAL_KHR:
        return GpuResult::Success;
      case VK_ERROR_OUT_OF_DEVICE_MEMORY:
        return GpuResult::ErrorOutOfDeviceMemory;
      case VK_ERROR_OUT_OF_HOST_MEMORY:
        return GpuResult::ErrorOutOfHostMemory;
      case VK_ERROR_DEVICE_LOST:
        return GpuResult::ErrorDeviceLost;
      case VK_TIMEOUT:
        return GpuResult::ErrorTimeout;
      default:
        return GpuResult::ErrorUnknown;
      }
    }

    /**
     * @brief 获取错误码的字符串描述
     */
    inline const char *gpuResultToString(GpuResult result)
    {
      switch (result)
      {
      case GpuResult::Success:
        return "Success";
      case GpuResult::ErrorNotInitialized:
        return "GPU system not initialized";
      case GpuResult::ErrorVulkanNotAvailable:
        return "Vulkan runtime not available";
      case GpuResult::ErrorNoSuitableDevice:
        return "No suitable GPU device found";
      case GpuResult::ErrorDeviceLost:
        return "GPU device lost";
      case GpuResult::ErrorOutOfDeviceMemory:
        return "Out of GPU memory";
      case GpuResult::ErrorOutOfHostMemory:
        return "Out of host memory";
      case GpuResult::ErrorShaderCompileFailed:
        return "Shader compilation failed";
      case GpuResult::ErrorShaderLinkFailed:
        return "Shader link failed";
      case GpuResult::ErrorPipelineCreateFailed:
        return "Pipeline creation failed";
      case GpuResult::ErrorInvalidSPIRV:
        return "Invalid SPIR-V code";
      case GpuResult::ErrorBufferAllocationFailed:
        return "Buffer allocation failed";
      case GpuResult::ErrorDescriptorPoolExhausted:
        return "Descriptor pool exhausted";
      case GpuResult::ErrorInvalidResource:
        return "Invalid resource handle";
      case GpuResult::ErrorCommandBufferFailed:
        return "Command buffer recording failed";
      case GpuResult::ErrorSubmitFailed:
        return "Submit failed";
      case GpuResult::ErrorTimeout:
        return "Operation timed out";
      case GpuResult::ErrorFenceSignalFailed:
        return "Fence signal failed";
      default:
        return "Unknown error";
      }
    }

    // ============================================================================
    // 句柄类型定义
    // ============================================================================

    // 使用 uint64_t 作为不透明句柄，方便 FFM 传递
    using BufferHandle = uint64_t;
    using PipelineHandle = uint64_t;
    using DescriptorSetHandle = uint64_t;
    using SemaphoreHandle = uint64_t;

    constexpr BufferHandle INVALID_BUFFER_HANDLE = 0;
    constexpr PipelineHandle INVALID_PIPELINE_HANDLE = 0;
    constexpr DescriptorSetHandle INVALID_DESCRIPTOR_SET_HANDLE = 0;
    constexpr SemaphoreHandle INVALID_SEMAPHORE_HANDLE = 0;

    // ============================================================================
    // 配置结构体
    // ============================================================================

    /**
     * @brief GPU 初始化配置
     */
    struct GpuConfig
    {
      bool enableValidation = true;                // 启用验证层 (开发时应开启)
      bool preferDiscreteGpu = true;               // 优先选择独立显卡
      bool enableDebugNames = true;                // 启用对象命名 (调试用)
      uint32_t maxFramesInFlight = 2;              // 同时进行的帧数
      size_t stagingBufferSize = 64 * 1024 * 1024; // Staging buffer 大小 (64MB)
    };

    // ============================================================================
    // 前向声明
    // ============================================================================

    class VulkanCore;
    class ResourceSystem;
    class PipelineSystem;
    class ComputeEngine;
    class SyncBridge;

// ============================================================================
// 工具宏
// ============================================================================

// 检查 Vulkan 调用结果并在失败时返回
#define VK_CHECK(call, errorResult) \
  do                                \
  {                                 \
    VkResult result_ = (call);      \
    if (result_ != VK_SUCCESS)      \
    {                               \
      return errorResult;           \
    }                               \
  } while (0)

// 检查 Vulkan 调用结果并在失败时跳转到错误处理
#define VK_CHECK_GOTO(call, label) \
  do                               \
  {                                \
    VkResult result_ = (call);     \
    if (result_ != VK_SUCCESS)     \
    {                              \
      goto label;                  \
    }                              \
  } while (0)

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
