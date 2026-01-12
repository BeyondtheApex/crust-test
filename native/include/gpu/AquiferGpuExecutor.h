/**
 * @file AquiferGpuExecutor.h
 * @brief GPU Aquifer (含水层) 系统执行器
 * 
 * 完全在 GPU 上实现原版 Minecraft 的 Aquifer 系统：
 * 1. 使用垂直存在性位图确定表面位置
 * 2. 计算含水层网格点
 * 3. 决定每个方块是水/岩浆/空气/石头
 * 
 * 依赖项：
 * - VerticalExistenceData (粗粒度位图 + 精细表面)
 * - DensityIR (barrierNoise, fluidLevelFloodedness 等)
 */

#ifndef CRUST_AQUIFER_GPU_EXECUTOR_H
#define CRUST_AQUIFER_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceMap.h"
#include "gpu/vertical_existence_config.h"

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <string>
#include <vector>

namespace crust {

namespace generator {
    class DensityIR;
}

namespace gpu {

// ============================================================================
// 配置结构
// ============================================================================

/**
 * @struct AquiferGpuConfig
 * @brief Aquifer GPU 执行器配置
 */
struct AquiferGpuConfig {
    /// 世界最小 Y
    int32_t minWorldY = WORLD_MIN_Y;
    
    /// 世界最大 Y
    int32_t maxWorldY = WORLD_MAX_Y;
    
    /// 海平面高度
    int32_t seaLevel = DEFAULT_SEA_LEVEL;
    
    /// 岩浆层阈值 Y
    int32_t lavaLevelY = LAVA_LEVEL_THRESHOLD;
    
    /// 是否启用 Aquifer (false = 简化水位处理)
    bool enableAquifer = true;
    
    /// 最大批处理 Section 数量
    int32_t maxBatchSize = 256;
};

/**
 * @struct AquiferRequest
 * @brief Aquifer 计算请求
 */
struct AquiferRequest {
    /// Section 世界坐标 (方块坐标)
    int32_t worldX;
    int32_t worldY;
    int32_t worldZ;
    
    /// 海平面高度
    int32_t seaLevel = DEFAULT_SEA_LEVEL;
    
    /// 岩浆层阈值 Y
    int32_t lavaLevelY = LAVA_LEVEL_THRESHOLD;
    
    /// 输入: 垂直存在性位图 (可选)
    const CoarseExistenceBitmap* existenceBitmap = nullptr;
    
    /// 输入: 密度采样数据
    const float* densityData = nullptr;
    size_t densityCount = 0;
};

/**
 * @struct AquiferOutputData
 * @brief Aquifer 计算输出
 */
struct AquiferOutputData {
    /// 方块类型数组 (4096 bytes, 每方块 1 byte)
    uint8_t blockTypes[SECTION_BLOCK_COUNT];
};

// ============================================================================
// GPU UBO 结构
// ============================================================================

/**
 * @struct AquiferParamsUBO
 * @brief Aquifer 参数 UBO
 */
struct alignas(16) AquiferParamsUBO {
    // Section 坐标
    int32_t sectionWorldX;    // Section 世界 X (方块)
    int32_t sectionWorldY;    // Section 世界 Y (方块)
    int32_t sectionWorldZ;    // Section 世界 Z (方块)
    int32_t sectionIndex;     // 批次内索引
    
    // 世界参数
    int32_t seaLevel;
    int32_t lavaLevelY;
    int32_t chunkX;
    int32_t chunkZ;
    
    // 列数
    int32_t columnCount;      // = 256 (16x16)
    int32_t _pad[3];
};

/**
 * @struct AquiferGridCell
 * @brief Aquifer 网格单元
 */
struct AquiferGridCell {
    int32_t locationX;
    int32_t locationY;
    int32_t locationZ;
    int32_t fluidLevel;      // 水位 Y
    uint32_t fluidType;      // 0=water, 1=lava
    uint32_t _pad[3];
};

// ============================================================================
// GPU 执行器类
// ============================================================================

/**
 * @class AquiferGpuExecutor
 * @brief GPU Aquifer 执行器
 * 
 * 完全在 GPU 上实现 Aquifer 逻辑：
 * 1. 预计算 Aquifer 网格 (每个 Chunk 一次)
 * 2. 对每个方块查询最近的含水层并决定状态
 */
class AquiferGpuExecutor {
public:
    AquiferGpuExecutor() = default;
    ~AquiferGpuExecutor();
    
    // 禁止拷贝
    AquiferGpuExecutor(const AquiferGpuExecutor&) = delete;
    AquiferGpuExecutor& operator=(const AquiferGpuExecutor&) = delete;
    
    /**
     * 初始化执行器
     * @param ir 密度 IR (包含 barrierNoise 等)
     * @param config 配置参数
     * @return 成功返回 Success
     */
    GpuResult initialize(const generator::DensityIR& ir,
                         const AquiferGpuConfig& config);
    
    /**
     * 执行 Aquifer 计算
     * @param request 请求参数
     * @return 成功返回 Success
     */
    GpuResult execute(const AquiferRequest& request);
    
    /**
     * 读取计算结果
     * @param output 输出数据
     * @return 成功返回 Success
     */
    GpuResult readResults(AquiferOutputData* output);
    
    /**
     * 等待所有操作完成
     */
    void waitIdle();
    
    /**
     * 释放资源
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
    GpuResult createPipelineLayout();
    GpuResult compileAquiferShader(const generator::DensityIR& ir);
    GpuResult createBuffers();
    GpuResult allocateDescriptorSets();
    GpuResult createCommandResources();
    
    // ========================================================================
    // Shader 代码生成
    // ========================================================================
    
    std::string generateAquiferShader(const generator::DensityIR& ir);
    std::string generateNoiseFunction(const generator::DensityIR& ir, 
                                       const std::string& noiseName);
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    bool m_initialized = false;
    AquiferGpuConfig m_config;

#ifdef CRUST_USE_VULKAN
    // Vulkan 资源
    VkDescriptorSetLayout m_descSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    
    // Buffers
    VkBuffer m_paramsBuffer = VK_NULL_HANDLE;
    VkBuffer m_existenceBuffer = VK_NULL_HANDLE;   // 垂直存在性输入
    VkBuffer m_densityBuffer = VK_NULL_HANDLE;     // 密度采样输入
    VkBuffer m_gridBuffer = VK_NULL_HANDLE;        // Aquifer 网格
    VkBuffer m_outputBuffer = VK_NULL_HANDLE;      // 方块输出
    VkBuffer m_stagingBuffer = VK_NULL_HANDLE;     // 回读
    
    // VMA allocations
    VmaAllocation m_paramsAlloc = VK_NULL_HANDLE;
    VmaAllocation m_existenceAlloc = VK_NULL_HANDLE;
    VmaAllocation m_densityAlloc = VK_NULL_HANDLE;
    VmaAllocation m_gridAlloc = VK_NULL_HANDLE;
    VmaAllocation m_outputAlloc = VK_NULL_HANDLE;
    VmaAllocation m_stagingAlloc = VK_NULL_HANDLE;
    
    // Descriptor
    VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
    VkDescriptorSet m_descSet = VK_NULL_HANDLE;
    
    // Command
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
    VkFence m_fence = VK_NULL_HANDLE;
#endif
};

} // namespace gpu
} // namespace crust

#endif // CRUST_AQUIFER_GPU_EXECUTOR_H
