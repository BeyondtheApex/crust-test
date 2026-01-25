/**
 * @file VerticalExistenceGpuExecutor.cpp
 * @brief GPU 垂直存在性扫描执行器实现
 *
 * 使用真实的 DensityFunction IR 进行 Aquifer 分类：
 * - erosion, depth - Deep Dark 判断
 * - lavaNoise - Lava 区域判断
 * - floodedness - 干燥区域判断
 * - initialDensityWithoutJaggedness - 表面高度估算
 */

#include "gpu/VerticalExistenceGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "gpu/gpu_data_layout.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "generator/density_ir.h"
#include <sstream>
#include <fstream>

// 啟用 VE shader 導出 (調試用)
#define DEBUG_DUMP_VE_SHADER

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 析构与资源释放
    // ============================================================================

    VerticalExistenceGpuExecutor::~VerticalExistenceGpuExecutor()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    void VerticalExistenceGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      vkDeviceWaitIdle(device);

      // 释放 Fence
      if (m_fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(device, m_fence, nullptr);
        m_fence = VK_NULL_HANDLE;
      }

      // 释放 Command 资源
      if (m_commandPool != VK_NULL_HANDLE)
      {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
      }

      // 释放 Descriptor Pool
      if (m_descriptorPool != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
      }

      // 释放 Buffers
      VmaAllocator allocator = core.getVmaAllocator();

      if (m_paramsBuffer != VK_NULL_HANDLE)
      {
        vmaDestroyBuffer(allocator, m_paramsBuffer, m_paramsAlloc);
        m_paramsBuffer = VK_NULL_HANDLE;
      }
      if (m_classifyOutputBuffer != VK_NULL_HANDLE)
      {
        vmaDestroyBuffer(allocator, m_classifyOutputBuffer, m_classifyOutputAlloc);
        m_classifyOutputBuffer = VK_NULL_HANDLE;
      }
      if (m_stagingBuffer != VK_NULL_HANDLE)
      {
        vmaDestroyBuffer(allocator, m_stagingBuffer, m_stagingAlloc);
        m_stagingBuffer = VK_NULL_HANDLE;
      }

      // 释放噪声 Buffers (使用 ResourceSystem)
      auto &resourceSystem = ResourceSystem::instance();
      resourceSystem.destroyBuffer(m_noiseDataSSBO);
      resourceSystem.destroyBuffer(m_splineDataSSBO);
      resourceSystem.destroyBuffer(m_blendedNoiseSSBO);
      resourceSystem.destroyBuffer(m_endIslandSSBO);
      resourceSystem.destroyBuffer(m_perlinSimplexSSBO);

      // 释放 Pipelines
      if (m_classifyPipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_classifyPipeline, nullptr);
        m_classifyPipeline = VK_NULL_HANDLE;
      }

      // 释放 Pipeline Layouts
      if (m_classifyPipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_classifyPipelineLayout, nullptr);
        m_classifyPipelineLayout = VK_NULL_HANDLE;
      }

      // 释放 Descriptor Set Layouts
      if (m_classifyDescSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_classifyDescSetLayout, nullptr);
        m_classifyDescSetLayout = VK_NULL_HANDLE;
      }
      if (m_noiseDescSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_noiseDescSetLayout, nullptr);
        m_noiseDescSetLayout = VK_NULL_HANDLE;
      }

      // 释放合并的 IR
      m_mergedNoiseIR.reset();

      m_initialized = false;
      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Shutdown 完成");
    }

    void VerticalExistenceGpuExecutor::setRegionCache2DPool(VkBuffer regionPoolBuffer, size_t slotSizeBytes)
    {
      m_regionPoolBuffer = regionPoolBuffer;
      m_regionSlotSizeBytes = slotSizeBytes;

      // 更新 descriptor set 绑定
      if (m_classifyDescSet != VK_NULL_HANDLE && regionPoolBuffer != VK_NULL_HANDLE)
      {
        auto &core = VulkanCore::instance();
        VkDevice device = core.getDevice();

        VkDescriptorBufferInfo regionPoolInfo = {regionPoolBuffer, 0, VK_WHOLE_SIZE};

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_classifyDescSet;
        write.dstBinding = 2;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &regionPoolInfo;

        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        GPU_LOG_INFO("[VE] Region Pool buffer bound to descriptor set (slot size: %zu bytes)", slotSizeBytes);
      }
    }

    void VerticalExistenceGpuExecutor::setRegionCache2DPool(GpuRegionCache2DPool *pool)
    {
      if (!pool || !pool->isInitialized())
      {
        GPU_LOG_WARN("[VE] Cannot set null or uninitialized Region Pool");
        return;
      }

      // 调用低级接口
      setRegionCache2DPool(pool->getBuffer(), pool->getSlotSize());
      m_regionCache2dPool = pool; // 保存指针用于查询
    }

    void VerticalExistenceGpuExecutor::setCustomCache2DIRs(
        const generator::DensityIR *customIRs[],
        size_t count)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[VE] Cannot set custom Cache2D IRs after initialization");
        return;
      }

      // 使用 vector 动态存储，无固定限制
      m_customCache2DCount = static_cast<uint32_t>(count);
      m_customCache2DIRs.clear();
      m_customCache2DIRs.reserve(count);

      for (size_t i = 0; i < count; ++i)
      {
        m_customCache2DIRs.push_back(customIRs[i]);
      }

      GPU_LOG_INFO("[VE] Set %u custom Cache2D IRs", m_customCache2DCount);
    }

    void VerticalExistenceGpuExecutor::waitIdle()
    {
      auto &core = VulkanCore::instance();
      if (m_fence != VK_NULL_HANDLE)
      {
        vkWaitForFences(core.getDevice(), 1, &m_fence, VK_TRUE, UINT64_MAX);
      }
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::initialize(
        const generator::DensityIR *veIRs[IR_COUNT],
        const VerticalExistenceExecutorConfig &config)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[VerticalExistenceGpuExecutor] 已初始化，跳过");
        return GpuResult::Success;
      }

      // 验证所有 IR
      for (int i = 0; i < IR_COUNT; ++i)
      {
        if (!veIRs[i])
        {
          GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] VE IR %d is null", i);
          return GpuResult::ErrorUnknown;
        }
        m_veIRs[i] = veIRs[i];
      }

      m_config = config;

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 初始化: %d 个 IR (8个2D + 3个其他)",
                   IR_COUNT);
      GPU_LOG_INFO("  2D IRs: temp=%zu, humid=%zu, cont=%zu, eros=%zu, ridge=%zu nodes",
                   m_veIRs[IR_TEMPERATURE]->nodes.size(),
                   m_veIRs[IR_HUMIDITY]->nodes.size(),
                   m_veIRs[IR_CONTINENTALNESS]->nodes.size(),
                   m_veIRs[IR_EROSION]->nodes.size(),
                   m_veIRs[IR_RIDGES]->nodes.size());
      GPU_LOG_INFO("  Other IRs: initDensity=%zu nodes",
                   m_veIRs[IR_INITIAL_DENSITY]->nodes.size());

      GpuResult result;

      // 1. 创建合并 IR (需要在 Shader 编译之前)
      m_mergedNoiseIR = createMergedNoiseIR();
      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建合并 IR 失败");
        return GpuResult::ErrorUnknown;
      }

      // 2. 创建 Descriptor Set Layouts
      result = createDescriptorSetLayouts();
      if (result != GpuResult::Success)
        return result;

      // 3. 创建 Pipeline Layouts
      result = createPipelineLayouts();
      if (result != GpuResult::Success)
        return result;

      // 4. 编译分类 Shader
      result = compileClassifyShader();
      if (result != GpuResult::Success)
        return result;

      // 5. 创建 Buffers
      result = createBuffers();
      if (result != GpuResult::Success)
        return result;

      // 6. 上传噪声数据
      result = uploadStaticData();
      if (result != GpuResult::Success)
        return result;

      // 7. 分配 Descriptor Sets
      result = allocateDescriptorSets();
      if (result != GpuResult::Success)
        return result;

      // 8. 创建 Command 资源
      result = createCommandResources();
      if (result != GpuResult::Success)
        return result;

      m_initialized = true;
      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 初始化成功 (使用真实 VE IRs)");
      return GpuResult::Success;
    }

    // ============================================================================
    // Descriptor Set Layouts
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::createDescriptorSetLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 分类 Descriptor Set Layout (Set 0)
      // Binding 0: Params SSBO (数组)
      // Binding 1: Output SSBO (数组)
      // Binding 2: Cache2D Pool SSBO (直接写入，避免 readback + 再上传)
      VkDescriptorSetLayoutBinding classifyBindings[3] = {};

      classifyBindings[0].binding = 0;
      classifyBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      classifyBindings[0].descriptorCount = 1;
      classifyBindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      classifyBindings[1].binding = 1;
      classifyBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      classifyBindings[1].descriptorCount = 1;
      classifyBindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      classifyBindings[2].binding = 2;
      classifyBindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      classifyBindings[2].descriptorCount = 1;
      classifyBindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      VkDescriptorSetLayoutCreateInfo classifyLayoutInfo = {};
      classifyLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      classifyLayoutInfo.bindingCount = 3;
      classifyLayoutInfo.pBindings = classifyBindings;

      if (vkCreateDescriptorSetLayout(device, &classifyLayoutInfo, nullptr, &m_classifyDescSetLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Classify Descriptor Set Layout 失败");
        return GpuResult::ErrorUnknown;
      }

      // 噪声数据 Descriptor Set Layout (Set 1) - 5 个 SSBO
      VkDescriptorSetLayoutBinding noiseBindings[5] = {};
      for (int i = 0; i < 5; i++)
      {
        noiseBindings[i].binding = i;
        noiseBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        noiseBindings[i].descriptorCount = 1;
        noiseBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
      }

      VkDescriptorSetLayoutCreateInfo noiseLayoutInfo = {};
      noiseLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      noiseLayoutInfo.bindingCount = 5;
      noiseLayoutInfo.pBindings = noiseBindings;

      if (vkCreateDescriptorSetLayout(device, &noiseLayoutInfo, nullptr, &m_noiseDescSetLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Noise Descriptor Set Layout 失败");
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Descriptor Set Layouts 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // Pipeline Layouts
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::createPipelineLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkDescriptorSetLayout layouts[2] = {m_classifyDescSetLayout, m_noiseDescSetLayout};

      VkPipelineLayoutCreateInfo layoutInfo = {};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = 2;
      layoutInfo.pSetLayouts = layouts;

      if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_classifyPipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Classify Pipeline Layout 失败");
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Pipeline Layouts 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // Buffers
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::createBuffers()
    {
      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      VkBufferCreateInfo bufferInfo = {};
      bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

      VmaAllocationCreateInfo allocInfo = {};
      allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
      allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                        VMA_ALLOCATION_CREATE_MAPPED_BIT;

      // Params Buffer (Host Visible SSBO) - 支持批处理 Region
      bufferInfo.size = sizeof(VerticalScanParamsUBO) * m_config.maxBatchSize;
      bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

      if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                          &m_paramsBuffer, &m_paramsAlloc, nullptr) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Params Buffer 失败");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // Classify Output Buffer (Host Visible SSBO) - Region 模式
      // Region 输出: 9 × (16 bytes header + 800 bytes Cache2D) = 9 × 816 = 7344 bytes per Region
      constexpr VkDeviceSize OUTPUT_SIZE_PER_CHUNK = 816;
      constexpr VkDeviceSize OUTPUT_SIZE_PER_REGION = OUTPUT_SIZE_PER_CHUNK * VE_CHUNKS_PER_REGION;
      bufferInfo.size = OUTPUT_SIZE_PER_REGION * m_config.maxBatchSize;
      bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;

      if (vmaCreateBuffer(allocator, &bufferInfo, &allocInfo,
                          &m_classifyOutputBuffer, &m_classifyOutputAlloc, nullptr) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Classify Output Buffer 失败");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Buffers 创建成功 (Region 模式: %zu bytes/Region)",
                   static_cast<size_t>(OUTPUT_SIZE_PER_REGION));
      return GpuResult::Success;
    }

    // ============================================================================
    // 合并多个 IR 的噪声数据
    // ============================================================================

    std::unique_ptr<DensityIR> VerticalExistenceGpuExecutor::createMergedNoiseIR()
    {
      auto mergedIR = std::make_unique<DensityIR>();

      // 遍历所有 VE IR，合并噪声数据
      // 策略：
      // 1. 收集所有 NormalNoiseData，去重合并
      // 2. 收集所有 BlendedNoiseData
      // 3. 收集所有 SplineData
      // 等等

      // 对于大多数情况，VE 函数引用的噪声是相同的
      // 我们按顺序合并，记录每个 IR 对噪声索引的偏移

      for (int i = 0; i < IR_COUNT; ++i)
      {
        const DensityIR *ir = m_veIRs[i];
        if (!ir)
        {
          m_veIRNoiseOffsets[i] = 0; // 无 IR 时偏移为 0
          continue;
        }

        // 记录当前 IR 的噪声偏移量 (在合并数据中的起始位置)
        m_veIRNoiseOffsets[i] = static_cast<uint32_t>(mergedIR->noiseData.size());

        // 合并 NormalNoiseData
        // 简化策略：直接追加（可能有重复，但保证正确）
        for (const auto &noise : ir->noiseData)
        {
          mergedIR->noiseData.push_back(noise);
        }

        // 合并 BlendedNoiseData
        for (const auto &blended : ir->blendedNoiseData)
        {
          mergedIR->blendedNoiseData.push_back(blended);
        }

        // 合并 EndIslandData
        for (const auto &endIsland : ir->endIslandData)
        {
          mergedIR->endIslandData.push_back(endIsland);
        }

        // 合并 PerlinSimplexData
        for (const auto &perlinSimplex : ir->perlinSimplexData)
        {
          mergedIR->perlinSimplexData.push_back(perlinSimplex);
        }

        // 合并 Spline 数据
        for (const auto &spline : ir->splines)
        {
          mergedIR->splines.push_back(spline);
        }

        GPU_LOG_DEBUG("[VerticalExistenceGpuExecutor] 合并 IR %d: noiseOffset=%u, noise=%zu, blended=%zu, splines=%zu",
                      i, m_veIRNoiseOffsets[i], ir->noiseData.size(), ir->blendedNoiseData.size(), ir->splines.size());
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 合并 IR 完成: "
                   "noise=%zu, blended=%zu, endIsland=%zu, perlinSimplex=%zu, splines=%zu",
                   mergedIR->noiseData.size(),
                   mergedIR->blendedNoiseData.size(),
                   mergedIR->endIslandData.size(),
                   mergedIR->perlinSimplexData.size(),
                   mergedIR->splines.size());

      return mergedIR;
    }

    // ============================================================================
    // 噪声数据上传 (使用 GpuDataPacker 打包真实噪声数据)
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::uploadStaticData()
    {
      auto &resources = ResourceSystem::instance();
      auto &core = VulkanCore::instance();

      // 使用已创建的合并 IR (在 initialize 中创建)
      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 合并 IR 未创建");
        return GpuResult::ErrorInvalidResource;
      }

      // 使用合并 IR 打包噪声数据
      auto noiseData = GpuDataPacker::packNoiseData(*m_mergedNoiseIR);
      auto splineData = GpuDataPacker::packSplineData(*m_mergedNoiseIR);
      auto blendedData = GpuDataPacker::packBlendedNoiseData(*m_mergedNoiseIR);
      auto endIslandData = GpuDataPacker::packEndIslandNoiseData(*m_mergedNoiseIR);
      auto perlinData = GpuDataPacker::packPerlinSimplexNoiseData(*m_mergedNoiseIR);

      // 如果数据为空，使用最小占位
      if (noiseData.empty())
        noiseData.resize(16, 0);
      if (splineData.empty())
        splineData.resize(16, 0);
      if (blendedData.empty())
        blendedData.resize(16, 0);
      if (endIslandData.empty())
        endIslandData.resize(16, 0);
      if (perlinData.empty())
        perlinData.resize(16, 0);

      // 创建 Buffers
      GpuResult result;

      result = resources.createStorageBuffer(noiseData.size(), &m_noiseDataSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 NoiseData Buffer 失败");
        return result;
      }

      result = resources.createStorageBuffer(splineData.size(), &m_splineDataSSBO);
      if (result != GpuResult::Success)
        return result;

      result = resources.createStorageBuffer(blendedData.size(), &m_blendedNoiseSSBO);
      if (result != GpuResult::Success)
        return result;

      result = resources.createStorageBuffer(endIslandData.size(), &m_endIslandSSBO);
      if (result != GpuResult::Success)
        return result;

      result = resources.createStorageBuffer(perlinData.size(), &m_perlinSimplexSSBO);
      if (result != GpuResult::Success)
        return result;

      // 创建临时命令缓冲区用于数据上传
      VkCommandPool tempPool = VK_NULL_HANDLE;
      result = core.createComputeCommandPool(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, &tempPool);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建临时 CommandPool 失败");
        return result;
      }

      VkCommandBuffer cmdBuffer;
      VkCommandBufferAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = tempPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &cmdBuffer) != VK_SUCCESS)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return GpuResult::ErrorUnknown;
      }

      VkCommandBufferBeginInfo beginInfo{};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(cmdBuffer, &beginInfo);

      // 使用 staging buffer 上传所有数据
      result = resources.uploadToBuffer(cmdBuffer, noiseData.data(), noiseData.size(),
                                        m_noiseDataSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      result = resources.uploadToBuffer(cmdBuffer, splineData.data(), splineData.size(),
                                        m_splineDataSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      result = resources.uploadToBuffer(cmdBuffer, blendedData.data(), blendedData.size(),
                                        m_blendedNoiseSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      result = resources.uploadToBuffer(cmdBuffer, endIslandData.data(), endIslandData.size(),
                                        m_endIslandSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      result = resources.uploadToBuffer(cmdBuffer, perlinData.data(), perlinData.size(),
                                        m_perlinSimplexSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);
        return result;
      }

      // 提交并等待完成
      vkEndCommandBuffer(cmdBuffer);

      VkSubmitInfo submitInfo{};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &cmdBuffer;

      VkFence uploadFence;
      VkFenceCreateInfo fenceInfo{};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      vkCreateFence(core.getDevice(), &fenceInfo, nullptr, &uploadFence);

      vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, uploadFence);
      vkWaitForFences(core.getDevice(), 1, &uploadFence, VK_TRUE, UINT64_MAX);

      vkDestroyFence(core.getDevice(), uploadFence, nullptr);
      vkDestroyCommandPool(core.getDevice(), tempPool, nullptr);

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 噪声数据上传完成: "
                   "noise=%zu, spline=%zu, blended=%zu, endIsland=%zu, perlin=%zu bytes",
                   noiseData.size(), splineData.size(), blendedData.size(),
                   endIslandData.size(), perlinData.size());

      // 占位 buffer 逻辑已移除，现在所有 buffer 都正确创建
      // 以下是原有的占位逻辑兼容检查
      GpuBuffer *buffers[] = {
          &m_noiseDataSSBO, &m_splineDataSSBO, &m_blendedNoiseSSBO,
          &m_endIslandSSBO, &m_perlinSimplexSSBO};

      for (auto *buf : buffers)
      {
        if (!buf->isValid())
        {
          GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] Buffer 创建失败");
          return GpuResult::ErrorBufferAllocationFailed;
        }
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] 静态数据上传完成");
      return GpuResult::Success;
    }

    // ============================================================================
    // Descriptor Sets
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::allocateDescriptorSets()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 创建 Descriptor Pool
      // Set 0: 3 SSBO (params + output + cache2dPool)
      // Set 1: 5 SSBO (noise data)
      VkDescriptorPoolSize poolSizes[1] = {};
      poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      poolSizes[0].descriptorCount = 8; // 3 (params + output + cache2dPool) + 5 noise

      VkDescriptorPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.maxSets = 2;
      poolInfo.poolSizeCount = 1;
      poolInfo.pPoolSizes = poolSizes;

      if (vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Descriptor Pool 失败");
        return GpuResult::ErrorUnknown;
      }

      // 分配 Descriptor Sets
      VkDescriptorSetLayout layouts[2] = {m_classifyDescSetLayout, m_noiseDescSetLayout};
      VkDescriptorSet sets[2];

      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 2;
      allocInfo.pSetLayouts = layouts;

      if (vkAllocateDescriptorSets(device, &allocInfo, sets) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 分配 Descriptor Sets 失败");
        return GpuResult::ErrorUnknown;
      }

      m_classifyDescSet = sets[0];
      m_noiseDescSet = sets[1];

      // 更新 Classify Descriptor Set (都是 SSBO)
      VkDescriptorBufferInfo paramsInfo = {m_paramsBuffer, 0, VK_WHOLE_SIZE};
      VkDescriptorBufferInfo outputInfo = {m_classifyOutputBuffer, 0, VK_WHOLE_SIZE};

      // Cache2D Pool 使用占位 buffer (output buffer 作为占位)
      // 实际使用前需要调用 updateCache2DPoolBinding()
      VkDescriptorBufferInfo cache2dPoolInfo = {m_classifyOutputBuffer, 0, VK_WHOLE_SIZE};

      VkWriteDescriptorSet writes[3] = {};
      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = m_classifyDescSet;
      writes[0].dstBinding = 0;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[0].pBufferInfo = &paramsInfo;

      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = m_classifyDescSet;
      writes[1].dstBinding = 1;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pBufferInfo = &outputInfo;

      writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[2].dstSet = m_classifyDescSet;
      writes[2].dstBinding = 2;
      writes[2].descriptorCount = 1;
      writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[2].pBufferInfo = &cache2dPoolInfo;

      vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);

      // 更新 Noise Descriptor Set (占位)
      VkDescriptorBufferInfo noiseInfos[5] = {
          {m_noiseDataSSBO.buffer, 0, VK_WHOLE_SIZE},
          {m_splineDataSSBO.buffer, 0, VK_WHOLE_SIZE},
          {m_blendedNoiseSSBO.buffer, 0, VK_WHOLE_SIZE},
          {m_endIslandSSBO.buffer, 0, VK_WHOLE_SIZE},
          {m_perlinSimplexSSBO.buffer, 0, VK_WHOLE_SIZE}};

      VkWriteDescriptorSet noiseWrites[5] = {};
      for (int i = 0; i < 5; i++)
      {
        noiseWrites[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        noiseWrites[i].dstSet = m_noiseDescSet;
        noiseWrites[i].dstBinding = i;
        noiseWrites[i].descriptorCount = 1;
        noiseWrites[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        noiseWrites[i].pBufferInfo = &noiseInfos[i];
      }

      vkUpdateDescriptorSets(device, 5, noiseWrites, 0, nullptr);

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Descriptor Sets 分配成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // Command Resources
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::createCommandResources()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // Command Pool
      VkCommandPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value();
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

      if (vkCreateCommandPool(device, &poolInfo, nullptr, &m_commandPool) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Command Pool 失败");
        return GpuResult::ErrorUnknown;
      }

      // Command Buffer
      VkCommandBufferAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_commandPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(device, &allocInfo, &m_commandBuffer) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 分配 Command Buffer 失败");
        return GpuResult::ErrorUnknown;
      }

      // Fence
      VkFenceCreateInfo fenceInfo = {};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (vkCreateFence(device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Fence 失败");
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Command Resources 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // Shader 生成 (使用真实噪声和 IR 编译)
    // ============================================================================

    std::string VerticalExistenceGpuExecutor::generateClassifyShader()
    {
      std::stringstream ss;

      // 使用合并的 IR 来生成噪声绑定
      // 每个 VE 函数单独编译，使用相同的噪声数据布局
      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] Merged IR is null");
        return "";
      }
      const DensityIR *primaryIR = m_mergedNoiseIR.get();

      ss << "#version 450\n";
      ss << "\n";
      ss << "// ========================================\n";
      ss << "// Region VE Shader (Region 模式)\n";
      ss << "// 每个 workgroup 处理一个 Region (3×3 = 9 Chunks)\n";
      ss << "// gl_GlobalInvocationID.x = region index\n";
      ss << "// 支持 8 标准噪声 + " << m_customCache2DCount << " 自定义噪声\n";
      ss << "// ========================================\n";
      ss << "\n";
      ss << "layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;\n";
      ss << "\n";

      // Region 常量
      ss << "// Region 常量\n";
      ss << "const int REGION_SIZE = 3;  // 3×3 Chunks\n";
      ss << "const uint CHUNKS_PER_REGION = 9u;\n";
      ss << "const uint SURFACE_HEIGHTS_PER_CHUNK = 16u;  // 4×4 采样点\n";
      ss << "\n";

      // Params 结构 (Region 模式)
      ss << "struct RegionParams {\n";
      ss << "    int regionX;         // Region 坐标\n";
      ss << "    int regionZ;\n";
      ss << "    int regionSlot;      // Region Pool slot 索引\n";
      ss << "    int minWorldY;\n";
      ss << "    int maxWorldY;\n";
      ss << "    int seaLevel;\n";
      ss << "    int padding[2];\n";
      ss << "};\n";
      ss << "\n";

      // SSBO - Params 数组
      ss << "layout(set = 0, binding = 0) readonly buffer ParamsBuffer {\n";
      ss << "    RegionParams params[];\n";
      ss << "} uParams;\n";
      ss << "\n";

      // Cache2D 常量 - 与 GpuRegionCache2DPool 布局保持一致
      // 使用 12 个内置噪声 (8 标准 + 4 Large Biomes) + 自定义噪声
      constexpr uint32_t BUILTIN_NOISE_COUNT = 12; // REGION_CACHE2D_BUILTIN_NOISE_COUNT
      uint32_t totalNoiseCount = BUILTIN_NOISE_COUNT + m_customCache2DCount;
      uint32_t cache2dFloatsPerChunk = totalNoiseCount * 25;                                  // (12+N) × 25 per Chunk
      uint32_t cache2dFloatsPerRegion = cache2dFloatsPerChunk * VE_CHUNKS_PER_REGION;         // × 9 Chunks
      uint32_t surfaceHeightsPerRegion = VE_SURFACE_HEIGHTS_PER_CHUNK * VE_CHUNKS_PER_REGION; // 16 × 9 = 144

      ss << "// Cache2D 常量 (与 GpuRegionCache2DPool 布局匹配)\n";
      ss << "const uint CACHE2D_POINTS_X = 5u;\n";
      ss << "const uint CACHE2D_POINTS_Z = 5u;\n";
      ss << "const uint CACHE2D_POINTS_2D = 25u;\n";
      ss << "const uint CACHE2D_NUM_STANDARD_NOISES = 8u;  // 标准噪声数量 (回读到 CPU, 索引 0-7)\n";
      ss << "const uint CACHE2D_NUM_LARGE_NOISES = 4u;     // Large Biomes 噪声数量 (索引 8-11, 当前不计算但保留空间)\n";
      ss << "const uint CACHE2D_NUM_BUILTIN_NOISES = 12u;  // 内置噪声总数 (8 + 4)\n";
      ss << "const uint CACHE2D_NUM_CUSTOM_NOISES = " << m_customCache2DCount << "u;  // 自定义噪声数量 (索引 12+)\n";
      ss << "const uint CACHE2D_NUM_TOTAL_NOISES = " << totalNoiseCount << "u;  // 总噪声数量 (12+N)\n";
      ss << "const uint CACHE2D_FLOATS_PER_CHUNK = " << cache2dFloatsPerChunk << "u;\n";
      ss << "const uint CACHE2D_FLOATS_PER_REGION = " << cache2dFloatsPerRegion << "u;\n";
      ss << "const uint SURFACE_HEIGHTS_PER_REGION = " << surfaceHeightsPerRegion << "u;\n";
      ss << "const uint CACHE2D_CELL_WIDTH = 4u;\n";
      ss << "\n";
      ss << "// 噪声类型索引 (标准 8 个)\n";
      ss << "const uint NOISE_TEMPERATURE = 0u;\n";
      ss << "const uint NOISE_HUMIDITY = 1u;\n";
      ss << "const uint NOISE_CONTINENTALNESS = 2u;\n";
      ss << "const uint NOISE_EROSION = 3u;\n";
      ss << "const uint NOISE_RIDGES = 4u;\n";
      ss << "const uint NOISE_SHIFT_X = 5u;\n";
      ss << "const uint NOISE_SHIFT_Z = 6u;\n";
      ss << "const uint NOISE_OFFSET = 7u;\n";
      ss << "// Large Biomes 索引 (8-11, 预留空间但当前不计算)\n";
      ss << "const uint NOISE_TEMPERATURE_LARGE = 8u;\n";
      ss << "const uint NOISE_HUMIDITY_LARGE = 9u;\n";
      ss << "const uint NOISE_CONTINENTALNESS_LARGE = 10u;\n";
      ss << "const uint NOISE_EROSION_LARGE = 11u;\n";

      // 自定义噪声索引常量 (从 12 开始)
      for (uint32_t i = 0; i < m_customCache2DCount; ++i)
      {
        ss << "const uint NOISE_CUSTOM_" << i << " = " << (BUILTIN_NOISE_COUNT + i) << "u;\n";
      }
      ss << "\n";

      // Region 输出结构 - 9 Chunks 的结果
      ss << "// 每 Chunk 结果 (16 bytes header + 200 floats = 816 bytes)\n";
      ss << "struct ChunkResult {\n";
      ss << "    int surfaceY;           // 精确表面 Y (方块粒度)\n";
      ss << "    int surfaceSectionY;    // 表面 Section Y\n";
      ss << "    uint flags;             // 标志位\n";
      ss << "    uint _pad0;             // 填充到 16 bytes\n";
      ss << "    float cache2dGrid[200]; // 8 标准噪声 × 25 采样点 (回读到 CPU)\n";
      ss << "};\n";
      ss << "\n";
      ss << "// Region 结果 (9 × ChunkResult)\n";
      ss << "struct RegionResult {\n";
      ss << "    ChunkResult chunks[9];  // localZ * 3 + localX 布局\n";
      ss << "};\n";
      ss << "\n";
      ss << "// 标志位定义\n";
      ss << "const uint VE_FLAG_VALID = 0x01u;\n";
      ss << "const uint VE_FLAG_DEEP_DARK = 0x02u;\n";
      ss << "const uint VE_FLAG_HAS_SURFACE = 0x04u;\n";
      ss << "\n";

      ss << "layout(set = 0, binding = 1) buffer ClassifyOutput {\n";
      ss << "    RegionResult results[];\n";
      ss << "} uOutput;\n";
      ss << "\n";

      // Region Pool SSBO (set 0, binding 2) - VE 直接写入
      // 布局: [Cache2D: 9 Chunks × (12+N) noises × 25 points] + [SurfaceHeights: 9 × 16 int16]
      uint32_t regionSlotFloats = cache2dFloatsPerRegion + (surfaceHeightsPerRegion + 1) / 2; // int16 打包
      ss << "// Region Pool 布局 (与 GpuRegionCache2DPool 匹配):\n";
      ss << "//   [0, " << cache2dFloatsPerRegion << "): Cache2D (9 × " << totalNoiseCount << " × 25 floats)\n";
      ss << "//   [" << cache2dFloatsPerRegion << ", " << regionSlotFloats << "): Surface Heights (144 int16 打包为 72 floats)\n";
      ss << "const uint REGION_SLOT_FLOATS = " << regionSlotFloats << "u;\n";
      ss << "\n";
      ss << "layout(set = 0, binding = 2) buffer RegionPool {\n";
      ss << "    float data[];\n";
      ss << "} uRegionPool;\n";
      ss << "\n";

      // 生成 Set 1 噪声数据绑定 (与 ir_compiler.cpp 保持一致)
      ss << "// --- Set 1: 噪声数据 SSBO ---\n";

      // NormalNoise 数据结构定义
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "    uint _pad0, _pad1, _pad2;\n";
      ss << "};\n\n";

      // 噪声数据 SSBO
      ss << "layout(set = 1, binding = 0) buffer NoiseData {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // 样条数据 SSBO (如果需要)
      if (!primaryIR->splines.empty())
      {
        ss << "struct SplinePoint {\n";
        ss << "    float location;\n";
        ss << "    float value;\n";
        ss << "    float derivative;\n";
        ss << "    uint pad;\n";
        ss << "};\n\n";

        ss << "layout(set = 1, binding = 1) buffer SplineData {\n";
        ss << "    uint splineCount;\n";
        ss << "    uint pointArrayOffset;\n";
        ss << "    uint entryArrayOffset;\n";
        ss << "    uint _pad;\n";
        ss << "    uint rawData[];\n";
        ss << "} uSplineData;\n\n";
      }
      else
      {
        ss << "layout(set = 1, binding = 1) buffer SplineData {\n";
        ss << "    uint dummy;\n";
        ss << "} uSplineData;\n\n";
      }

      // BlendedNoise SSBO
      ss << "layout(set = 1, binding = 2) buffer BlendedNoiseData {\n";
      ss << "    uint blendedNoiseCount;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uBlendedNoise;\n\n";

      // EndIsland SSBO
      ss << "layout(set = 1, binding = 3) buffer EndIslandData {\n";
      ss << "    uint dummy;\n";
      ss << "} uEndIsland;\n\n";

      // PerlinSimplex SSBO
      ss << "layout(set = 1, binding = 4) buffer PerlinSimplexData {\n";
      ss << "    uint dummy;\n";
      ss << "} uPerlinSimplex;\n\n";

      // 添加噪声数据访问函数 (getOctaveData, getOctavePerm, etc.)
      ss << getNoiseAccessFunctionsGLSL();
      ss << "\n";

      // 添加噪声库函数
      ss << getNoiseLibraryGLSL();
      ss << "\n";

      // 如果有 BlendedNoise 数据
      if (!primaryIR->blendedNoiseData.empty())
      {
        ss << getBlendedNoiseLibraryGLSL();
        ss << "\n";
      }

      // 使用 IR 编译器编译每个 VE 函数
      // 注意：由于所有 IR 共享相同的噪声数据布局，我们只需要编译函数体
      DensityIRCompiler compiler;

      // ============================================
      // 编译 8 个 2D 噪声函数 (用于 Cache2DGrid)
      // ============================================
      ss << "// ============================================\n";
      ss << "// Compiled 2D Noise Functions for Cache2DGrid\n";
      ss << "// ============================================\n\n";

      // 2D 噪声函数名称映射
      static const char *noise2DFuncNames[IR_2D_COUNT] = {
          "computeTemperature",     // 0 = TEMPERATURE
          "computeHumidity",        // 1 = HUMIDITY
          "computeContinentalness", // 2 = CONTINENTALNESS
          "computeErosion",         // 3 = EROSION
          "computeRidges",          // 4 = RIDGES
          "computeShiftX",          // 5 = SHIFT_X
          "computeShiftZ",          // 6 = SHIFT_Z
          "computeOffset"           // 7 = OFFSET
      };

      // 编译 8 个标准 2D 噪声函数 (使用 compileDensityFunctionBody，不包含噪声库)
      // 每个 IR 使用其对应的噪声偏移量，将 IR 内部索引映射到合并 buffer 的全局索引
      for (int i = 0; i < IR_2D_COUNT; ++i)
      {
        if (m_veIRs[i])
        {
          // 使用该 IR 的噪声偏移量进行编译
          uint32_t noiseOffset = m_veIRNoiseOffsets[i];
          IRCompileResult result = compiler.compileDensityFunctionBody(*m_veIRs[i], noiseOffset);
          if (result.success)
          {
            std::string code = result.glslCode;
            // 替换函数名
            std::string newFuncDef = std::string("float ") + noise2DFuncNames[i] + "(";
            size_t pos = code.find("float computeDensity(");
            if (pos != std::string::npos)
            {
              code.replace(pos, 21, newFuncDef);
            }
            ss << code << "\n";
          }
          else
          {
            // 回退: 返回 0
            ss << "float " << noise2DFuncNames[i] << "(float x, float y, float z) { return 0.0; }\n\n";
          }
        }
        else
        {
          // IR 未提供: 返回 0
          ss << "float " << noise2DFuncNames[i] << "(float x, float y, float z) { return 0.0; }\n\n";
        }
      }

      // ============================================
      // 编译自定义 Cache2D 噪声函数 (仅 GPU)
      // ============================================
      if (m_customCache2DCount > 0)
      {
        ss << "// ============================================\n";
        ss << "// Custom Cache2D Noise Functions (GPU Only)\n";
        ss << "// ============================================\n\n";

        for (uint32_t i = 0; i < m_customCache2DCount; ++i)
        {
          std::string funcName = "computeCustomNoise" + std::to_string(i);
          if (m_customCache2DIRs[i])
          {
            IRCompileResult result = compiler.compileDensityFunctionBody(*m_customCache2DIRs[i]);
            if (result.success)
            {
              std::string code = result.glslCode;
              // 替换函数名
              std::string newFuncDef = "float " + funcName + "(";
              size_t pos = code.find("float computeDensity(");
              if (pos != std::string::npos)
              {
                code.replace(pos, 21, newFuncDef);
              }
              ss << code << "\n";
            }
            else
            {
              // 回退: 返回 0
              ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
              GPU_LOG_WARN("[VE] Failed to compile custom Cache2D IR %u: %s",
                           i, result.errorMessage.c_str());
            }
          }
          else
          {
            // IR 未提供: 返回 0
            ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
          }
        }
      }

      // ============================================
      // 编译 initialDensity (3D, 用于表面估算)
      // ============================================
      ss << "// ============================================\n";
      ss << "// InitialDensity for Surface Estimation\n";
      ss << "// ============================================\n\n";

      {
        // IR_INITIAL_DENSITY 使用其对应的噪声偏移量
        uint32_t initDensityNoiseOffset = m_veIRNoiseOffsets[IR_INITIAL_DENSITY];
        IRCompileResult initResult = compiler.compileDensityFunctionBody(*m_veIRs[IR_INITIAL_DENSITY], initDensityNoiseOffset);
        if (initResult.success)
        {
          std::string code = initResult.glslCode;
          size_t pos = code.find("float computeDensity(");
          if (pos != std::string::npos)
          {
            code.replace(pos, 21, "float computeInitialDensity(");
          }
          ss << code << "\n";
        }
        else
        {
          ss << "float computeInitialDensity(float x, float y, float z) { return 0.0; }\n\n";
        }
      }

      // 估算表面高度 (使用 initialDensity)
      // 与原版 NoiseChunk.computePreliminarySurfaceLevel 一致
      // 原版使用从高到低扫描，阈值为 0.390625
      ss << "// 原版阈值: density > 0.390625 表示地表以下\n";
      ss << "const float SURFACE_DENSITY_THRESHOLD = 0.390625;\n\n";
      ss << "// 估算表面高度 (与原版 NoiseChunk.computePreliminarySurfaceLevel 一致)\n";
      ss << "// 原版: 从 maxY 向下扫描，返回第一个 density > 0.390625 的 Y\n";
      ss << "// GPU 优化: 使用二分查找，效率更高\n";
      ss << "int estimateSurfaceY(float worldX, float worldZ) {\n";
      ss << "    // 使用二分查找找到密度从高变低的位置 (阈值 0.390625)\n";
      ss << "    int low = -64;\n";
      ss << "    int high = 320;\n";
      ss << "    \n";
      ss << "    // 快速检查边界\n";
      ss << "    float densityLow = computeInitialDensity(worldX, float(low), worldZ);\n";
      ss << "    float densityHigh = computeInitialDensity(worldX, float(high), worldZ);\n";
      ss << "    \n";
      ss << "    // 注意: 原版使用 > 0.390625，所以边界检查也要用这个阈值\n";
      ss << "    if (densityLow <= SURFACE_DENSITY_THRESHOLD) return low;   // 全部在阈值以下 (空气)\n";
      ss << "    if (densityHigh > SURFACE_DENSITY_THRESHOLD) return high;  // 全部在阈值以上 (地面)\n";
      ss << "    \n";
      ss << "    // 二分查找 (找到密度从 >0.390625 变为 <=0.390625 的位置)\n";
      ss << "    for (int i = 0; i < 10; i++) {\n";
      ss << "        int mid = (low + high) / 2;\n";
      ss << "        float density = computeInitialDensity(worldX, float(mid), worldZ);\n";
      ss << "        if (density > SURFACE_DENSITY_THRESHOLD) {\n";
      ss << "            low = mid;   // 仍在地面以下，继续向上找\n";
      ss << "        } else {\n";
      ss << "            high = mid;  // 已经到空气区域，向下找\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "    \n";
      ss << "    return low;  // 返回方块级表面 Y\n";
      ss << "}\n\n";

      // ============================================
      // 2D 噪声采样辅助函数 (5×5 网格)
      // ============================================
      ss << "// 标准 2D 噪声函数 (switch 代替函数指针)\n";
      ss << "float computeStandardNoise(uint noiseType, float x, float z) {\n";
      ss << "    switch (noiseType) {\n";
      ss << "        case NOISE_TEMPERATURE:    return computeTemperature(x, 0.0, z);\n";
      ss << "        case NOISE_HUMIDITY:       return computeHumidity(x, 0.0, z);\n";
      ss << "        case NOISE_CONTINENTALNESS:return computeContinentalness(x, 0.0, z);\n";
      ss << "        case NOISE_EROSION:        return computeErosion(x, 0.0, z);\n";
      ss << "        case NOISE_RIDGES:         return computeRidges(x, 0.0, z);\n";
      ss << "        case NOISE_SHIFT_X:        return computeShiftX(x, 0.0, z);\n";
      ss << "        case NOISE_SHIFT_Z:        return computeShiftZ(x, 0.0, z);\n";
      ss << "        case NOISE_OFFSET:         return computeOffset(x, 0.0, z);\n";
      ss << "        default: return 0.0;\n";
      ss << "    }\n";
      ss << "}\n\n";

      // 自定义 2D 噪声函数 (如果有)
      if (m_customCache2DCount > 0)
      {
        ss << "// 自定义 2D 噪声函数 (GPU 专用)\n";
        ss << "float computeCustomNoise(uint customIndex, float x, float z) {\n";
        ss << "    switch (customIndex) {\n";
        for (uint32_t i = 0; i < m_customCache2DCount; ++i)
        {
          ss << "        case " << i << "u: return computeCustomNoise" << i << "(x, 0.0, z);\n";
        }
        ss << "        default: return 0.0;\n";
        ss << "    }\n";
        ss << "}\n\n";
      }

      // Main 函数 - Region 模式：处理 3×3 = 9 Chunks
      ss << "void main() {\n";
      ss << "    uint regionIdx = gl_GlobalInvocationID.x;\n";
      ss << "    \n";
      ss << "    RegionParams p = uParams.params[regionIdx];\n";
      ss << "    int regionX = p.regionX;\n";
      ss << "    int regionZ = p.regionZ;\n";
      ss << "    int regionSlot = p.regionSlot;\n";
      ss << "    \n";
      ss << "    // Region 基准坐标 (Chunk 坐标)\n";
      ss << "    int baseChunkX = regionX * REGION_SIZE;  // 左下角 Chunk\n";
      ss << "    int baseChunkZ = regionZ * REGION_SIZE;\n";
      ss << "    \n";
      ss << "    // Region Pool 基准偏移\n";
      ss << "    bool usePoolDirect = (regionSlot >= 0);\n";
      ss << "    uint poolBase = uint(regionSlot) * REGION_SLOT_FLOATS;\n";
      ss << "    uint surfaceHeightsBase = poolBase + CACHE2D_FLOATS_PER_REGION;  // 表面高度区域\n";
      ss << "    \n";
      ss << "    // 计算 5×5 网格的采样点偏移: 0, 4, 8, 12, 15 (覆盖 0-15 范围)\n";
      ss << "    const int offsets[5] = int[5](0, 4, 8, 12, 15);\n";
      ss << "    \n";
      ss << "    // === 处理 Region 内的 9 个 Chunks ===\n";
      ss << "    for (int localZ = 0; localZ < REGION_SIZE; localZ++) {\n";
      ss << "        for (int localX = 0; localX < REGION_SIZE; localX++) {\n";
      ss << "            uint chunkLocalIdx = uint(localZ * REGION_SIZE + localX);  // 0-8\n";
      ss << "            \n";
      ss << "            // Chunk 世界坐标 (方块)\n";
      ss << "            int chunkX = baseChunkX + localX;\n";
      ss << "            int chunkZ = baseChunkZ + localZ;\n";
      ss << "            int chunkWorldX = chunkX * 16;\n";
      ss << "            int chunkWorldZ = chunkZ * 16;\n";
      ss << "            \n";
      ss << "            // 估算表面高度 (使用 Chunk 中心点)\n";
      ss << "            float centerX = float(chunkWorldX + 8);\n";
      ss << "            float centerZ = float(chunkWorldZ + 8);\n";
      ss << "            int surfaceY = estimateSurfaceY(centerX, centerZ);\n";
      ss << "            \n";
      ss << "            // 临时存储用于 Deep Dark 判断\n";
      ss << "            float erosion = 0.0;\n";
      ss << "            float depth = 0.0;\n";
      ss << "            \n";
      ss << "            // Cache2D 在 Region Pool 中的偏移\n";
      ss << "            uint chunkCache2dBase = poolBase + chunkLocalIdx * CACHE2D_FLOATS_PER_CHUNK;\n";
      ss << "            \n";
      ss << "            // === 计算 8 个标准 2D 噪声 ===\n";
      ss << "            for (uint noiseType = 0u; noiseType < CACHE2D_NUM_STANDARD_NOISES; noiseType++) {\n";
      ss << "                for (uint pz = 0u; pz < CACHE2D_POINTS_X; pz++) {\n";
      ss << "                    for (uint px = 0u; px < CACHE2D_POINTS_X; px++) {\n";
      ss << "                        float worldX = float(chunkWorldX + offsets[px]);\n";
      ss << "                        float worldZ = float(chunkWorldZ + offsets[pz]);\n";
      ss << "                        float value = computeStandardNoise(noiseType, worldX, worldZ);\n";
      ss << "                        \n";
      ss << "                        uint noiseIdx = noiseType * CACHE2D_POINTS_2D + pz * CACHE2D_POINTS_X + px;\n";
      ss << "                        \n";
      ss << "                        // 写入 CPU readback buffer (标准噪声)\n";
      ss << "                        uOutput.results[regionIdx].chunks[chunkLocalIdx].cache2dGrid[noiseIdx] = value;\n";
      ss << "                        \n";
      ss << "                        // 写入 Region Pool (如果有 slot)\n";
      ss << "                        if (usePoolDirect) {\n";
      ss << "                            uRegionPool.data[chunkCache2dBase + noiseIdx] = value;\n";
      ss << "                        }\n";
      ss << "                        \n";
      ss << "                        // 记录中心点 (2,2) 的 erosion 和 depth\n";
      ss << "                        if (px == 2u && pz == 2u) {\n";
      ss << "                            if (noiseType == NOISE_EROSION) erosion = value;\n";
      ss << "                            if (noiseType == NOISE_OFFSET) depth = value;\n";
      ss << "                        }\n";
      ss << "                    }\n";
      ss << "                }\n";
      ss << "            }\n";

      // 自定义噪声计算 (仅写入 GPU Pool)
      if (m_customCache2DCount > 0)
      {
        ss << "            \n";
        ss << "            // === 自定义 2D 噪声 (仅 GPU Pool) ===\n";
        ss << "            if (usePoolDirect) {\n";
        ss << "                for (uint customIdx = 0u; customIdx < CACHE2D_NUM_CUSTOM_NOISES; customIdx++) {\n";
        ss << "                    uint noiseType = CACHE2D_NUM_STANDARD_NOISES + customIdx;\n";
        ss << "                    for (uint pz = 0u; pz < CACHE2D_POINTS_X; pz++) {\n";
        ss << "                        for (uint px = 0u; px < CACHE2D_POINTS_X; px++) {\n";
        ss << "                            float worldX = float(chunkWorldX + offsets[px]);\n";
        ss << "                            float worldZ = float(chunkWorldZ + offsets[pz]);\n";
        ss << "                            float value = computeCustomNoise(customIdx, worldX, worldZ);\n";
        ss << "                            \n";
        ss << "                            uint noiseIdx = noiseType * CACHE2D_POINTS_2D + pz * CACHE2D_POINTS_X + px;\n";
        ss << "                            uRegionPool.data[chunkCache2dBase + noiseIdx] = value;\n";
        ss << "                        }\n";
        ss << "                    }\n";
        ss << "                }\n";
        ss << "            }\n";
      }

      ss << "            \n";
      ss << "            // === 计算 4×4 表面高度并写入 Region Pool ===\n";
      ss << "            if (usePoolDirect) {\n";
      ss << "                uint chunkSurfaceBase = surfaceHeightsBase + chunkLocalIdx * SURFACE_HEIGHTS_PER_CHUNK / 2u;\n";
      ss << "                for (uint sz = 0u; sz < 4u; sz++) {\n";
      ss << "                    for (uint sx = 0u; sx < 4u; sx++) {\n";
      ss << "                        uint surfIdx = sz * 4u + sx;\n";
      ss << "                        float sampleX = float(chunkWorldX + int(sx) * 4 + 2);\n";
      ss << "                        float sampleZ = float(chunkWorldZ + int(sz) * 4 + 2);\n";
      ss << "                        int height = estimateSurfaceY(sampleX, sampleZ);\n";
      ss << "                        \n";
      ss << "                        // 打包两个 int16 到一个 float (使用 bitcast)\n";
      ss << "                        uint packedIdx = surfIdx / 2u;\n";
      ss << "                        uint halfIdx = surfIdx & 1u;\n";
      ss << "                        uint packed = floatBitsToUint(uRegionPool.data[chunkSurfaceBase + packedIdx]);\n";
      ss << "                        uint h16 = uint(clamp(height, -32768, 32767) + 32768);\n";
      ss << "                        if (halfIdx == 0u) {\n";
      ss << "                            packed = (packed & 0xFFFF0000u) | h16;\n";
      ss << "                        } else {\n";
      ss << "                            packed = (packed & 0x0000FFFFu) | (h16 << 16u);\n";
      ss << "                        }\n";
      ss << "                        uRegionPool.data[chunkSurfaceBase + packedIdx] = uintBitsToFloat(packed);\n";
      ss << "                    }\n";
      ss << "                }\n";
      ss << "            }\n";
      ss << "            \n";
      ss << "            // 判断 Deep Dark\n";
      ss << "            bool isDeepDark = (erosion < -0.225 && depth > 0.9);\n";
      ss << "            \n";
      ss << "            // 构建标志位\n";
      ss << "            uint flags = VE_FLAG_VALID;\n";
      ss << "            if (isDeepDark) flags |= VE_FLAG_DEEP_DARK;\n";
      ss << "            if (surfaceY > -64 && surfaceY < 320) flags |= VE_FLAG_HAS_SURFACE;\n";
      ss << "            \n";
      ss << "            // 写入 Chunk 结果头部\n";
      ss << "            uOutput.results[regionIdx].chunks[chunkLocalIdx].surfaceY = surfaceY;\n";
      ss << "            uOutput.results[regionIdx].chunks[chunkLocalIdx].surfaceSectionY = surfaceY / 16;\n";
      ss << "            uOutput.results[regionIdx].chunks[chunkLocalIdx].flags = flags;\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "}\n";

      return ss.str();
    }

    // ============================================================================
    // Shader 编译
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::compileClassifyShader()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      std::string glslCode = generateClassifyShader();

      // [DEBUG] 導出生成的 shader 代碼到文件
