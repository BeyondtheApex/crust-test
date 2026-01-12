/**
 * @file AquiferGpuExecutor.cpp
 * @brief GPU Aquifer (含水层) 系统执行器实现
 */

#include "gpu/AquiferGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "generator/density_ir.h"
#include <sstream>
#include <cstring>

// Section 方块数量 (16x16x16)
constexpr size_t SECTION_BLOCK_COUNT = 4096;

namespace crust {
namespace gpu {

using namespace generator;

// ============================================================================
// 析构与资源释放
// ============================================================================

AquiferGpuExecutor::~AquiferGpuExecutor() {
    if (m_initialized) {
        shutdown();
    }
}

void AquiferGpuExecutor::shutdown() {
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
    
    auto destroyBuffer = [&](VkBuffer& buf, VmaAllocation& alloc) {
        if (buf != VK_NULL_HANDLE) {
            vmaDestroyBuffer(allocator, buf, alloc);
            buf = VK_NULL_HANDLE;
            alloc = VK_NULL_HANDLE;
        }
    };
    
    destroyBuffer(m_paramsBuffer, m_paramsAlloc);
    destroyBuffer(m_existenceBuffer, m_existenceAlloc);
    destroyBuffer(m_densityBuffer, m_densityAlloc);
    destroyBuffer(m_gridBuffer, m_gridAlloc);
    destroyBuffer(m_outputBuffer, m_outputAlloc);
    destroyBuffer(m_stagingBuffer, m_stagingAlloc);
    
    // 释放 Pipeline
    if (m_pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
    }
    
    // 释放 Pipeline Layout
    if (m_pipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
    }
    
    // 释放 Descriptor Set Layout
    if (m_descSetLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, m_descSetLayout, nullptr);
        m_descSetLayout = VK_NULL_HANDLE;
    }
    
    m_initialized = false;
    GPU_LOG_INFO("[AquiferGpuExecutor] 资源已释放");
}

void AquiferGpuExecutor::waitIdle() {
    if (!m_initialized) return;
    auto& core = VulkanCore::instance();
    vkDeviceWaitIdle(core.getDevice());
}

// ============================================================================
// 初始化
// ============================================================================

GpuResult AquiferGpuExecutor::initialize(
    const DensityIR& ir,
    const AquiferGpuConfig& config
) {
    if (m_initialized) {
        GPU_LOG_WARN("[AquiferGpuExecutor] 已初始化");
        return GpuResult::Success;
    }
    
    m_config = config;
    
    GPU_LOG_INFO("[AquiferGpuExecutor] 开始初始化...");
    
    GpuResult result;
    
    // 1. 创建 Descriptor Set Layout
    result = createDescriptorSetLayouts();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 创建 DescriptorSetLayout 失败");
        shutdown();
        return result;
    }
    
    // 2. 创建 Pipeline Layout
    result = createPipelineLayout();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 创建 PipelineLayout 失败");
        shutdown();
        return result;
    }
    
    // 3. 编译 Shader
    result = compileAquiferShader(ir);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 编译 Aquifer Shader 失败");
        shutdown();
        return result;
    }
    
    // 4. 创建 Buffers
    result = createBuffers();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 创建 Buffers 失败");
        shutdown();
        return result;
    }
    
    // 5. 分配 Descriptor Sets
    result = allocateDescriptorSets();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 分配 DescriptorSets 失败");
        shutdown();
        return result;
    }
    
    // 6. 创建 Command 资源
    result = createCommandResources();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] 创建 Command 资源失败");
        shutdown();
        return result;
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[AquiferGpuExecutor] 初始化完成");
    
    return GpuResult::Success;
}

// ============================================================================
// Descriptor Set Layout 创建
// ============================================================================

