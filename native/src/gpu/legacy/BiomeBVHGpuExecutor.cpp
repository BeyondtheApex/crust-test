/**
 * @file BiomeBVHGpuExecutor.cpp
 * @brief BiomeBVH GPU 执行器实现
 */

#include "gpu/legacy/BiomeBVHGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/legacy/biome_bvh_test_glsl.h"
#include <cstring>
#include <algorithm>

namespace crust {
namespace gpu {

// ============================================================================
// 析构
// ============================================================================

BiomeBVHGpuExecutor::~BiomeBVHGpuExecutor() {
    if (m_initialized) {
        shutdown();
    }
}

// ============================================================================
// 初始化
// ============================================================================

GpuResult BiomeBVHGpuExecutor::initialize(const std::vector<uint8_t>& bvhData,
                                          const BiomeBVHGpuExecutorConfig& config) {
    if (m_initialized) {
        GPU_LOG_WARN("[BiomeBVHGpuExecutor] 已初始化，请先调用 shutdown()");
        return GpuResult::Success;
    }
    
    m_config = config;
    
    GPU_LOG_INFO("[BiomeBVHGpuExecutor] 开始初始化...");
    
    GpuResult result;
    
    // 1. 创建 DescriptorSetLayout
    result = createDescriptorSetLayout();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 创建 DescriptorSetLayout 失败");
        shutdown();
        return result;
    }
    
    // 2. 创建 PipelineLayout
    result = createPipelineLayout();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 创建 PipelineLayout 失败");
        shutdown();
        return result;
    }
    
    // 3. 编译 shader 并创建 Pipeline
    result = compileAndCreatePipeline();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 创建 Pipeline 失败");
        shutdown();
        return result;
    }
    
    // 4. 创建 Buffers
    result = createBuffers(bvhData.size());
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 创建 Buffers 失败");
        shutdown();
        return result;
    }
    
    // 5. 上传 BVH 数据
    result = uploadBVHData(bvhData);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 上传 BVH 数据失败");
        shutdown();
        return result;
    }
    
    // 6. 分配描述符集
    result = allocateDescriptorSets();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 分配描述符集失败");
        shutdown();
        return result;
    }
    
    // 7. 更新描述符集
    result = updateDescriptorSets();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 更新描述符集失败");
        shutdown();
        return result;
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[BiomeBVHGpuExecutor] 初始化成功");
    return GpuResult::Success;
}

// ============================================================================
// 关闭
// ============================================================================

void BiomeBVHGpuExecutor::shutdown() {
    auto& core = VulkanCore::instance();
    auto& resourceSystem = ResourceSystem::instance();
    VkDevice device = core.getDevice();
    
    if (device != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device);
        
        // 销毁 pipeline
        if (m_pipeline != VK_NULL_HANDLE) {
            vkDestroyPipeline(device, m_pipeline, nullptr);
            m_pipeline = VK_NULL_HANDLE;
        }
        
        if (m_shaderModule != VK_NULL_HANDLE) {
            vkDestroyShaderModule(device, m_shaderModule, nullptr);
            m_shaderModule = VK_NULL_HANDLE;
        }
        
        if (m_pipelineLayout != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
            m_pipelineLayout = VK_NULL_HANDLE;
        }
        
        if (m_descriptorSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(device, m_descriptorSetLayout, nullptr);
            m_descriptorSetLayout = VK_NULL_HANDLE;
        }
        
        // 销毁 command pool (这会自动释放 command buffer)
        if (m_commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device, m_commandPool, nullptr);
            m_commandPool = VK_NULL_HANDLE;
            m_commandBuffer = VK_NULL_HANDLE;
        }
    }
    
    // 释放 buffers
    resourceSystem.destroyBuffer(m_inputSSBO);
    resourceSystem.destroyBuffer(m_outputSSBO);
    resourceSystem.destroyBuffer(m_bvhSSBO);
    
    m_initialized = false;
}

// ============================================================================
// 创建描述符集布局
// ============================================================================

GpuResult BiomeBVHGpuExecutor::createDescriptorSetLayout() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 3 个绑定：
    // Binding 0: Input (气候参数)
    // Binding 1: Output (biome IDs)
    // Binding 2: BVH 数据
    VkDescriptorSetLayoutBinding bindings[3] = {};
    
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 3;
    layoutInfo.pBindings = bindings;
    
    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_descriptorSetLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] DescriptorSetLayout 创建成功");
    return GpuResult::Success;
}

// ============================================================================
// 创建 Pipeline 布局
// ============================================================================

