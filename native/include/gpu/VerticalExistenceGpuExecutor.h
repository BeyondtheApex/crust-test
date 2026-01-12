/**
 * @file VerticalExistenceGpuExecutor.h
 * @brief GPU 垂直存在性扫描执行器
 * 
 * 负责在 GPU 上执行：
 * 1. 粗粒度存在性扫描 (每 16 方块采样)
 * 2. 精细表面采样 (表面带内每 4 方块采样)
 * 
 * 这些信息供 Aquifer 系统和天空光系统使用。
 */

#ifndef CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H
#define CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceMap.h"
#include "gpu/vertical_existence_config.h"

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <string>
#include <vector>

namespace crust {

// 前向声明
namespace generator {
    class DensityIR;
}

namespace gpu {

// ============================================================================
// 配置结构
// ============================================================================

/**
 * @struct VerticalExistenceExecutorConfig
 * @brief 垂直存在性扫描执行器配置
 */
struct VerticalExistenceExecutorConfig {
    /// 世界最小 Y (方块)
    int32_t minWorldY = WORLD_MIN_Y;
    
    /// 世界最大 Y (方块)
    int32_t maxWorldY = WORLD_MAX_Y;
    
    /// 海平面高度
    int32_t seaLevel = DEFAULT_SEA_LEVEL;
    
    /// 是否启用精细表面采样
    bool enableFineSurface = true;
    
    /// 最大批处理 Chunk 数量
    int32_t maxBatchSize = 64;
};

/**
 * @struct VerticalExistenceRequest
 * @brief 垂直存在性扫描请求
 */
struct VerticalExistenceRequest {
    /// Chunk 世界坐标
    int32_t chunkX;
    int32_t chunkZ;
    
    /// 输出数据指针 (由调用者分配)
    VerticalExistenceData* output;
};

// ============================================================================
// GPU UBO 结构 (与 Shader 保持一致)
// ============================================================================

/**
 * @struct VerticalScanParamsUBO
 * @brief 垂直扫描参数 UBO
 */
struct alignas(16) VerticalScanParamsUBO {
    int32_t chunkWorldX;      // Chunk 世界 X 坐标 (方块)
    int32_t chunkWorldZ;      // Chunk 世界 Z 坐标 (方块)
    int32_t minWorldY;        // 世界最小 Y
    int32_t maxWorldY;        // 世界最大 Y
    
    int32_t coarseSampleInterval;  // 粗粒度采样间隔
    int32_t fineSampleInterval;    // 精细采样间隔
    int32_t surfaceBandBlocks;     // 表面带范围 (方块)
    int32_t seaLevel;              // 海平面高度
};

// ============================================================================
// GPU 执行器类
// ============================================================================

/**
 * @class VerticalExistenceGpuExecutor
 * @brief GPU 垂直存在性扫描执行器
 * 
 * 生命周期：
 * 1. 创建实例
 * 2. 调用 initialize() 初始化 Vulkan 资源
 * 3. 多次调用 execute() 处理 Chunk 批次
 * 4. 调用 shutdown() 释放资源
 */
class VerticalExistenceGpuExecutor {
public:
    VerticalExistenceGpuExecutor() = default;
    ~VerticalExistenceGpuExecutor();
    
    // 禁止拷贝
    VerticalExistenceGpuExecutor(const VerticalExistenceGpuExecutor&) = delete;
    VerticalExistenceGpuExecutor& operator=(const VerticalExistenceGpuExecutor&) = delete;
    
    /**
     * 初始化执行器
     * @param ir 密度 IR (用于生成采样 Shader)
     * @param config 配置参数
     * @return 成功返回 Success
     */
    GpuResult initialize(const generator::DensityIR& ir, 
                         const VerticalExistenceExecutorConfig& config);
    
    /**
     * 执行垂直存在性扫描
     * @param requests 请求数组
     * @param count 请求数量
     * @return 成功返回 Success
     */
    GpuResult execute(const VerticalExistenceRequest* requests, size_t count);
    
    /**
     * 同步等待所有操作完成
     */
    void waitIdle();
    
    /**
     * 释放所有资源
     */
    void shutdown();
    
    /**
     * 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
private:
    // ========================================================================
    // 初始化辅助方法
    // ========================================================================
    
    GpuResult createDescriptorSetLayouts();
    GpuResult createPipelineLayouts();
    GpuResult compileCoarseScanShader(const generator::DensityIR& ir);
    GpuResult compileFineSurfaceShader(const generator::DensityIR& ir);
    GpuResult createPipelines();
    GpuResult createBuffers();
    GpuResult allocateDescriptorSets();
    GpuResult createCommandResources();
    
    // ========================================================================
    // Shader 代码生成
    // ========================================================================
    
    std::string generateCoarseScanShader(const generator::DensityIR& ir);
    std::string generateFineSurfaceShader(const generator::DensityIR& ir);
    
    // ========================================================================
    // 执行辅助方法
    // ========================================================================
    
    GpuResult executeCoarseScan(const VerticalExistenceRequest* requests, size_t count);
    GpuResult executeFineSurface(const VerticalExistenceRequest* requests, size_t count);
    GpuResult readbackResults(const VerticalExistenceRequest* requests, size_t count);
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    bool m_initialized = false;
    VerticalExistenceExecutorConfig m_config;

#ifdef CRUST_USE_VULKAN
    // Vulkan 资源
    VkDescriptorSetLayout m_coarseDescSetLayout = VK_NULL_HANDLE;
    VkDescriptorSetLayout m_fineDescSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_coarsePipelineLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_finePipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_coarsePipeline = VK_NULL_HANDLE;
    VkPipeline m_finePipeline = VK_NULL_HANDLE;
    
    // Buffers
    VkBuffer m_paramsBuffer = VK_NULL_HANDLE;
    VkBuffer m_coarseOutputBuffer = VK_NULL_HANDLE;
    VkBuffer m_fineOutputBuffer = VK_NULL_HANDLE;
    VkBuffer m_stagingBuffer = VK_NULL_HANDLE;
    
    // VMA allocations
    VmaAllocation m_paramsAlloc = VK_NULL_HANDLE;
    VmaAllocation m_coarseOutputAlloc = VK_NULL_HANDLE;
    VmaAllocation m_fineOutputAlloc = VK_NULL_HANDLE;
    VmaAllocation m_stagingAlloc = VK_NULL_HANDLE;
    
    // Descriptor
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet m_coarseDescSet = VK_NULL_HANDLE;
    VkDescriptorSet m_fineDescSet = VK_NULL_HANDLE;
    
    // Command
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
    VkFence m_fence = VK_NULL_HANDLE;
#endif
};

} // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H