GpuResult AquiferGpuExecutor::createDescriptorSetLayouts() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // Aquifer 布局:
    // 0: 参数 UBO
    // 1: 垂直存在性数据 SSBO
    // 2: 密度采样数据 SSBO
    // 3: Aquifer 网格 SSBO
    // 4: 方块输出 SSBO
    // 5: 噪声数据 SSBO (barrierNoise 等)
    
    VkDescriptorSetLayoutBinding bindings[6] = {};
    
    // Binding 0: 参数 UBO
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    
    // Binding 1-5: SSBO
    for (int i = 1; i <= 5; i++) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    
    VkDescriptorSetLayoutCreateInfo layoutInfo = {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 6;
    layoutInfo.pBindings = bindings;
    
    if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, 
                                     &m_descSetLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Pipeline Layout 创建
// ============================================================================

GpuResult AquiferGpuExecutor::createPipelineLayout() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    VkPipelineLayoutCreateInfo layoutInfo = {};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &m_descSetLayout;
    
    if (vkCreatePipelineLayout(device, &layoutInfo, nullptr,
                                &m_pipelineLayout) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Buffer 创建
// ============================================================================

GpuResult AquiferGpuExecutor::createBuffers() {
    auto& core = VulkanCore::instance();
    VmaAllocator allocator = core.getVmaAllocator();
    
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    VmaAllocationCreateInfo allocInfo = {};
    
    // 参数 UBO
    bufferInfo.size = sizeof(AquiferParamsUBO) * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_paramsBuffer, &m_paramsAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // 垂直存在性数据 (~8.5KB per Chunk)
    bufferInfo.size = sizeof(VerticalExistenceData) * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    allocInfo.flags = 0;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_existenceBuffer, &m_existenceAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // 密度采样数据 (75 floats per section × maxBatchSize)
    bufferInfo.size = 75 * sizeof(float) * m_config.maxBatchSize;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_densityBuffer, &m_densityAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // Aquifer 网格缓存 (每个 Section 需要 ~2x2x3 = 12 个网格点)
    bufferInfo.size = sizeof(AquiferGridCell) * 12 * m_config.maxBatchSize;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_gridBuffer, &m_gridAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // 方块输出 (4096 bytes per Section)
    // 需要 HOST_ACCESS 因为 execute() 中会 map 来清零
    bufferInfo.size = 4096 * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                      VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_outputBuffer, &m_outputAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    // Staging Buffer
    bufferInfo.size = 4096 * m_config.maxBatchSize;
    bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    
    if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                        &m_stagingBuffer, &m_stagingAlloc, nullptr) != VK_SUCCESS) {
        return GpuResult::ErrorOutOfDeviceMemory;
    }
    
    GPU_LOG_INFO("[AquiferGpuExecutor] Buffers 创建完成");
    return GpuResult::Success;
}

// ============================================================================
// Descriptor Sets 分配
// ============================================================================

GpuResult AquiferGpuExecutor::allocateDescriptorSets() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    VkDescriptorPoolSize poolSizes[2] = {};
    poolSizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    poolSizes[0].descriptorCount = 2;
    poolSizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSizes[1].descriptorCount = 10;
    
    VkDescriptorPoolCreateInfo poolInfo = {};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = poolSizes;
    
    if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    VkDescriptorSetAllocateInfo allocInfoDS = {};
    allocInfoDS.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfoDS.descriptorPool = m_descriptorPool;
    allocInfoDS.descriptorSetCount = 1;
    allocInfoDS.pSetLayouts = &m_descSetLayout;
    
    if (vkAllocateDescriptorSets(device, &allocInfoDS, &m_descSet) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 更新 Descriptor Sets
    VkDescriptorBufferInfo bufferInfos[6] = {};
    
    bufferInfos[0].buffer = m_paramsBuffer;
    bufferInfos[0].range = VK_WHOLE_SIZE;
    
    bufferInfos[1].buffer = m_existenceBuffer;
    bufferInfos[1].range = VK_WHOLE_SIZE;
    
    bufferInfos[2].buffer = m_densityBuffer;
    bufferInfos[2].range = VK_WHOLE_SIZE;
    
    bufferInfos[3].buffer = m_gridBuffer;
    bufferInfos[3].range = VK_WHOLE_SIZE;
    
    bufferInfos[4].buffer = m_outputBuffer;
    bufferInfos[4].range = VK_WHOLE_SIZE;
    
    // 注意: bufferInfos[5] 需要从 IRGpuExecutor 获取噪声数据
    // 这里暂时使用 paramsBuffer 作为占位
    bufferInfos[5].buffer = m_paramsBuffer;
    bufferInfos[5].range = VK_WHOLE_SIZE;
    
    VkWriteDescriptorSet writes[6] = {};
    
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = m_descSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = &bufferInfos[0];
    
    for (int i = 1; i <= 5; i++) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = m_descSet;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &bufferInfos[i];
    }
    
    vkUpdateDescriptorSets(device, 6, writes, 0, nullptr);
    
    return GpuResult::Success;
}