GpuResult BiomeBVHGpuExecutor::createPipelineLayout() {
    auto& core = VulkanCore::instance();
    
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 0;
    layoutInfo.pPushConstantRanges = nullptr;
    
    if (vkCreatePipelineLayout(core.getDevice(), &layoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS) {
        return GpuResult::ErrorPipelineCreateFailed;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] PipelineLayout 创建成功");
    return GpuResult::Success;
}

// ============================================================================
// 编译并创建 Pipeline
// ============================================================================

GpuResult BiomeBVHGpuExecutor::compileAndCreatePipeline() {
    // 生成完整的独立 GLSL 代码
    m_glslCode = getBiomeBVHTestShader(32);
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] 生成 GLSL 代码 (%zu 字节)", m_glslCode.size());
    
    // 编译 GLSL → SPIR-V
    auto& pipelineSystem = PipelineSystem::instance();
    ShaderCompiler& shaderCompiler = pipelineSystem.getShaderCompiler();
    
    ShaderCompileResult shaderResult = shaderCompiler.compile(
        m_glslCode, ShaderType::Compute, "main");
    
    if (!shaderResult.success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] GLSL 编译失败: %s", shaderResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] SPIR-V 生成成功: %zu 字节",
                  shaderResult.spirvCode.size() * sizeof(uint32_t));
    
    // 创建 ShaderModule
    GpuResult result = shaderCompiler.createShaderModule(shaderResult.spirvCode, &m_shaderModule);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 创建 ComputePipeline
    ComputePipelineConfig pipelineConfig;
    pipelineConfig.shaderModule = m_shaderModule;
    pipelineConfig.layout = m_pipelineLayout;
    pipelineConfig.entryPoint = "main";
    
    result = pipelineSystem.createComputePipeline(pipelineConfig, &m_pipeline);
    if (result != GpuResult::Success) {
        return result;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] Pipeline 创建成功");
    return GpuResult::Success;
}

// ============================================================================
// 创建 Buffers
// ============================================================================

GpuResult BiomeBVHGpuExecutor::createBuffers(size_t bvhSize) {
    auto& core = VulkanCore::instance();
    auto& resourceSystem = ResourceSystem::instance();
    
    // 初始最大批量大小
    m_maxBatchSize = 4096;
    
    // Input buffer: CPU 可写，每个点 7 个 int32 = 28 字节
    size_t inputSize = m_maxBatchSize * 7 * sizeof(int32_t);
    GpuResult result = resourceSystem.createBuffer(
        inputSize,
        BufferUsage::StorageBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible,
        &m_inputSSBO
    );
    if (result != GpuResult::Success) return result;
    
    // Output buffer: 可读回
    size_t outputSize = m_maxBatchSize * sizeof(uint32_t);
    result = resourceSystem.createReadbackBuffer(outputSize, &m_outputSSBO);
    if (result != GpuResult::Success) return result;
    
    // BVH buffer: 设备本地
    result = resourceSystem.createStorageBuffer(bvhSize, &m_bvhSSBO);
    if (result != GpuResult::Success) return result;
    
    // 创建命令池和命令缓冲区
    result = core.createComputeCommandPool(0, &m_commandPool);
    if (result != GpuResult::Success) return result;
    
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    if (vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &m_commandBuffer) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] Buffers 创建成功 (input=%zu, output=%zu, bvh=%zu)",
                  inputSize, outputSize, bvhSize);
    return GpuResult::Success;
}

// ============================================================================
// 上传 BVH 数据
// ============================================================================

GpuResult BiomeBVHGpuExecutor::uploadBVHData(const std::vector<uint8_t>& bvhData) {
    auto& core = VulkanCore::instance();
    auto& resourceSystem = ResourceSystem::instance();
    
    // 创建临时命令池
    VkCommandPool tempPool = VK_NULL_HANDLE;
    GpuResult result = core.createComputeCommandPool(
        VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, &tempPool);
    if (result != GpuResult::Success) return result;
    
    VkCommandBuffer cmdBuffer;
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = tempPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &cmdBuffer);
    
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmdBuffer, &beginInfo);
    
    result = resourceSystem.uploadToBuffer(cmdBuffer, bvhData.data(), bvhData.size(),
                                           m_bvhSSBO.buffer, 0);
    if (result != GpuResult::Success) {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
    }
    
    vkEndCommandBuffer(cmdBuffer);
    
    // 提交并等待
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmdBuffer;
    
    vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(core.getComputeQueue());
    
    vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] BVH 数据上传成功 (%zu 字节)", bvhData.size());
    return GpuResult::Success;
}

// ============================================================================
// 分配描述符集
// ============================================================================

