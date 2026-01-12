/**
 * @file BiomeBVHGpuExecutor.h
 * @brief BiomeBVH GPU 执行器 - 用于验证 GPU BVH 搜索正确性
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "PipelineSystem.h"
#include "gpu_data_layout.h"

#ifdef CRUST_USE_VULKAN

#include <vector>
#include <cstdint>
#include <string>

namespace crust {
namespace gpu {

struct BiomeBVHGpuExecutorConfig {
    bool enableDebugOutput = false;
};

class BiomeBVHGpuExecutor {
public:
    BiomeBVHGpuExecutor() = default;
    ~BiomeBVHGpuExecutor();
    
    BiomeBVHGpuExecutor(const BiomeBVHGpuExecutor&) = delete;
    BiomeBVHGpuExecutor& operator=(const BiomeBVHGpuExecutor&) = delete;
    
    GpuResult initialize(const std::vector<uint8_t>& bvhData,
                         const BiomeBVHGpuExecutorConfig& config = {});
    
    void shutdown();
    
    GpuResult executePoint(const int32_t climate[7], uint16_t* outBiome);
    
    GpuResult executeBatch(const int32_t* climates, size_t count, uint16_t* outBiomes);
    
    const std::string& getGeneratedGLSL() const { return m_glslCode; }

private:
    GpuResult createDescriptorSetLayout();
    GpuResult createPipelineLayout();
    GpuResult compileAndCreatePipeline();
    GpuResult createBuffers(size_t bvhSize);
    GpuResult uploadBVHData(const std::vector<uint8_t>& bvhData);
    GpuResult allocateDescriptorSets();
    GpuResult updateDescriptorSets();
    
private:
    BiomeBVHGpuExecutorConfig m_config;
    bool m_initialized = false;
    std::string m_glslCode;
    
    VkDescriptorSetLayout m_descriptorSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
    VkPipeline m_pipeline = VK_NULL_HANDLE;
    VkShaderModule m_shaderModule = VK_NULL_HANDLE;
    VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
    
    GpuBuffer m_inputSSBO;
    GpuBuffer m_outputSSBO;
    GpuBuffer m_bvhSSBO;
    
    size_t m_maxBatchSize = 0;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