// ============================================================================
// Command 资源创建
// ============================================================================

GpuResult AquiferGpuExecutor::createCommandResources() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    GpuResult result = core.createComputeCommandPool(0, &m_commandPool);
    if (result != GpuResult::Success) {
        return result;
    }
    
    VkCommandBufferAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    if (vkAllocateCommandBuffers(device, &allocInfo, &m_commandBuffer) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    VkFenceCreateInfo fenceInfo = {};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    
    if (vkCreateFence(device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    return GpuResult::Success;
}

// ============================================================================
// Aquifer Shader 生成
// ============================================================================

std::string AquiferGpuExecutor::generateAquiferShader(const DensityIR& ir) {
    std::ostringstream ss;
    
    ss << "#version 450\n";
    ss << "#extension GL_EXT_shader_explicit_arithmetic_types_int64 : enable\n";
    ss << "\n";
    ss << "// ========================================\n";
    ss << "// GPU Aquifer (含水层) 计算 Shader\n";
    ss << "// 完全在 GPU 上实现原版 Aquifer 逻辑\n";
    ss << "// ========================================\n";
    ss << "\n";
    
    // 工作组大小: 4x4x4 = 64 线程处理一个 Section
    ss << "layout(local_size_x = " << AQUIFER_WORKGROUP_SIZE_X 
       << ", local_size_y = " << AQUIFER_WORKGROUP_SIZE_Y
       << ", local_size_z = " << AQUIFER_WORKGROUP_SIZE_Z << ") in;\n";
    ss << "\n";
    
    // 常量定义
    ss << "// Aquifer 网格常量 (原版 Minecraft)\n";
    ss << "const int GRID_SPACING_X = " << AQUIFER_GRID_X_SPACING << ";\n";
    ss << "const int GRID_SPACING_Y = " << AQUIFER_GRID_Y_SPACING << ";\n";
    ss << "const int GRID_SPACING_Z = " << AQUIFER_GRID_Z_SPACING << ";\n";
    ss << "const int SEARCH_RANGE_X = " << AQUIFER_SEARCH_RANGE_X << ";\n";
    ss << "const int SEARCH_RANGE_Y = " << AQUIFER_SEARCH_RANGE_Y << ";\n";
    ss << "const int SEARCH_RANGE_Z = " << AQUIFER_SEARCH_RANGE_Z << ";\n";
    ss << "\n";
    
    // 方块类型常量
    ss << "const uint BLOCK_AIR = " << static_cast<int>(BLOCK_AIR) << "u;\n";
    ss << "const uint BLOCK_STONE = " << static_cast<int>(BLOCK_STONE) << "u;\n";
    ss << "const uint BLOCK_WATER = " << static_cast<int>(BLOCK_WATER) << "u;\n";
    ss << "const uint BLOCK_LAVA = " << static_cast<int>(BLOCK_LAVA) << "u;\n";
    ss << "\n";
    
    // UBO
    ss << "layout(set = 0, binding = 0) uniform Params {\n";
    ss << "    int sectionWorldX;\n";
    ss << "    int sectionWorldY;\n";
    ss << "    int sectionWorldZ;\n";
    ss << "    int sectionIndex;\n";
    ss << "    int minWorldY;\n";
    ss << "    int maxWorldY;\n";
    ss << "    int seaLevel;\n";
    ss << "    int lavaLevelY;\n";
    ss << "    int gridSpacingX;\n";
    ss << "    int gridSpacingY;\n";
    ss << "    int gridSpacingZ;\n";
    ss << "    int _pad;\n";
    ss << "} uParams;\n";
    ss << "\n";
    
    // SSBOs
    ss << "// 垂直存在性位图\n";
    ss << "layout(set = 0, binding = 1) buffer ExistenceData {\n";
    ss << "    uint64_t coarseBitmap[256 * 4];  // 256 列 × 4 words\n";
    ss << "    int surfaceY[256];               // 精细表面 Y\n";
    ss << "} uExistence;\n";
    ss << "\n";
    
    ss << "// 密度采样数据\n";
    ss << "layout(set = 0, binding = 2) buffer DensityData {\n";
    ss << "    float samples[];\n";
    ss << "} uDensity;\n";
    ss << "\n";
    
    ss << "// Aquifer 网格缓存\n";
    ss << "layout(set = 0, binding = 3) buffer AquiferGrid {\n";
    ss << "    ivec4 locations[];   // xyz = 位置, w = 水位\n";
    ss << "} uGrid;\n";
    ss << "\n";
    
    ss << "// 方块输出\n";
    ss << "layout(set = 0, binding = 4) buffer BlockOutput {\n";
    ss << "    uint blocks[];  // 打包的方块数据\n";
    ss << "} uOutput;\n";
    ss << "\n";
    
    ss << "// 噪声数据 (barrierNoise, fluidLevelFloodedness 等)\n";
    ss << "layout(set = 0, binding = 5) buffer NoiseData {\n";
    ss << "    float noiseValues[];\n";
    ss << "} uNoise;\n";
    ss << "\n";
    
    // 辅助函数
    ss << "// ========================================\n";
    ss << "// 辅助函数\n";
    ss << "// ========================================\n";
    ss << "\n";
    
    // 从位图获取表面 Y
    ss << "// 从粗粒度位图找最高 Section\n";
    ss << "int findHighestSection(int columnIdx) {\n";
    ss << "    int baseOffset = columnIdx * 4;\n";
    ss << "    for (int w = 3; w >= 0; w--) {\n";
    ss << "        uint64_t word = uExistence.coarseBitmap[baseOffset + w];\n";
    ss << "        if (word != uint64_t(0)) {\n";
    ss << "            int bitIdx = findMSB(uint(word >> 32));\n";
    ss << "            if (bitIdx < 0) bitIdx = findMSB(uint(word)) - 32;\n";
    ss << "            else bitIdx += 32;\n";
    ss << "            return (w * 64 + bitIdx) - 128;\n";
    ss << "        }\n";
    ss << "    }\n";
    ss << "    return -128;\n";
    ss << "}\n";
    ss << "\n";
    
    // 获取精细表面 Y
    ss << "int getSurfaceY(int localX, int localZ) {\n";
    ss << "    int columnIdx = localZ * 16 + localX;\n";
    ss << "    int fineSurface = uExistence.surfaceY[columnIdx];\n";
    ss << "    if (fineSurface != 0) return fineSurface;\n";
    ss << "    // 回退到粗粒度\n";
    ss << "    return findHighestSection(columnIdx) * 16 + 8;\n";
    ss << "}\n";
    ss << "\n";
    
    // 简化的噪声函数占位
    ss << "// TODO: 从 IR 生成完整噪声函数\n";
    ss << "float barrierNoise(int x, int y, int z) {\n";
    ss << "    // 简化实现 - 实际应该从 DensityIR 生成\n";
    ss << "    float fx = float(x) * 0.1;\n";
    ss << "    float fy = float(y) * 0.1;\n";
    ss << "    float fz = float(z) * 0.1;\n";
    ss << "    return sin(fx) * cos(fz) * sin(fy * 0.5);\n";
    ss << "}\n";
    ss << "\n";
    
    ss << "float fluidLevelFloodedness(int x, int y, int z) {\n";
    ss << "    return sin(float(x) * 0.05 + float(z) * 0.07) * 0.5;\n";
    ss << "}\n";
    ss << "\n";
    
    ss << "float lavaNoise(int x, int y, int z) {\n";
    ss << "    return sin(float(x) * 0.02 + float(z) * 0.03) * 0.7;\n";
    ss << "}\n";
    ss << "\n";

    return ss.str();
}

// 继续 generateAquiferShader - Aquifer 核心逻辑
std::string AquiferGpuExecutor::generateNoiseFunction(
    const DensityIR& ir, 
    const std::string& noiseName
) {
    // TODO: 实际应该从 IR 中找到对应的噪声函数并生成
    return "";
}

GpuResult AquiferGpuExecutor::compileAquiferShader(const DensityIR& ir) {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 生成完整 Shader
    std::ostringstream fullShader;
    fullShader << generateAquiferShader(ir);
    
    // Aquifer 核心逻辑
    fullShader << "// ========================================\n";
    fullShader << "// Aquifer 核心逻辑 (原版 Minecraft 移植)\n";
    fullShader << "// ========================================\n";
    fullShader << "\n";
    
    // similarity 函数
    fullShader << "// 计算两个距离的相似度\n";
    fullShader << "float similarity(int dist1, int dist2) {\n";
    fullShader << "    return 1.0 - float(abs(dist2 - dist1)) / 25.0;\n";
    fullShader << "}\n";
    fullShader << "\n";
    
    // 计算含水层状态
    fullShader << "// 计算含水层状态\n";
    fullShader << "struct FluidStatus {\n";
    fullShader << "    int fluidLevel;\n";
    fullShader << "    uint fluidType;  // 0=water, 1=lava\n";
    fullShader << "};\n";
    fullShader << "\n";
    
    fullShader << "FluidStatus computeFluid(int x, int y, int z, int surfaceY) {\n";
    fullShader << "    FluidStatus status;\n";
    fullShader << "    status.fluidLevel = uParams.seaLevel;\n";
    fullShader << "    status.fluidType = 0u;  // water\n";
    fullShader << "    \n";
    fullShader << "    // 检查是否在表面以下足够深\n";
    fullShader << "    if (y > surfaceY + 8) {\n";
    fullShader << "        return status;  // 使用海平面\n";
    fullShader << "    }\n";
    fullShader << "    \n";
    fullShader << "    // 计算洪泛度\n";
    fullShader << "    float floodedness = fluidLevelFloodedness(x, y, z);\n";
    fullShader << "    \n";
    fullShader << "    // 如果洪泛度高，使用随机水位\n";
    fullShader << "    if (floodedness > 0.0) {\n";
    fullShader << "        status.fluidLevel = surfaceY + int(floodedness * 20.0);\n";
    fullShader << "    }\n";
    fullShader << "    \n";
    fullShader << "    // 深层岩浆判定\n";
    fullShader << "    if (y < uParams.lavaLevelY && abs(lavaNoise(x, y, z)) > 0.3) {\n";
    fullShader << "        status.fluidType = 1u;  // lava\n";
    fullShader << "    }\n";
    fullShader << "    \n";
    fullShader << "    return status;\n";
    fullShader << "}\n";
    fullShader << "\n";
    
    // 主函数
    fullShader << "// ========================================\n";
    fullShader << "// Main 函数\n";
    fullShader << "// ========================================\n";
    fullShader << "\n";
    fullShader << "void main() {\n";
    fullShader << "    // 计算方块在 Section 内的局部坐标\n";
    fullShader << "    int localX = int(gl_GlobalInvocationID.x);\n";
    fullShader << "    int localY = int(gl_GlobalInvocationID.y);\n";
    fullShader << "    int localZ = int(gl_GlobalInvocationID.z);\n";
    fullShader << "    \n";
    fullShader << "    if (localX >= 16 || localY >= 16 || localZ >= 16) return;\n";
    fullShader << "    \n";
    fullShader << "    // 计算世界坐标\n";
    fullShader << "    int worldX = uParams.sectionWorldX + localX;\n";
    fullShader << "    int worldY = uParams.sectionWorldY + localY;\n";
    fullShader << "    int worldZ = uParams.sectionWorldZ + localZ;\n";
    fullShader << "    \n";
    fullShader << "    // 获取该列的表面 Y\n";
    fullShader << "    int surfaceY = getSurfaceY(localX, localZ);\n";
    fullShader << "    \n";
    fullShader << "    // 获取密度值 (从之前的采样结果插值)\n";
    fullShader << "    int blockIdx = localZ * 256 + localY * 16 + localX;\n";
    fullShader << "    float density = uDensity.samples[blockIdx];  // 简化，实际需要插值\n";
    fullShader << "    \n";
    fullShader << "    // 决定方块类型\n";
    fullShader << "    uint blockType = BLOCK_AIR;\n";
    fullShader << "    \n";
    fullShader << "    if (density > 0.0) {\n";
    fullShader << "        // 固体方块\n";
    fullShader << "        blockType = BLOCK_STONE;\n";
    fullShader << "    } else {\n";
    fullShader << "        // 空腔 - 检查是否需要填充流体\n";
    fullShader << "        FluidStatus fluid = computeFluid(worldX, worldY, worldZ, surfaceY);\n";
    fullShader << "        \n";
    fullShader << "        if (worldY < fluid.fluidLevel) {\n";
    fullShader << "            // 在水位以下，填充流体\n";
    fullShader << "            blockType = (fluid.fluidType == 1u) ? BLOCK_LAVA : BLOCK_WATER;\n";
    fullShader << "            \n";
    fullShader << "            // 检查屏障 - 两个含水层之间的边界\n";
    fullShader << "            float barrier = barrierNoise(worldX, worldY, worldZ);\n";
    fullShader << "            if (barrier > 0.5) {\n";
    fullShader << "                blockType = BLOCK_STONE;  // 屏障\n";
    fullShader << "            }\n";
    fullShader << "        }\n";
    fullShader << "    }\n";
    fullShader << "    \n";
    fullShader << "    // 写入输出 (4 个方块打包到一个 uint)\n";
    fullShader << "    int outputIdx = blockIdx / 4;\n";
    fullShader << "    int shift = (blockIdx % 4) * 8;\n";
    fullShader << "    atomicOr(uOutput.blocks[outputIdx], blockType << shift);\n";
    fullShader << "}\n";
    
    std::string glslCode = fullShader.str();
    
    // 编译
    ShaderCompiler compiler;
    ShaderCompileResult compileResult = compiler.compile(glslCode, ShaderType::Compute);
    if (!compileResult.success) {
        GPU_LOG_ERROR("[AquiferGpuExecutor] Shader 编译失败: %s", 
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
    }
    
    // 创建 Shader Module
    VkShaderModule shaderModule;
    GpuResult result = compiler.createShaderModule(compileResult.spirvCode, &shaderModule);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 创建 Pipeline
    VkPipelineShaderStageCreateInfo stageInfo = {};
    stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stageInfo.module = shaderModule;
    stageInfo.pName = "main";
    
    VkComputePipelineCreateInfo pipelineInfo = {};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stageInfo;
    pipelineInfo.layout = m_pipelineLayout;
    
    VkResult vkResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1,
                                                   &pipelineInfo, nullptr, &m_pipeline);
    
    vkDestroyShaderModule(device, shaderModule, nullptr);
    
    if (vkResult != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    GPU_LOG_INFO("[AquiferGpuExecutor] Aquifer Pipeline 创建成功");
    return GpuResult::Success;
}

GpuResult AquiferGpuExecutor::execute(const AquiferRequest& request) {
    if (!m_pipeline) {
        return GpuResult::ErrorNotInitialized;
    }
    
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    // 更新 UBO 参数
    AquiferParamsUBO params;
    params.sectionWorldX = request.worldX;
    params.sectionWorldY = request.worldY;
    params.sectionWorldZ = request.worldZ;
    params.seaLevel = request.seaLevel;
    params.lavaLevelY = request.lavaLevelY;
    params.chunkX = request.worldX >> 4;
    params.chunkZ = request.worldZ >> 4;
    params.columnCount = 256;
    
    // 上传参数
    void* mapped;
    vmaMapMemory(core.getVmaAllocator(), m_paramsAlloc, &mapped);
    memcpy(mapped, &params, sizeof(params));
    vmaUnmapMemory(core.getVmaAllocator(), m_paramsAlloc);
    
    // 上传存在性位图 (如果提供)
    if (request.existenceBitmap) {
        vmaMapMemory(core.getVmaAllocator(), m_existenceAlloc, &mapped);
        memcpy(mapped, request.existenceBitmap->data,
               sizeof(request.existenceBitmap->data));
        vmaUnmapMemory(core.getVmaAllocator(), m_existenceAlloc);
    }
    
    // 上传密度数据 (如果提供)
    if (request.densityData && request.densityCount > 0) {
        vmaMapMemory(core.getVmaAllocator(), m_densityAlloc, &mapped);
        memcpy(mapped, request.densityData, 
               request.densityCount * sizeof(float));
        vmaUnmapMemory(core.getVmaAllocator(), m_densityAlloc);
    }
    
    // 清空输出缓冲区
    vmaMapMemory(core.getVmaAllocator(), m_outputAlloc, &mapped);
    memset(mapped, 0, SECTION_BLOCK_COUNT);
    vmaUnmapMemory(core.getVmaAllocator(), m_outputAlloc);
    
    // 记录命令
    VkCommandBufferBeginInfo beginInfo = {};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    
    vkResetCommandBuffer(m_commandBuffer, 0);
    vkBeginCommandBuffer(m_commandBuffer, &beginInfo);
    
    vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
    vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            m_pipelineLayout, 0, 1, &m_descSet, 0, nullptr);
    
    // Dispatch: 16x16x16 方块 / 4x4x4 工作组 = 4x4x4 工作组
    vkCmdDispatch(m_commandBuffer, 4, 4, 4);
    
    // 添加内存屏障确保结果可读
    VkMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(m_commandBuffer,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
    
    vkEndCommandBuffer(m_commandBuffer);
    
    // 提交执行
    VkSubmitInfo submitInfo = {};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &m_commandBuffer;
    
    vkResetFences(device, 1, &m_fence);
    if (vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence) != VK_SUCCESS) {
        return GpuResult::ErrorUnknown;
    }
    
    // 等待完成
    vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
    
    return GpuResult::Success;
}

GpuResult AquiferGpuExecutor::readResults(AquiferOutputData* output) {
    if (!output) {
        return GpuResult::ErrorInvalidResource;
    }
    
    auto& core = VulkanCore::instance();
    
    void* mapped;
    vmaMapMemory(core.getVmaAllocator(), m_outputAlloc, &mapped);
    memcpy(output->blockTypes, mapped, SECTION_BLOCK_COUNT);
    vmaUnmapMemory(core.getVmaAllocator(), m_outputAlloc);
    
    return GpuResult::Success;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
