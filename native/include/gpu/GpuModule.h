/**
 * @file GpuModule.h
 * @brief GPU 计算模块统一入口
 * 
 * 包含所有 GPU 相关功能的头文件。
 * 使用时只需包含此文件即可。
 */

#pragma once

#ifdef CRUST_USE_VULKAN

// 公共定义
#include "GpuCommon.h"

// 核心模块
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "PipelineSystem.h"
#include "ComputeEngine.h"
#include "SyncBridge.h"

namespace crust {
namespace gpu {

/**
 * @brief 初始化整个 GPU 系统
 * 
 * 按正确顺序初始化所有模块：
 * 1. VulkanCore
 * 2. ResourceSystem  
 * 3. PipelineSystem
 * 4. ComputeEngine
 * 5. SyncBridge
 * 
 * @param config 配置参数
 * @return 操作结果
 */
inline GpuResult initializeGpuSystem(const GpuConfig& config = GpuConfig{}) {
    // 初始化 VulkanCore
    GpuResult result = VulkanCore::instance().initialize(config);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 初始化 ResourceSystem
    result = ResourceSystem::instance().initialize(config.stagingBufferSize);
    if (result != GpuResult::Success) {
        VulkanCore::instance().shutdown();
        return result;
    }
    
    // 初始化 PipelineSystem
    result = PipelineSystem::instance().initialize();
    if (result != GpuResult::Success) {
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return result;
    }
    
    // 初始化 ComputeEngine
    result = ComputeEngine::instance().initialize();
    if (result != GpuResult::Success) {
        PipelineSystem::instance().shutdown();
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return result;
    }
    
    // 初始化 SyncBridge
    result = SyncBridge::instance().initialize(config.maxFramesInFlight);
    if (result != GpuResult::Success) {
        ComputeEngine::instance().shutdown();
        PipelineSystem::instance().shutdown();
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return result;
    }
    
    return GpuResult::Success;
}

/**
 * @brief 关闭整个 GPU 系统
 * 
 * 按正确顺序关闭所有模块（初始化的逆序）。
 */
inline void shutdownGpuSystem() {
    SyncBridge::instance().shutdown();
    ComputeEngine::instance().shutdown();
    PipelineSystem::instance().shutdown();
    ResourceSystem::instance().shutdown();
    VulkanCore::instance().shutdown();
}

/**
 * @brief 检查 GPU 系统是否可用
 */
inline bool isGpuAvailable() {
    return VulkanCore::instance().isInitialized();
}

/**
 * @brief 获取 GPU 设备名称
 */
inline const std::string& getGpuDeviceName() {
    static const std::string empty;
    if (!VulkanCore::instance().isInitialized()) {
        return empty;
    }
    return VulkanCore::instance().getDeviceCapabilities().deviceName;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN