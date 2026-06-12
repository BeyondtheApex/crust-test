/**
 * @file PerlinSimplexGpuExecutor.h
 * @brief GPU 端 PerlinSimplexNoise 执行器
 * 
 * 用于装饰阶段的 2D simplex noise 计算，独立于地形密度函数。
 * 
 * 主要用途:
 *   - 植被噪声 (BIOME_INFO_NOISE)
 *   - 温度噪声 (FROZEN_TEMPERATURE_NOISE)
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "gpu_data_layout.h"
#include "generator/density_ir.h"

#ifdef CRUST_USE_VULKAN

#include <memory>
#include <vector>

namespace crust {
namespace gpu {

/**
 * @brief PerlinSimplex GPU 执行器配置
 */
struct PerlinSimplexGpuConfig {
    bool enableValidation = true;       // 启用 Vulkan 验证层
    uint32_t maxBatchSize = 4096;       // 最大批量大小
};

/**
 * @brief GPU 端 PerlinSimplexNoise 执行器
 * 
 * 专门用于装饰阶段的 2D simplex noise 批量计算。
 * 
 * 使用流程:
 * 1. 调用 initialize() 传入 PerlinSimplexNoiseData
 * 2. 调用 execute() 或 executeBatch() 执行计算
 * 3. 调用 shutdown() 释放资源
 */
class PerlinSimplexGpuExecutor {
public:
    PerlinSimplexGpuExecutor() = default;
    ~PerlinSimplexGpuExecutor();
    
    // 禁止拷贝
    PerlinSimplexGpuExecutor(const PerlinSimplexGpuExecutor&) = delete;
    PerlinSimplexGpuExecutor& operator=(const PerlinSimplexGpuExecutor&) = delete;
    
    /**
     * @brief 初始化执行器
     * @param noiseData PerlinSimplexNoise 数据
     * @param config 配置选项
     * @return 操作结果
     */
    GpuResult initialize(const generator::PerlinSimplexNoiseData& noiseData,
                         const PerlinSimplexGpuConfig& config = {});
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    /**
     * @brief 执行单点计算
     * @param x X 坐标
     * @param y Y 坐标 (2D)
     * @param useNoiseOffsets 是否使用噪声偏移
     * @param outResult 输出结果
     * @return 操作结果
     */
    GpuResult executePoint(float x, float y, bool useNoiseOffsets, float* outResult);
    
    /**
     * @brief 批量执行计算
     * @param coords 坐标数组 (每个坐标 2 个 float: x, y)
     * @param useNoiseOffsets 是否使用噪声偏移
     * @param count 坐标数量
     * @param outResults 输出结果数组
     * @return 操作结果
     */
    GpuResult executeBatch(const float* coords, bool useNoiseOffsets,
                           size_t count, float* outResults);
    
    /**
     * @brief 获取生成的 GLSL 代码 (用于调试)
     */
    const std::string& getGeneratedGLSL() const { return m_generatedGLSL; }
    
    /**
     * @brief 关闭执行器，释放资源
     */
    void shutdown();

private:
    // === 初始化辅助方法 ===
    GpuResult createDescriptorSetLayout();
    GpuResult createPipelineLayout();
    GpuResult createComputePipeline();
    GpuResult createBuffers();
    GpuResult uploadNoiseData(const generator::PerlinSimplexNoiseData& noiseData);
    GpuResult allocateDescriptorSets();
    GpuResult updateDescriptorSets();
    
    // === 生成着色器 ===
    std::string generateShaderCode();
    
    // === 状态 ===
    bool m_initialized = false;
    PerlinSimplexGpuConfig m_config;
    std::string m_generatedGLSL;
    
    // === Vulkan 资源 ===
    VkDescriptorSetLayout m_descriptorSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkShaderModule m_shaderModule = VK_NULL_HANDLE;
    
    // === Buffers ===
    GpuBuffer m_paramsUBO;          // Binding 0: 参数 (x, y, useOffsets)
    GpuBuffer m_outputSSBO;         // Binding 1: 输出结果
    GpuBuffer m_noiseDataSSBO;      // Binding 2: PerlinSimplex 噪声数据
    GpuBuffer m_coordsSSBO;         // Binding 3: 批量坐标
    GpuBuffer m_stagingBuffer;      // 用于结果回读
    
    // === 描述符集 ===
    VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;
    
    // === 命令缓冲区 ===
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
    VkFence m_fence = VK_NULL_HANDLE;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