#ifdef DEBUG_DUMP_VE_SHADER
      {
        std::ofstream dumpFile("ve_classify_shader.glsl");
        if (dumpFile.is_open())
        {
          dumpFile << glslCode;
          dumpFile.close();
          GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Dumped VE shader to ve_classify_shader.glsl (%zu bytes)",
                       glslCode.size());
        }
      }
#endif

      // 编译 GLSL -> SPIR-V
      ShaderCompiler compiler;
      ShaderCompileResult compileResult = compiler.compile(glslCode, ShaderType::Compute);
      if (!compileResult.success)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 编译 Classify Shader 失败: %s",
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 创建 Shader Module
      VkShaderModule shaderModule;
      GpuResult result = compiler.createShaderModule(compileResult.spirvCode, &shaderModule);
      if (result != GpuResult::Success)
      {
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
      pipelineInfo.layout = m_classifyPipelineLayout;

      VkResult vkResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1,
                                                   &pipelineInfo, nullptr, &m_classifyPipeline);

      compiler.destroyShaderModule(shaderModule);

      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] 创建 Classify Pipeline 失败");
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] Classify Pipeline 创建成功");
      return GpuResult::Success;
    }

    // ============================================================================
    // 执行
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::execute(
        const VerticalExistenceRequest *requests,
        size_t count)
    {
      if (!m_initialized || count == 0)
      {
        return GpuResult::Success;
      }

      if (count > static_cast<size_t>(m_config.maxBatchSize))
      {
        GPU_LOG_WARN("[VerticalExistenceGpuExecutor] 批量大小 %zu 超过最大值 %d，截断",
                     count, m_config.maxBatchSize);
        count = m_config.maxBatchSize;
      }

      return executeClassify(requests, count);
    }

    GpuResult VerticalExistenceGpuExecutor::executeClassify(
        const VerticalExistenceRequest *requests,
        size_t count)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      VmaAllocator allocator = core.getVmaAllocator();

      // 等待上一次执行完成
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
      vkResetFences(device, 1, &m_fence);

      // 更新 Params Buffer (Region 模式)
      void *mappedParams = nullptr;
      vmaMapMemory(allocator, m_paramsAlloc, &mappedParams);

      VerticalScanParamsUBO *paramsArray = static_cast<VerticalScanParamsUBO *>(mappedParams);
      for (size_t i = 0; i < count; i++)
      {
        paramsArray[i].regionX = requests[i].regionX;
        paramsArray[i].regionZ = requests[i].regionZ;
        paramsArray[i].regionSlot = requests[i].regionSlot;
        paramsArray[i].minWorldY = m_config.minWorldY;
        paramsArray[i].maxWorldY = m_config.maxWorldY;
        paramsArray[i].seaLevel = m_config.seaLevel;
      }

      vmaUnmapMemory(allocator, m_paramsAlloc);
      vmaFlushAllocation(allocator, m_paramsAlloc, 0, VK_WHOLE_SIZE);

      // 录制命令
      vkResetCommandBuffer(m_commandBuffer, 0);

      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

      vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_classifyPipeline);

      VkDescriptorSet sets[2] = {m_classifyDescSet, m_noiseDescSet};
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_classifyPipelineLayout, 0, 2, sets, 0, nullptr);

      // 一次 Dispatch 处理所有 Chunks (每个 workgroup 处理一个 chunk)
      vkCmdDispatch(m_commandBuffer, static_cast<uint32_t>(count), 1, 1);

      vkEndCommandBuffer(m_commandBuffer);

      // 提交
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);

      // 等待完成并读回结果
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      return readbackResults(requests, count);
    }

    GpuResult VerticalExistenceGpuExecutor::readbackResults(
        const VerticalExistenceRequest *requests,
        size_t count)
    {
      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // 读取输出 Buffer
      void *mappedOutput = nullptr;
      vmaMapMemory(allocator, m_classifyOutputAlloc, &mappedOutput);

      // Region 模式: 每 Region 包含 9 个 Chunk 结果
      // 每 Chunk 816 bytes (16 header + 800 cache2dGrid)
      constexpr size_t BYTES_PER_CHUNK = 816;
      constexpr size_t BYTES_PER_REGION = BYTES_PER_CHUNK * VE_CHUNKS_PER_REGION; // 816 × 9 = 7344
      const uint8_t *outputData = static_cast<const uint8_t *>(mappedOutput);

      for (size_t regionIdx = 0; regionIdx < count; regionIdx++)
      {
        const VerticalExistenceRequest &req = requests[regionIdx];
        const uint8_t *regionBase = outputData + regionIdx * BYTES_PER_REGION;

        // 遍历 Region 内的 9 个 Chunks
        for (uint32_t localIdx = 0; localIdx < VE_CHUNKS_PER_REGION; localIdx++)
        {
          VerticalExistenceData *dst = req.outputs[localIdx];
          if (!dst)
            continue;

          // GPU 输出布局 (每 Chunk 816 bytes):
          // offset 0: int32_t surfaceY
          // offset 4: int32_t surfaceSectionY
          // offset 8: uint32_t flags
          // offset 12: uint32_t _pad0
          // offset 16: float cache2dGrid[200] (8 噪声 × 25 采样点)
          const uint8_t *src = regionBase + localIdx * BYTES_PER_CHUNK;

          int32_t surfaceY = *reinterpret_cast<const int32_t *>(src + 0);
          int32_t surfaceSectionY = *reinterpret_cast<const int32_t *>(src + 4);
          uint32_t flags = *reinterpret_cast<const uint32_t *>(src + 8);
          const float *cache2dGridData = reinterpret_cast<const float *>(src + 16);

          // 存储到 LightweightVEResult (8 bytes)
          dst->lightweightResult.surfaceY = static_cast<int16_t>(surfaceY);
          dst->lightweightResult.surfaceSectionY = static_cast<int8_t>(surfaceSectionY);
          dst->lightweightResult.cache2dSlot = -1; // 稀后由调用者设置
          dst->lightweightResult.flags = static_cast<uint8_t>(flags);

          // 只复制 8 个标准噪声 (GPU 只计算这些)
          // Large Biomes 噪声 (8-11) 不由 VE 计算，保持为 0
          constexpr size_t STANDARD_NOISE_COUNT = 8;
          constexpr size_t POINTS_2D = 25;
          std::memcpy(dst->cache2dGrid.data, cache2dGridData, STANDARD_NOISE_COUNT * POINTS_2D * sizeof(float));

          dst->computed = true;
        }
      }

      vmaUnmapMemory(allocator, m_classifyOutputAlloc);

      return GpuResult::Success;
    }

    // =============================================================================
    // 旧接口 - recordCommands (已废弃, 使用 executeClassify 代替)
    // =============================================================================
    // 注: 此方法使用旧的单 Chunk 模式 UBO 结构，与当前 Region 模式不兼容
    // 保留声明用于编译兼容性，但实现已禁用

    GpuResult VerticalExistenceGpuExecutor::recordCommands(
        VkCommandBuffer /*commandBuffer*/,
        VkBuffer /*outputBuffer*/,
        VkDeviceSize /*outputOffset*/,
        VkBuffer /*completionBuffer*/,
        VkDeviceSize /*completionOffset*/,
        const int32_t * /*chunkCoords*/,
        const int32_t * /*cache2dSlots*/,
        size_t /*chunkCount*/
    )
    {
      GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] recordCommands is deprecated, use executeClassify instead");
      return GpuResult::ErrorUnknown;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN