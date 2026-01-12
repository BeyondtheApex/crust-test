/**
 * @file VerticalExistenceGpuExecutor.cpp
 * @brief GPU 垂直存在性扫描执行器实现
 */

#include "gpu/VerticalExistenceGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "generator/density_ir.h"
#include <sstream>

namespace crust {
namespace gpu {

using namespace generator;

// ============================================================================
// 析构与资源释放
// ============================================================================

VerticalExistenceGpuExecutor::~VerticalExistenceGpuExecutor() {
    if (m_initialized) {
        shutdown();
    }
}

void VerticalExistenceGpuExecutor::shutdown() {
    if (!m_initialized) return;
    
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    vkDeviceWaitIdle(device);
    
    // 释放 Fence
    if (m_fence != VK_NULL_HANDLE) {
        vkDestroyFence(device, m_fence, nullptr);
        m_fence = VK_NULL_HANDLE;
    }
    
    // 释放 Command 资源
    if (m_commandPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
    }
    
    // 释放 Descriptor Pool
    if (m_descriptorPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
    }
    
    // 释放 Buffers
    VmaAllocator allocator = core.getVmaAllocator();
    
    if (m_paramsBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_paramsBuffer, m_paramsAlloc);
        m_paramsBuffer = VK_NULL_HANDLE;
    }
    if (m_coarseOutputBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_coarseOutputBuffer, m_coarseOutputAlloc);
        m_coarseOutputBuffer = VK_NULL_HANDLE;
    }
    if (m_fineOutputBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_fineOutputBuffer, m_fineOutputAlloc);
        m_fineOutputBuffer = VK_NULL_HANDLE;
    }
    if (m_stagingBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_stagingBuffer, m_stagingAlloc);
        m_stagingBuffer = VK_NULL_HANDLE;
    }
    
    // 释放 Pipelines
    if (m_coarsePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, m_coarsePipeline, nullptr);
        m_coarsePipeline = VK_NULL_HANDLE;
    }
    if (m_finePipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, m_finePipeline, nullptr);
        m_finePipeline = VK_NULL_HANDLE;
    }
    
    // 释放 Pipeline Layouts
    if (m_coarsePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, m_coarsePipelineLayout, nullptr);
        m_coarsePipelineLayout = VK_NULL_HANDLE;
    }
    if (m_finePipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, m_finePipelineLayout, nullptr);
        m_finePipelineLayout = VK_NULL_HANDLE;
    }
    
    // 释放 Descriptor Set Layouts
    if (m_coarseDescSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, m_coarseDescSetLayout, nullptr);
        m_coarseDescSetLayout = VK_NULL_HANDLE;
    }
    if (m_fineDescSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, m_fineDescSetLayout, nullptr);
        m_fineDescSetLayout = VK_NULL_HANDLE;
    }
    
    m_initialized = false;
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 资源已释放");
}

void VerticalExistenceGpuExecutor::waitIdle() {
    if (!m_initialized) return;
    
    auto& core = VulkanCore::instance();
    vkDeviceWaitIdle(core.getDevice());
}

// ============================================================================
// 初始化
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::initialize(
    const DensityIR& ir,
    const VerticalExistenceExecutorConfig& config
) {
    if (m_initialized) {
        GPU_LOG_WARN("[VerticalExistenceGpuExecutor] 已初始化");
        return GpuResult::Success;
    }
    
    m_config = config;
    
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 开始初始化...");
    
    GpuResult result;
    
    // 1. 创建 Descriptor Set Layouts
    result = createDescriptorSetLayouts();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 DescriptorSetLayout 失败");
        shutdown();
        return result;
    }
    
    // 2. 创建 Pipeline Layouts
    result = createPipelineLayouts();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 PipelineLayout 失败");
        shutdown();
        return result;
    }
    
    // 3. 编译 Shaders
    result = compileCoarseScanShader(ir);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 编译粗粒度扫描 Shader 失败");
        shutdown();
        return result;
    }
    
    if (config.enableFineSurface) {
        result = compileFineSurfaceShader(ir);
        if (result != GpuResult::Success) {
            GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 编译精细表面 Shader 失败");
            shutdown();
            return result;
        }
    }
    
    // 4. 创建 Buffers
    result = createBuffers();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Buffers 失败");
        shutdown();
        return result;
    }
    
    // 5. 分配 Descriptor Sets
    result = allocateDescriptorSets();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 分配 DescriptorSets 失败");
        shutdown();
        return result;
    }
    
    // 6. 创建 Command 资源
    result = createCommandResources();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Command 资源失败");
        shutdown();
        return result;
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 初始化完成");
    
    return GpuResult::Success;
}