GpuResult BiomeBVHGpuExecutor::allocateDescriptorSets() {
    auto& resourceSystem = ResourceSystem::instance();
    auto& descriptorAllocator = resourceSystem.getDescriptorAllocator();
    
    GpuResult result = descriptorAllocator.allocate(m_descriptorSetLayout, &m_descriptorSet);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 分配描述符集失败");
        return result;
    }
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] 描述符集分配成功");
    return GpuResult::Success;
}

// ============================================================================
// 更新描述符集
// ============================================================================

GpuResult BiomeBVHGpuExecutor::updateDescriptorSets() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    VkDescriptorBufferInfo inputInfo{};
    inputInfo.buffer = m_inputSSBO.buffer;
    inputInfo.offset = 0;
    inputInfo.range = VK_WHOLE_SIZE;
    
    VkDescriptorBufferInfo outputInfo{};
    outputInfo.buffer = m_outputSSBO.buffer;
    outputInfo.offset = 0;
    outputInfo.range = VK_WHOLE_SIZE;
    
    VkDescriptorBufferInfo bvhInfo{};
    bvhInfo.buffer = m_bvhSSBO.buffer;
    bvhInfo.offset = 0;
    bvhInfo.range = VK_WHOLE_SIZE;
    
    VkWriteDescriptorSet writes[3] = {};
    
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = m_descriptorSet;
    writes[0].dstBinding = 0;
    writes[0].dstArrayElement = 0;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].descriptorCount = 1;
    writes[0].pBufferInfo = &inputInfo;
    
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = m_descriptorSet;
    writes[1].dstBinding = 1;
    writes[1].dstArrayElement = 0;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].descriptorCount = 1;
    writes[1].pBufferInfo = &outputInfo;
    
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = m_descriptorSet;
    writes[2].dstBinding = 2;
    writes[2].dstArrayElement = 0;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[2].descriptorCount = 1;
    writes[2].pBufferInfo = &bvhInfo;
    
    vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
    
    GPU_LOG_DEBUG("[BiomeBVHGpuExecutor] 描述符集更新成功");
    return GpuResult::Success;
}

// ============================================================================
// 单点执行
// ============================================================================

GpuResult BiomeBVHGpuExecutor::executePoint(const int32_t climate[7], uint16_t* outBiome) {
    if (!m_initialized) {
        return GpuResult::ErrorNotInitialized;
    }
    
    return executeBatch(climate, 1, outBiome);
}

// ============================================================================
// 批量执行
// ============================================================================

GpuResult BiomeBVHGpuExecutor::executeBatch(const int32_t* climates, size_t count, uint16_t* outBiomes) {
    if (!m_initialized) {
        return GpuResult::ErrorNotInitialized;
    }
    
    if (count == 0) return GpuResult::Success;
    
    // 检查批量大小
    if (count > m_maxBatchSize) {
        GPU_LOG_ERROR("[BiomeBVHGpuExecutor] 批量大小超限 (%zu > %zu)", count, m_maxBatchSize);
        return GpuResult::ErrorUnknown;
    }
    
    auto& core = VulkanCore::instance();
    auto& resourceSystem = ResourceSystem::instance();
    
    // 上传输入数据
    void* mappedInput = resourceSystem.mapBuffer(m_inputSSBO);
    if (!mappedInput) {
        return GpuResult::ErrorBufferAllocationFailed;
    }
    memcpy(mappedInput, climates, count * 7 * sizeof(int32_t));
    resourceSystem.unmapBuffer(m_inputSSBO);
    
    // 记录命令缓冲区
    vkResetCommandPool(core.getDevice(), m_commandPool, 0);
    
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(m_commandBuffer, &beginInfo);
    
    vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            m_pipelineLayout, 0, 1, &m_descriptorSet, 0, nullptr);
    
    // Dispatch: 每个 workgroup 64 个线程
    uint32_t workgroupCount = (static_cast<uint32_t>(count) + 63) / 64;
    vkCmdDispatch(m_commandBuffer, workgroupCount, 1, 1);
    
    vkEndCommandBuffer(m_commandBuffer);
    
    // 提交并等待
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &m_commandBuffer;
    
    vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(core.getComputeQueue());
    
    // 读取结果
    void* mappedOutput = resourceSystem.mapBuffer(m_outputSSBO);
    if (!mappedOutput) {
        return GpuResult::ErrorBufferAllocationFailed;
    }
    
    // 输出是 uint32_t 数组，只取低 16 位
    const uint32_t* resultData = static_cast<const uint32_t*>(mappedOutput);
    for (size_t i = 0; i < count; ++i) {
        outBiomes[i] = static_cast<uint16_t>(resultData[i]);
    }
    
    resourceSystem.unmapBuffer(m_outputSSBO);
    
    return GpuResult::Success;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