// ============================================================================
// Descriptor Set Layout 创建
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::createDescriptorSetLayouts() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 粗粒度扫描布局: params (UBO) + output (SSBO) + 噪声数据 (SSBO)
    VkDescriptorSetLayoutBinding coarseBindings[3] = {};
    
    // Binding 0: 参数 UBO
    coarseBindings[0].binding = 0;
    coarseBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    coarseBindings[0].descriptorCount = 1;
    coarseBindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    // Binding 1: 输出 SSBO (粗粒度位图)
    coarseBindings[1].binding = 1;
    coarseBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    coarseBindings[1].descriptorCount = 1;
    coarseBindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    // Binding 2: 噪声数据 SSBO (从 IRGpuExecutor 共享)
    coarseBindings[2].binding = 2;
    coarseBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    coarseBindings[2].descriptorCount = 1;
    coarseBindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    VkDescriptorSetLayoutCreateInfo coarseLayoutInfo = {};
    coarseLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    coarseLayoutInfo.bindingCount = 3;
    coarseLayoutInfo.pBindings = coarseBindings;
    
    if (vkCreateDescriptorSetLayout(device, &coarseLayoutInfo, nullptr, 
                                     &m_coarseDescSetLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 精细表面布局类似
    VkDescriptorSetLayoutBinding fineBindings[4] = {};
    
    fineBindings[0] = coarseBindings[0];  // 参数 UBO
    fineBindings[1] = coarseBindings[1];  // 粗粒度位图输入
    fineBindings[1].binding = 1;
    
    // Binding 2: 精细表面输出
    fineBindings[2].binding = 2;
    fineBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    fineBindings[2].descriptorCount = 1;
    fineBindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    // Binding 3: 噪声数据
    fineBindings[3] = coarseBindings[2];
    fineBindings[3].binding = 3;
    
    VkDescriptorSetLayoutCreateInfo fineLayoutInfo = {};
    fineLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    fineLayoutInfo.bindingCount = 4;
    fineLayoutInfo.pBindings = fineBindings;
    
    if (vkCreateDescriptorSetLayout(device, &fineLayoutInfo, nullptr,
                                     &m_fineDescSetLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Pipeline Layout 创建
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::createPipelineLayouts() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    VkPipelineLayoutCreateInfo layoutInfo = {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    
    // 粗粒度扫描
    layoutInfo.pSetLayouts = &m_coarseDescSetLayout;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, 
                                &m_coarsePipelineLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 精细表面
    layoutInfo.pSetLayouts = &m_fineDescSetLayout;
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr,
                                &m_finePipelineLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Buffer 创建
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::createBuffers() {
    auto& core = VulkanCore::instance();
    VmaAllocator allocator = core.getVmaAllocator();
    
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    VmaAllocationCreateInfo allocInfo = {};
    
    // 参数 UBO (小，多个 Chunk 共享)
    bufferInfo.size = sizeof(VerticalScanParamsUBO) * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_paramsBuffer, &m_paramsAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // 粗粒度输出 Buffer (8KB per Chunk)
    bufferInfo.size = COARSE_BITMAP_BYTES_PER_CHUNK * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    allocInfo.flags = 0;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_coarseOutputBuffer, &m_coarseOutputAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // 精细表面输出 Buffer (512 bytes per Chunk)
    bufferInfo.size = FINE_SURFACE_BYTES_PER_CHUNK * m_config.maxBatchSize;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_fineOutputBuffer, &m_fineOutputAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // Staging Buffer (用于回读)
    size_t stagingSize = (COARSE_BITMAP_BYTES_PER_CHUNK + FINE_SURFACE_BYTES_PER_CHUNK) 
                         * m_config.maxBatchSize;
    bufferInfo.size = stagingSize;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_stagingBuffer, &m_stagingAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Buffers 创建完成, staging = {} KB",
                 stagingSize / 1024);
    
    return GpuResult::Success;
}

// ============================================================================
// Descriptor Sets 分配
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::allocateDescriptorSets() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 创建 Descriptor Pool
    VkDescriptorPoolSize poolSizes[2] = {};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = 4;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSizes[1].descriptorCount = 8;
    
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 2;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 分配 Descriptor Sets
    VkDescriptorSetAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_descriptorPool;
    allocInfo.descriptorSetCount = 1;
    
    allocInfo.pSetLayouts = &m_coarseDescSetLayout;
    if (vkAllocateDescriptorSets(device, &allocInfo, &m_coarseDescSet) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    allocInfo.pSetLayouts = &m_fineDescSetLayout;
    if (vkAllocateDescriptorSets(device, &allocInfo, &m_fineDescSet) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 更新 Descriptor Sets
    VkDescriptorBufferInfo paramsInfo = {};
    paramsInfo.buffer = m_paramsBuffer;
    paramsInfo.offset = 0;
    paramsInfo.range = sizeof(VerticalScanParamsUBO);
    
    VkDescriptorBufferInfo coarseOutputInfo = {};
    coarseOutputInfo.buffer = m_coarseOutputBuffer;
    coarseOutputInfo.offset = 0;
    coarseOutputInfo.range = VK_WHOLE_SIZE;
    
    VkWriteDescriptorSet writes[2] = {};
    
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = m_coarseDescSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &paramsInfo;
    
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = m_coarseDescSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &coarseOutputInfo;
    
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
    
    return GpuResult::Success;
}

// ============================================================================
// Command 资源创建
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::createCommandResources() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 创建 Command Pool
    GpuResult result = core.createComputeCommandPool(0, &m_commandPool);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 分配 Command Buffer
    VkCommandBufferAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    if (vkAllocateCommandBuffers(device, &allocInfo, &m_commandBuffer) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 创建 Fence
    VkFenceCreateInfo fenceInfo = {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    
    if (vkCreateFence(device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Shader 代码生成 - 粗粒度扫描
// ============================================================================

std::string VerticalExistenceGpuExecutor::generateCoarseScanShader(const DensityIR& ir) {
    std::ostringstream ss;
    
    ss << "#version 450\n";
    ss << "#extension GL_EXT_shader_explicit_arithmetic_types_int64 : enable\n";
    ss << "\n";
    ss << "// ========================================\n";
    ss << "// 粗粒度垂直存在性扫描 Shader\n";
    ss << "// 每个线程处理一个 XZ 列，扫描 256 个 Section\n";
    ss << "// ========================================\n";
    ss << "\n";
    ss << "layout(local_size_x = 16, local_size_y = 1, local_size_z = 16) in;\n";
    ss << "\n";
    
    // UBO 参数
    ss << "layout(set = 0, binding = 0) uniform Params {\n";
    ss << "    int chunkWorldX;\n";
    ss << "    int chunkWorldZ;\n";
    ss << "    int minWorldY;\n";
    ss << "    int maxWorldY;\n";
    ss << "    int coarseSampleInterval;\n";
    ss << "    int fineSampleInterval;\n";
    ss << "    int surfaceBandBlocks;\n";
    ss << "    int seaLevel;\n";
    ss << "} uParams;\n";
    ss << "\n";
    
    // 输出: 粗粒度位图
    ss << "layout(set = 0, binding = 1) buffer CoarseOutput {\n";
    ss << "    uint64_t bitmap[];  // [columnIdx * 4 + wordIdx]\n";
    ss << "} uCoarse;\n";
    ss << "\n";
    
    // 噪声数据 (从 IRGpuExecutor 的 Shader 复制必要部分)
    ss << "layout(set = 0, binding = 2) buffer NoiseData {\n";
    ss << "    float noiseValues[];\n";
    ss << "} uNoise;\n";
    ss << "\n";
    
    // 简化的密度计算函数 (实际应该从 IR 生成)
    ss << "// TODO: 从 DensityIR 生成完整的密度函数\n";
    ss << "// 这里使用占位实现\n";
    ss << "float computeDensity(int worldX, int worldY, int worldZ) {\n";
    ss << "    // 简化的密度函数 - 地表在 Y=64 附近\n";
    ss << "    float surfaceY = 64.0 + sin(float(worldX) * 0.05) * 10.0 + sin(float(worldZ) * 0.07) * 8.0;\n";
    ss << "    return surfaceY - float(worldY);\n";
    ss << "}\n";
    ss << "\n";
    
    // Main 函数
    ss << "void main() {\n";
    ss << "    int localX = int(gl_GlobalInvocationID.x);\n";
    ss << "    int localZ = int(gl_GlobalInvocationID.z);\n";
    ss << "    \n";
    ss << "    if (localX >= 16 || localZ >= 16) return;\n";
    ss << "    \n";
    ss << "    int worldX = uParams.chunkWorldX + localX;\n";
    ss << "    int worldZ = uParams.chunkWorldZ + localZ;\n";
    ss << "    int columnIdx = localZ * 16 + localX;\n";
    ss << "    \n";
    ss << "    // 扫描 256 个 Section (每 16 方块采样一次)\n";
    ss << "    uint64_t words[4] = uint64_t[4](uint64_t(0), uint64_t(0), uint64_t(0), uint64_t(0));\n";
    ss << "    \n";
    ss << "    for (int sectionIdx = 0; sectionIdx < 256; sectionIdx++) {\n";
    ss << "        int sectionY = sectionIdx - 128;  // [-128, 127]\n";
    ss << "        int worldY = sectionY * 16 + 8;   // Section 中心\n";
    ss << "        \n";
    ss << "        float density = computeDensity(worldX, worldY, worldZ);\n";
    ss << "        \n";
    ss << "        if (density > 0.0) {\n";
    ss << "            int wordIdx = sectionIdx / 64;\n";
    ss << "            int bitIdx = sectionIdx % 64;\n";
    ss << "            words[wordIdx] |= (uint64_t(1) << bitIdx);\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "    \n";
    ss << "    // 写入输出\n";
    ss << "    int baseOffset = columnIdx * 4;\n";
    ss << "    uCoarse.bitmap[baseOffset + 0] = words[0];\n";
    ss << "    uCoarse.bitmap[baseOffset + 1] = words[1];\n";
    ss << "    uCoarse.bitmap[baseOffset + 2] = words[2];\n";
    ss << "    uCoarse.bitmap[baseOffset + 3] = words[3];\n";
    ss << "}\n";
    
    return ss.str();
}

// ============================================================================
// Shader 代码生成 - 精细表面
// ============================================================================

std::string VerticalExistenceGpuExecutor::generateFineSurfaceShader(const DensityIR& ir) {
    std::ostringstream ss;
    
    ss << "#version 450\n";
    ss << "#extension GL_EXT_shader_explicit_arithmetic_types_int64 : enable\n";
    ss << "\n";
    ss << "// ========================================\n";
    ss << "// 精细表面采样 Shader\n";
    ss << "// 在粗粒度表面附近进行精细采样\n";
    ss << "// ========================================\n";
    ss << "\n";
    ss << "layout(local_size_x = 16, local_size_y = 1, local_size_z = 16) in;\n";
    ss << "\n";
    
    // UBO 参数
    ss << "layout(set = 0, binding = 0) uniform Params {\n";
    ss << "    int chunkWorldX;\n";
    ss << "    int chunkWorldZ;\n";
    ss << "    int minWorldY;\n";
    ss << "    int maxWorldY;\n";
    ss << "    int coarseSampleInterval;\n";
    ss << "    int fineSampleInterval;\n";
    ss << "    int surfaceBandBlocks;\n";
    ss << "    int seaLevel;\n";
    ss << "} uParams;\n";
    ss << "\n";
    
    // 输入: 粗粒度位图
    ss << "layout(set = 0, binding = 1) buffer CoarseInput {\n";
    ss << "    uint64_t bitmap[];\n";
    ss << "} uCoarse;\n";
    ss << "\n";
    
    // 输出: 精细表面 Y
    ss << "layout(set = 0, binding = 2) buffer FineOutput {\n";
    ss << "    int surfaceY[];  // [columnIdx]\n";
    ss << "} uFine;\n";
    ss << "\n";
    
    // 噪声数据
    ss << "layout(set = 0, binding = 3) buffer NoiseData {\n";
    ss << "    float noiseValues[];\n";
    ss << "} uNoise;\n";
    ss << "\n";
    
    // 找最高位函数
    ss << "int findHighestBit64(uint64_t v) {\n";
    ss << "    if (v == uint64_t(0)) return -1;\n";
    ss << "    return findMSB(uint(v >> 32)) + 32;\n";
    ss << "}\n";
    ss << "\n";
    
    // 密度计算 (与粗粒度相同)
    ss << "float computeDensity(int worldX, int worldY, int worldZ) {\n";
    ss << "    float surfaceY = 64.0 + sin(float(worldX) * 0.05) * 10.0 + sin(float(worldZ) * 0.07) * 8.0;\n";
    ss << "    return surfaceY - float(worldY);\n";
    ss << "}\n";
    ss << "\n";
    
    // Main 函数
    ss << "void main() {\n";
    ss << "    int localX = int(gl_GlobalInvocationID.x);\n";
    ss << "    int localZ = int(gl_GlobalInvocationID.z);\n";
    ss << "    \n";
    ss << "    if (localX >= 16 || localZ >= 16) return;\n";
    ss << "    \n";
    ss << "    int worldX = uParams.chunkWorldX + localX;\n";
    ss << "    int worldZ = uParams.chunkWorldZ + localZ;\n";
    ss << "    int columnIdx = localZ * 16 + localX;\n";
    ss << "    \n";
    ss << "    // 从粗粒度位图找最高 Section\n";
    ss << "    int baseOffset = columnIdx * 4;\n";
    ss << "    int roughSurfaceSectionY = -128;\n";
    ss << "    \n";
    ss << "    for (int w = 3; w >= 0; w--) {\n";
    ss << "        uint64_t word = uCoarse.bitmap[baseOffset + w];\n";
    ss << "        if (word != uint64_t(0)) {\n";
    ss << "            int bitIdx = findHighestBit64(word);\n";
    ss << "            roughSurfaceSectionY = (w * 64 + bitIdx) - 128;\n";
    ss << "            break;\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "    \n";
    ss << "    // 在表面带内精细采样\n";
    ss << "    int roughSurfaceY = roughSurfaceSectionY * 16 + 8;\n";
    ss << "    int searchStart = roughSurfaceY + uParams.surfaceBandBlocks;\n";
    ss << "    int searchEnd = roughSurfaceY - uParams.surfaceBandBlocks;\n";
    ss << "    \n";
    ss << "    int preciseSurfaceY = searchEnd;\n";
    ss << "    \n";
    ss << "    // 二分查找表面\n";
    ss << "    for (int y = searchStart; y >= searchEnd; y -= uParams.fineSampleInterval) {\n";
    ss << "        float density = computeDensity(worldX, y, worldZ);\n";
    ss << "        if (density > 0.0) {\n";
    ss << "            preciseSurfaceY = y;\n";
    ss << "            break;\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "    \n";
    ss << "    uFine.surfaceY[columnIdx] = preciseSurfaceY;\n";
    ss << "}\n";
    
    return ss.str();
}

// ============================================================================
// Shader 编译
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::compileCoarseScanShader(const DensityIR& ir) {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    std::string glslCode = generateCoarseScanShader(ir);
    
    // 编译 GLSL -> SPIR-V
    ShaderCompiler compiler;
    ShaderCompileResult compileResult = compiler.compile(glslCode, ShaderType::Compute);
    if (!compileResult.success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 编译粗粒度扫描 Shader 失败: %s",
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
    }
    
    // 创建 Shader Module
    VkShaderModule shaderModule;
    GpuResult result = compiler.createShaderModule(compileResult.spirvCode, &shaderModule);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 创建 Compute Pipeline
    VkPipelineShaderStageCreateInfo stageInfo = {};
    stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stageInfo.module = shaderModule;
    stageInfo.pName = "main";
    
    VkComputePipelineCreateInfo pipelineInfo = {};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stageInfo;
    pipelineInfo.layout = m_coarsePipelineLayout;
    
    VkResult vkResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, 
                                                   &pipelineInfo, nullptr, &m_coarsePipeline);
    
    compiler.destroyShaderModule(shaderModule);
    
    if (vkResult != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 粗粒度扫描 Pipeline 创建成功");
    return GpuResult::Success;
}

GpuResult VerticalExistenceGpuExecutor::compileFineSurfaceShader(const DensityIR& ir) {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    std::string glslCode = generateFineSurfaceShader(ir);
    
    // 编译 GLSL -> SPIR-V
    ShaderCompiler compiler;
    ShaderCompileResult compileResult = compiler.compile(glslCode, ShaderType::Compute);
    if (!compileResult.success) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 编译精细表面 Shader 失败: %s",
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
    }
    
    VkShaderModule shaderModule;
    GpuResult result = compiler.createShaderModule(compileResult.spirvCode, &shaderModule);
    if (result != GpuResult::Success) {
        return result;
    }
    
    VkPipelineShaderStageCreateInfo stageInfo = {};
    stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stageInfo.module = shaderModule;
    stageInfo.pName = "main";
    
    VkComputePipelineCreateInfo pipelineInfo = {};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stageInfo;
    pipelineInfo.layout = m_finePipelineLayout;
    
    VkResult vkResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1,
                                                   &pipelineInfo, nullptr, &m_finePipeline);
    
    compiler.destroyShaderModule(shaderModule);
    
    if (vkResult != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 精细表面 Pipeline 创建成功");
    return GpuResult::Success;
}

// ============================================================================
// 执行
// ============================================================================

GpuResult VerticalExistenceGpuExecutor::execute(
    const VerticalExistenceRequest* requests, 
    size_t count
) {
    if (!m_initialized) {
        return GpuResult::ErrorNotInitialized;
    }
    
    if (count == 0) {
        return GpuResult::Success;
    }
    
    if (count > static_cast<size_t>(m_config.maxBatchSize)) {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 批次大小超限: {} > {}", 
                      count, m_config.maxBatchSize);
        return GpuResult::ErrorInvalidResource;
    }
    
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 等待上一次执行完成
    vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
    vkResetFences(device, 1, &m_fence);
    
    // 上传参数
    VerticalScanParamsUBO* paramsPtr;
    vmaMapMemory(core.getVmaAllocator(), m_paramsAlloc, (void**)&paramsPtr);
    
    for (size_t i = 0; i < count; i++) {
        paramsPtr[i].chunkWorldX = requests[i].chunkX * 16;
        paramsPtr[i].chunkWorldZ = requests[i].chunkZ * 16;
        paramsPtr[i].minWorldY = m_config.minWorldY;
        paramsPtr[i].maxWorldY = m_config.maxWorldY;
        paramsPtr[i].coarseSampleInterval = COARSE_SAMPLE_INTERVAL;
        paramsPtr[i].fineSampleInterval = FINE_SAMPLE_INTERVAL;
        paramsPtr[i].surfaceBandBlocks = SURFACE_BAND_BLOCKS;
        paramsPtr[i].seaLevel = m_config.seaLevel;
    }
    
    vmaUnmapMemory(core.getVmaAllocator(), m_paramsAlloc);
    
    // 录制命令
    vkResetCommandBuffer(m_commandBuffer, 0);
    
    VkCommandBufferBeginInfo beginInfo = {};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    
    vkBeginCommandBuffer(m_commandBuffer, &beginInfo);
    
    // Pass 1: 粗粒度扫描
    vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_coarsePipeline);
    vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            m_coarsePipelineLayout, 0, 1, &m_coarseDescSet, 0, nullptr);
    
    // 每个 Chunk 一个 workgroup (16x1x16)
    vkCmdDispatch(m_commandBuffer, 1, 1, static_cast<uint32_t>(count));
    
    // 内存屏障
    VkMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    
    vkCmdPipelineBarrier(m_commandBuffer,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
    
    // Pass 2: 精细表面 (如果启用)
    if (m_config.enableFineSurface && m_finePipeline != VK_NULL_HANDLE) {
        vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_finePipeline);
        vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_finePipelineLayout, 0, 1, &m_fineDescSet, 0, nullptr);
        
        vkCmdDispatch(m_commandBuffer, 1, 1, static_cast<uint32_t>(count));
    }
    
    // 复制到 Staging Buffer
    VkBufferCopy copyRegion = {};
    copyRegion.size = COARSE_BITMAP_BYTES_PER_CHUNK * count;
    vkCmdCopyBuffer(m_commandBuffer, m_coarseOutputBuffer, m_stagingBuffer, 1, &copyRegion);
    
    vkEndCommandBuffer(m_commandBuffer);
    
    // 提交执行
    VkSubmitInfo submitInfo = {};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &m_commandBuffer;
    
    vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);
    
    // 等待完成并回读
    vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
    
    return readbackResults(requests, count);
}

GpuResult VerticalExistenceGpuExecutor::readbackResults(
    const VerticalExistenceRequest* requests,
    size_t count
) {
    auto& core = VulkanCore::instance();
    
    // 映射 Staging Buffer
    void* mappedData;
    vmaMapMemory(core.getVmaAllocator(), m_stagingAlloc, &mappedData);
    
    uint8_t* srcPtr = static_cast<uint8_t*>(mappedData);
    
    for (size_t i = 0; i < count; i++) {
        if (requests[i].output) {
            // 复制粗粒度位图
            std::memcpy(&requests[i].output->coarseBitmap,
                        srcPtr + i * COARSE_BITMAP_BYTES_PER_CHUNK,
                        COARSE_BITMAP_BYTES_PER_CHUNK);
            
            requests[i].output->computed = true;
        }
    }
    
    vmaUnmapMemory(core.getVmaAllocator(), m_stagingAlloc);
    
    return GpuResult::Success;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
