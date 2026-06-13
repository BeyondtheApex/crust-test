/**
 * @file VerticalExistenceGpuExecutor.cpp
 * @brief GPU 垂直存在性扫描执行器实现
 *
 * 使用真实的 DensityFunction IR 进行 Aquifer 分类：
 * - erosion - Deep Dark 初步筛选 (depth 是 3D 的，需要 Section 生成时判断)
 * - lavaNoise - Lava 区域判断
 * - floodedness - 干燥区域判断
 * - preliminarySurfaceLevel - 精确表面高度计算 (包含 FindTopSurface)
 */

#include "gpu/VerticalExistenceGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "gpu/gpu_data_layout.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "generator/density_ir.h"
#include <sstream>
#include <fstream>

// (调試用) — VE shader 导出现在由 ShaderBuilder::dumpGlsl 控制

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

    void VerticalExistenceGpuExecutor::setCacheAnalysis(
        const Cache2DAnalysisResult *analysis,
        const IRSet &irSet)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[VE] Cannot set cache analysis after initialization");
        return;
      }

      m_cache2dAnalysis = analysis;
      m_irSet = irSet; // 复制 IR 集合

      if (analysis)
      {
        uint32_t customCount = static_cast<uint32_t>(analysis->customEntries.size());
        GPU_LOG_INFO("[VE] Cache analysis set: %u custom Cache2D entries", customCount);
      }
      else
      {
        GPU_LOG_INFO("[VE] Cache analysis set to nullptr (no custom Cache2D)");
      }
    }

    uint32_t VerticalExistenceGpuExecutor::getCustomCache2DCount() const
    {
      return m_cache2dAnalysis ? static_cast<uint32_t>(m_cache2dAnalysis->customEntries.size()) : 0;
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
      GPU_LOG_INFO("  Other IRs: preliminarySurfaceLevel=%zu nodes",
                   m_veIRs[IR_PRELIMINARY_SURFACE_LEVEL]->nodes.size());

      GpuResult result;

      // 1. 创建合并 IR (需要在 Shader 编译之前)
      // 必须先调用 setCacheAnalysis() 设置分析结果
      if (!m_cache2dAnalysis)
      {
        GPU_LOG_ERROR("[VE] setCacheAnalysis() must be called before initialize()");
        return GpuResult::ErrorInvalidParameter;
      }

      // 从 IRSet 创建合并 IR
      m_mergedNoiseIR = createMergedNoiseIRFromAnalysis();

      // 复制噪声偏移量
      for (int i = 0; i < IR_COUNT && i < static_cast<int>(IRType::COUNT); ++i)
      {
        m_veIRNoiseOffsets[i] = m_cache2dAnalysis->irNoiseOffsets[i];
      }
      GPU_LOG_INFO("[VE] Using noise offsets from IRCacheAnalyzer");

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
      // Region 输出: 9 × (16 bytes header + 448 bytes Cache2D) = 9 × 464 = 4176 bytes per Region
      // ChunkResult 结构: int(4) + int(4) + uint(4) + uint(4) + float[112](448) = 464
      // Cache2D: 7 标准噪声 × 16 采样点 (4×4 网格, 间隔 4 blocks)
      constexpr VkDeviceSize OUTPUT_SIZE_PER_CHUNK = 464;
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
    // 合并多个 IR 的噪声数据 (使用 IRCacheAnalyzer 的分析结果)
    // ============================================================================

    std::unique_ptr<DensityIR> VerticalExistenceGpuExecutor::createMergedNoiseIRFromAnalysis()
    {
      auto mergedIR = std::make_unique<DensityIR>();

      // 从 m_irSet 合并所有 IR 的噪声数据
      // 顺序与 IRCacheAnalyzer::analyze() 计算偏移量时一致
      for (int i = 0; i < static_cast<int>(IRType::COUNT); ++i)
      {
        const DensityIR *ir = m_irSet.get(static_cast<IRType>(i));
        if (!ir)
          continue;

        // 合并 NormalNoiseData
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
      }

      GPU_LOG_INFO("[VE] MergedNoiseIR from analysis: "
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

      // 验证所有 Buffer 都已正确创建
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
      // 額外預留 MAX_FRAMES_IN_FLIGHT (3) 個 per-frame classify descriptor set
      // 每個 per-frame set 需要 3 SSBO (params + output + cache2dPool)
      constexpr uint32_t MAX_EXTRA_FRAME_SETS = 5; // 預留足夠的 per-frame sets
      VkDescriptorPoolSize poolSizes[1] = {};
      poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      poolSizes[0].descriptorCount = 8 + MAX_EXTRA_FRAME_SETS * 3; // 基礎 8 + per-frame 各 3

      VkDescriptorPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; // 允許個別釋放 per-frame sets
      poolInfo.maxSets = 2 + MAX_EXTRA_FRAME_SETS;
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
    // 生成的 IR 源码准备 (动态注入)
    // ============================================================================

    /**
     * 编译所有动态 IR 函数为 GLSL 源码，供 ShaderBuilder 注册为虚拟源文件。
     *
     * 从 generateClassifyShader() 提取的纯 CPU 编译逻辑，
     * 不再拼接静态 GLSL 模板字符。
     */
    static void prepareGeneratedSources(
        const generator::DensityIR *const veIRs[VerticalExistenceGpuExecutor::IR_COUNT],
        const uint32_t veIRNoiseOffsets[VerticalExistenceGpuExecutor::IR_COUNT],
        const Cache2DAnalysisResult *cache2dAnalysis,
        const IRSet &irSet,
        uint32_t customCache2DCount,
        std::string &outStandardNoises,
        std::string &outCustomNoises,
        std::string &outSurfaceLevel,
        std::string &outCustomConstants,
        std::string &outCustomDispatch)
    {
      DensityIRCompiler compiler;

      // 2D 噪声函数名称映射 (7 个标准 2D 噪声)
      static const char *noise2DFuncNames[VerticalExistenceGpuExecutor::IR_2D_COUNT] = {
          "computeTemperature",     // 0 = TEMPERATURE
          "computeHumidity",        // 1 = HUMIDITY
          "computeContinentalness", // 2 = CONTINENTALNESS
          "computeErosion",         // 3 = EROSION
          "computeRidges",          // 4 = RIDGES
          "computeShiftX",          // 5 = SHIFT_X
          "computeShiftZ"           // 6 = SHIFT_Z
      };

      // ============================================
      // 编译 7 个标准 2D 噪声函数
      // ============================================
      {
        std::stringstream ss;
        ss << "// ============================================\n";
        ss << "// Compiled 2D Noise Functions for Cache2DGrid\n";
        ss << "// ============================================\n\n";

        for (int i = 0; i < VerticalExistenceGpuExecutor::IR_2D_COUNT; ++i)
        {
          if (veIRs[i])
          {
            uint32_t noiseOffset = veIRNoiseOffsets[i];
            IRCompileResult result = compiler.compileDensityFunctionBody(*veIRs[i], noiseOffset);
            if (result.success)
            {
              std::string code = result.glslCode;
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
              ss << "float " << noise2DFuncNames[i] << "(float x, float y, float z) { return 0.0; }\n\n";
            }
          }
          else
          {
            ss << "float " << noise2DFuncNames[i] << "(float x, float y, float z) { return 0.0; }\n\n";
          }
        }
        outStandardNoises = ss.str();
      }

      // ============================================
      // 编译自定义 Cache2D 噪声函数 (从全局分析结果)
      // ============================================
      if (customCache2DCount > 0 && cache2dAnalysis)
      {
        std::stringstream ss;
        ss << "// ============================================\n";
        ss << "// Custom Cache2D Noise Functions (GPU Only)\n";
        ss << "// From IRCacheAnalyzer global analysis\n";
        ss << "// ============================================\n\n";

        for (uint32_t i = 0; i < customCache2DCount; ++i)
        {
          const auto &entry = cache2dAnalysis->customEntries[i];
          std::string funcName = "computeCustomNoise" + std::to_string(i);

          const auto *sourceIR = irSet.get(entry.sourceIR);
          if (!sourceIR)
          {
            GPU_LOG_WARN("[VE] Missing IR for custom Cache2D slot %u (IRType=%d)",
                         entry.slotIndex, static_cast<int>(entry.sourceIR));
            ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
            continue;
          }

          uint32_t noiseOffset = cache2dAnalysis->getNoiseOffset(entry.sourceIR);
          IRCompileResult result = compiler.compileDensityFunctionBodyFromSubtree(
              *sourceIR, entry.sourceChildIndex, noiseOffset);

          if (result.success)
          {
            std::string code = result.glslCode;
            std::string newFuncDef = "float " + funcName + "(";
            size_t pos = code.find("float computeDensity(");
            if (pos != std::string::npos)
            {
              code.replace(pos, 21, newFuncDef);
            }
            ss << "// Slot " << entry.slotIndex << ": from IR " << static_cast<int>(entry.sourceIR)
               << ", node " << entry.sourceNodeIndex << ", child " << entry.sourceChildIndex << "\n";
            ss << code << "\n";
          }
          else
          {
            ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
            GPU_LOG_WARN("[VE] Failed to compile custom Cache2D subtree %u: %s",
                         entry.slotIndex, result.errorMessage.c_str());
          }
        }
        outCustomNoises = ss.str();
      }

      // ============================================
      // 编译 preliminarySurfaceLevel (2D, 包含 FindTopSurface)
      // ============================================
      {
        std::stringstream ss;
        ss << "// ============================================\n";
        ss << "// PreliminarySurfaceLevel (直接计算表面高度)\n";
        ss << "// 替代旧的二分查找方法，使用 FindTopSurface IR 节点\n";
        ss << "// ============================================\n\n";

        uint32_t surfaceLevelNoiseOffset =
            veIRNoiseOffsets[VerticalExistenceGpuExecutor::IR_PRELIMINARY_SURFACE_LEVEL];
        IRCompileResult surfaceResult = compiler.compileDensityFunctionBody(
            *veIRs[VerticalExistenceGpuExecutor::IR_PRELIMINARY_SURFACE_LEVEL], surfaceLevelNoiseOffset);
        if (surfaceResult.success)
        {
          std::string code = surfaceResult.glslCode;
          size_t pos = code.find("float computeDensity(");
          if (pos != std::string::npos)
          {
            code.replace(pos, 21, "float computePreliminarySurfaceLevel(");
          }
          ss << code << "\n";
        }
        else
        {
          GPU_LOG_ERROR("[VE] Failed to compile preliminarySurfaceLevel IR: %s",
                        surfaceResult.errorMessage.c_str());
          ss << "float computePreliminarySurfaceLevel(float x, float y, float z) { return 0.0; }\n\n";
        }
        outSurfaceLevel = ss.str();
      }

      // ============================================
      // 生成自定义噪声常量 + dispatch 开关
      // ============================================
      if (customCache2DCount > 0)
      {
        {
          std::stringstream ss;
          for (uint32_t i = 0; i < customCache2DCount; ++i)
          {
            ss << "const uint NOISE_CUSTOM_" << i << " = " << (11 + i) << "u;\n";
          }
          outCustomConstants = ss.str();
        }
        {
          std::stringstream ss;
          ss << "// 自定义 2D 噪声函数 (GPU 专用)\n";
          ss << "float computeCustomNoise(uint customIndex, float x, float z) {\n";
          ss << "    switch (customIndex) {\n";
          for (uint32_t i = 0; i < customCache2DCount; ++i)
          {
            ss << "        case " << i << "u: return computeCustomNoise" << i << "(x, 0.0, z);\n";
          }
          ss << "        default: return 0.0;\n";
          ss << "    }\n";
          ss << "}\n";
          outCustomDispatch = ss.str();
        }
      }
    }

    // ============================================================================
    // Shader 代码生成 (旧版 - 将由 ShaderBuilder 替代)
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

      // 获取自定义 Cache2D 数量 (从全局分析结果)
      uint32_t customCache2DCount = getCustomCache2DCount();

      ss << "#version 450\n";
      ss << "\n";
      ss << "// ========================================\n";
      ss << "// Region VE Shader (並行模式)\n";
      ss << "// 每个 workgroup 处理一个 Region (4×4 = 16 Chunks)\n";
      ss << "// 256 线程并行: 每线程处理 1 个 Cache2D 采样点\n";
      ss << "// gl_WorkGroupID.x = region index\n";
      ss << "// gl_LocalInvocationID.x = thread ID (0-255)\n";
      ss << "// 支持 7 标准噪声 + " << customCache2DCount << " 自定义噪声\n";
      ss << "// ========================================\n";
      ss << "\n";
      ss << "layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;\n";
      ss << "\n";

      // Region 常量
      ss << "// Region 常量\n";
      ss << "const int REGION_SIZE = 4;  // 4×4 Chunks\n";
      ss << "const uint CHUNKS_PER_REGION = 16u;\n";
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
      // 使用 11 个内置噪声 (7 标准 + 4 Large Biomes) + 自定义噪声
      // 4×4 = 16 采样点/Chunk (对应 block 0, 4, 8, 12)
      constexpr uint32_t BUILTIN_NOISE_COUNT = 11; // REGION_CACHE2D_BUILTIN_NOISE_COUNT
      constexpr uint32_t POINTS_PER_CHUNK = 16;    // 4×4 采样点
      uint32_t totalNoiseCount = BUILTIN_NOISE_COUNT + customCache2DCount;
      uint32_t cache2dFloatsPerChunk = totalNoiseCount * POINTS_PER_CHUNK;                    // (11+N) × 16 per Chunk
      uint32_t cache2dFloatsPerRegion = cache2dFloatsPerChunk * VE_CHUNKS_PER_REGION;         // × 16 Chunks
      uint32_t surfaceHeightsPerRegion = VE_SURFACE_HEIGHTS_PER_CHUNK * VE_CHUNKS_PER_REGION; // 16 × 16 = 256

      ss << "// Cache2D 常量 (与 GpuRegionCache2DPool 布局匹配)\n";
      ss << "const uint CACHE2D_POINTS_X = 4u;\n";
      ss << "const uint CACHE2D_POINTS_Z = 4u;\n";
      ss << "const uint CACHE2D_POINTS_2D = 16u;\n";
      ss << "const uint CACHE2D_NUM_STANDARD_NOISES = 7u;  // 标准噪声数量 (回读到 CPU, 索引 0-6)\n";
      ss << "const uint CACHE2D_NUM_LARGE_NOISES = 4u;     // Large Biomes 噪声数量 (索引 7-10, 当前不计算但保留空间)\n";
      ss << "const uint CACHE2D_NUM_BUILTIN_NOISES = 11u;  // 内置噪声总数 (7 + 4)\n";
      ss << "const uint CACHE2D_NUM_CUSTOM_NOISES = " << customCache2DCount << "u;  // 自定义噪声数量 (索引 11+)\n";
      ss << "const uint CACHE2D_NUM_TOTAL_NOISES = " << totalNoiseCount << "u;  // 总噪声数量 (11+N)\n";
      ss << "const uint CACHE2D_FLOATS_PER_CHUNK = " << cache2dFloatsPerChunk << "u;\n";
      ss << "const uint CACHE2D_FLOATS_PER_REGION = " << cache2dFloatsPerRegion << "u;\n";
      ss << "const uint SURFACE_HEIGHTS_PER_REGION = " << surfaceHeightsPerRegion << "u;\n";
      ss << "const uint CACHE2D_CELL_WIDTH = 4u;\n";
      ss << "\n";
      ss << "// 噪声类型索引 (标准 7 个 2D 噪声)\n";
      ss << "const uint NOISE_TEMPERATURE = 0u;\n";
      ss << "const uint NOISE_HUMIDITY = 1u;\n";
      ss << "const uint NOISE_CONTINENTALNESS = 2u;\n";
      ss << "const uint NOISE_EROSION = 3u;\n";
      ss << "const uint NOISE_RIDGES = 4u;\n";
      ss << "const uint NOISE_SHIFT_X = 5u;\n";
      ss << "const uint NOISE_SHIFT_Z = 6u;\n";
      ss << "// Large Biomes 索引 (7-10, 预留空间但当前不计算)\n";
      ss << "const uint NOISE_TEMPERATURE_LARGE = 7u;\n";
      ss << "const uint NOISE_HUMIDITY_LARGE = 8u;\n";
      ss << "const uint NOISE_CONTINENTALNESS_LARGE = 9u;\n";
      ss << "const uint NOISE_EROSION_LARGE = 10u;\n";

      // 自定义噪声索引常量 (从 12 开始)
      for (uint32_t i = 0; i < customCache2DCount; ++i)
      {
        ss << "const uint NOISE_CUSTOM_" << i << " = " << (BUILTIN_NOISE_COUNT + i) << "u;\n";
      }
      ss << "\n";

      // Region 输出结构 - 16 Chunks 的结果
      ss << "// 每 Chunk 结果 (16 bytes header + 200 floats = 816 bytes)\n";
      ss << "struct ChunkResult {\n";
      ss << "    int surfaceY;           // 精确表面 Y (方块粒度)\n";
      ss << "    int surfaceSectionY;    // 表面 Section Y\n";
      ss << "    uint flags;             // 标志位\n";
      ss << "    uint _pad0;             // 填充到 16 bytes\n";
      ss << "    float cache2dGrid[112]; // 7 标准噪声 × 16 采样点 (回读到 CPU)\n";
      ss << "};\n";
      ss << "\n";
      ss << "// Region 结果 (16 × ChunkResult)\n";
      ss << "struct RegionResult {\n";
      ss << "    ChunkResult chunks[16];  // localZ * REGION_SIZE + localX 布局\n";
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
      // 布局: [Cache2D: 16 Chunks × (11+N) noises × 16 points] + [SurfaceHeights: 16 × 16 int16] + [SkipSamplingY: 16 int32]
      constexpr uint32_t skipSamplingYFloats = 16;                                                                  // 16 Chunks × 1 int32 = 16 floats
      uint32_t regionSlotFloats = cache2dFloatsPerRegion + (surfaceHeightsPerRegion + 1) / 2 + skipSamplingYFloats; // int16 打包 + skipSamplingY
      ss << "// Region Pool 布局 (与 GpuRegionCache2DPool 匹配):\n";
      ss << "//   [0, " << cache2dFloatsPerRegion << "): Cache2D (16 × " << totalNoiseCount << " × 16 floats)\n";
      ss << "//   [" << cache2dFloatsPerRegion << ", " << (cache2dFloatsPerRegion + (surfaceHeightsPerRegion + 1) / 2) << "): Surface Heights (256 int16 打包为 128 floats)\n";
      ss << "//   [" << (cache2dFloatsPerRegion + (surfaceHeightsPerRegion + 1) / 2) << ", " << regionSlotFloats << "): SkipSamplingY (16 int32 = 16 floats)\n";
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

      // BlendedNoise SSBO - 与 ir_compiler 保持一致的结构
      // 注意：即使 blendedNoiseData 为空，也需要完整定义结构以匹配 blended.glsl 中的代码
      ss << "struct BlendedNoiseOctave {\n";
      ss << "    int perm[512];\n";
      ss << "    float xo, yo, zo;\n";
      ss << "    float amplitude;\n";
      ss << "};\n\n";
      ss << "struct BlendedNoiseHeader {\n";
      ss << "    float xzMultiplier;\n";
      ss << "    float yMultiplier;\n";
      ss << "    float xzFactor;\n";
      ss << "    float yFactor;\n";
      ss << "    float smearScaleMultiplier;\n";
      ss << "    float maxValue;\n";
      ss << "    uint minLimitOctaves;\n";
      ss << "    uint maxLimitOctaves;\n";
      ss << "    uint mainOctaves;\n";
      ss << "    uint pad[3];\n";
      ss << "};\n\n";
      ss << "layout(set = 1, binding = 2) buffer BlendedNoiseData {\n";
      ss << "    BlendedNoiseHeader header;\n";
      ss << "    BlendedNoiseOctave octaves[];\n";
      ss << "} uBlendedNoise;\n\n";

      // EndIsland SSBO
      if (!primaryIR->endIslandData.empty())
      {
        ss << "struct EndIslandNoiseData {\n";
        ss << "    int perm[256];\n";
        ss << "    float xo, yo, zo;\n";
        ss << "    float _pad;\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 3) buffer EndIslandData {\n";
        ss << "    uint endIslandCount;\n";
        ss << "    uint dataOffset;\n";
        ss << "    uint reserved[2];\n";
        ss << "    EndIslandNoiseData islands[];\n";
        ss << "} uEndIsland;\n\n";
      }
      else
      {
        ss << "layout(set = 1, binding = 3) buffer EndIslandData {\n";
        ss << "    uint dummy;\n";
        ss << "} uEndIsland;\n\n";
      }

      // PerlinSimplex SSBO
      if (!primaryIR->perlinSimplexData.empty())
      {
        ss << "struct SimplexOctave {\n";
        ss << "    int perm[256];\n";
        ss << "    float xo, yo;\n";
        ss << "    float _pad[2];\n";
        ss << "};\n\n";
        ss << "struct PerlinSimplexHeader {\n";
        ss << "    float highestFreqInputFactor;\n";
        ss << "    float highestFreqValueFactor;\n";
        ss << "    uint octaveCount;\n";
        ss << "    uint octaveValidMask;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[3];\n";
        ss << "};\n\n";
        ss << "layout(set = 1, binding = 4) buffer PerlinSimplexData {\n";
        ss << "    uint instanceCount;\n";
        ss << "    uint totalOctaveCount;\n";
        ss << "    uint headerArrayOffset;\n";
        ss << "    uint octaveArrayOffset;\n";
        ss << "    uint _pad[4];\n";
        ss << "    uint rawData[];\n";
        ss << "} uPerlinSimplex;\n\n";
      }
      else
      {
        ss << "layout(set = 1, binding = 4) buffer PerlinSimplexData {\n";
        ss << "    uint dummy;\n";
        ss << "} uPerlinSimplex;\n\n";
      }

      // 添加噪声数据访问函数 (getOctaveData, getOctavePerm, etc.)
      ss << "#include \"worldgen/common/noise/access.glsl\"\n";
      ss << "\n";

      // 添加噪声库函数
      ss << "#include \"worldgen/common/noise/normal.glsl\"\n";
      ss << "\n";

      // 如果有 BlendedNoise 数据
      if (!primaryIR->blendedNoiseData.empty())
      {
        ss << "#include \"worldgen/common/noise/blended.glsl\"\n";
        ss << "\n";
      }

      // 如果有 EndIsland 数据 (末地维度)
      if (!primaryIR->endIslandData.empty())
      {
        ss << "#include \"worldgen/common/noise/end_island.glsl\"\n";
        ss << "\n";
      }

      // 如果有 PerlinSimplex 数据
      if (!primaryIR->perlinSimplexData.empty())
      {
        ss << "#include \"worldgen/common/noise/perlin_simplex.glsl\"\n";
        ss << "\n";
      }

      // 使用 IR 编译器编译每个 VE 函数
      // 注意：由于所有 IR 共享相同的噪声数据布局，我们只需要编译函数体
      DensityIRCompiler compiler;

      // ============================================
      // 编译 7 个 2D 噪声函数 (用于 Cache2DGrid)
      // ============================================
      ss << "// ============================================\n";
      ss << "// Compiled 2D Noise Functions for Cache2DGrid\n";
      ss << "// ============================================\n\n";

      // 2D 噪声函数名称映射 (7 个标准 2D 噪声)
      static const char *noise2DFuncNames[IR_2D_COUNT] = {
          "computeTemperature",     // 0 = TEMPERATURE
          "computeHumidity",        // 1 = HUMIDITY
          "computeContinentalness", // 2 = CONTINENTALNESS
          "computeErosion",         // 3 = EROSION
          "computeRidges",          // 4 = RIDGES
          "computeShiftX",          // 5 = SHIFT_X
          "computeShiftZ"           // 6 = SHIFT_Z
      };

      // 编译 7 个标准 2D 噪声函数 (使用 compileDensityFunctionBody，不包含噪声库)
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
      // 编译自定义 Cache2D 噪声函数 (从全局分析结果)
      // ============================================
      uint32_t customCount = getCustomCache2DCount();
      if (customCount > 0 && m_cache2dAnalysis)
      {
        ss << "// ============================================\n";
        ss << "// Custom Cache2D Noise Functions (GPU Only)\n";
        ss << "// From IRCacheAnalyzer global analysis\n";
        ss << "// ============================================\n\n";

        for (uint32_t i = 0; i < customCount; ++i)
        {
          const auto &entry = m_cache2dAnalysis->customEntries[i];
          std::string funcName = "computeCustomNoise" + std::to_string(i);

          // 获取源 IR
          const DensityIR *sourceIR = m_irSet.get(entry.sourceIR);
          if (!sourceIR)
          {
            GPU_LOG_WARN("[VE] Missing IR for custom Cache2D slot %u (IRType=%d)",
                         entry.slotIndex, static_cast<int>(entry.sourceIR));
            ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
            continue;
          }

          // 获取源 IR 的噪声偏移量 (关键修复!)
          uint32_t noiseOffset = m_cache2dAnalysis->getNoiseOffset(entry.sourceIR);

          // 编译子树 (从 sourceChildIndex 开始, 使用正确的噪声偏移量)
          IRCompileResult result = compiler.compileDensityFunctionBodyFromSubtree(
              *sourceIR, entry.sourceChildIndex, noiseOffset);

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
            ss << "// Slot " << entry.slotIndex << ": from IR " << static_cast<int>(entry.sourceIR)
               << ", node " << entry.sourceNodeIndex << ", child " << entry.sourceChildIndex << "\n";
            ss << code << "\n";
          }
          else
          {
            ss << "float " << funcName << "(float x, float y, float z) { return 0.0; }\n\n";
            GPU_LOG_WARN("[VE] Failed to compile custom Cache2D subtree %u: %s",
                         entry.slotIndex, result.errorMessage.c_str());
          }
        }
      }

      // ============================================
      // 编译 preliminarySurfaceLevel (2D, 包含 FindTopSurface)
      // ============================================
      ss << "// ============================================\n";
      ss << "// PreliminarySurfaceLevel (直接计算表面高度)\n";
      ss << "// 替代旧的二分查找方法，使用 FindTopSurface IR 节点\n";
      ss << "// ============================================\n\n";

      {
        // IR_PRELIMINARY_SURFACE_LEVEL 使用其对应的噪声偏移量
        uint32_t surfaceLevelNoiseOffset = m_veIRNoiseOffsets[IR_PRELIMINARY_SURFACE_LEVEL];
        IRCompileResult surfaceResult = compiler.compileDensityFunctionBody(*m_veIRs[IR_PRELIMINARY_SURFACE_LEVEL], surfaceLevelNoiseOffset);
        if (surfaceResult.success)
        {
          std::string code = surfaceResult.glslCode;
          size_t pos = code.find("float computeDensity(");
          if (pos != std::string::npos)
          {
            code.replace(pos, 21, "float computePreliminarySurfaceLevel(");
          }
          ss << code << "\n";
        }
        else
        {
          // 编译失败时回退到返回 0
          GPU_LOG_ERROR("[VE] Failed to compile preliminarySurfaceLevel IR: %s",
                        surfaceResult.errorMessage.c_str());
          ss << "float computePreliminarySurfaceLevel(float x, float y, float z) { return 0.0; }\n\n";
        }
      }

      // 表面高度计算函数 (简单包装 preliminarySurfaceLevel)
      ss << "// 计算表面高度 (直接调用 preliminarySurfaceLevel density function)\n";
      ss << "// 与原版 NoiseChunk.computePreliminarySurfaceLevel 完全一致\n";
      ss << "int computeSurfaceY(float worldX, float worldZ) {\n";
      ss << "    return int(floor(computePreliminarySurfaceLevel(worldX, 0.0, worldZ)));\n";
      ss << "}\n\n";

      // ============================================
      // 2D 噪声采样辅助函数 (4×4 网格)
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
      ss << "        default: return 0.0;\n";
      ss << "    }\n";
      ss << "}\n\n";

      // 自定义 2D 噪声函数 (如果有)
      if (customCache2DCount > 0)
      {
        ss << "// 自定义 2D 噪声函数 (GPU 专用)\n";
        ss << "float computeCustomNoise(uint customIndex, float x, float z) {\n";
        ss << "    switch (customIndex) {\n";
        for (uint32_t i = 0; i < customCache2DCount; ++i)
        {
          ss << "        case " << i << "u: return computeCustomNoise" << i << "(x, 0.0, z);\n";
        }
        ss << "        default: return 0.0;\n";
        ss << "    }\n";
        ss << "}\n\n";
      }

      // ============================================
      // Main 函数 - 256 线程并行模式
      // 每线程处理 1 个 Surface 采样点 + ~1-2 个 Cache2D 采样点
      // ============================================
      ss << "// 共享内存: 存储每 Chunk 的 erosion 中心值 (用于 Deep Dark 判断)\n";
      ss << "shared float sharedErosion[16];\n";
      ss << "shared uint sharedFlags[16];\n";
      ss << "shared int sharedSurfaceHeights[256];\n";
      ss << "\n";
      ss << "void main() {\n";
      ss << "    uint regionIdx = gl_WorkGroupID.x;\n";
      ss << "    uint tid = gl_LocalInvocationID.x;  // 0-255\n";
      ss << "    \n";
      ss << "    RegionParams p = uParams.params[regionIdx];\n";
      ss << "    int regionX = p.regionX;\n";
      ss << "    int regionZ = p.regionZ;\n";
      ss << "    int regionSlot = p.regionSlot;\n";
      ss << "    \n";
      ss << "    // Region 基准坐标 (Chunk 坐标)\n";
      ss << "    int baseChunkX = regionX * REGION_SIZE;\n";
      ss << "    int baseChunkZ = regionZ * REGION_SIZE;\n";
      ss << "    \n";
      ss << "    // Region Pool 基准偏移\n";
      ss << "    bool usePoolDirect = (regionSlot >= 0);\n";
      ss << "    uint poolBase = uint(regionSlot) * REGION_SLOT_FLOATS;\n";
      ss << "    uint surfaceHeightsBase = poolBase + CACHE2D_FLOATS_PER_REGION;\n";
      ss << "    \n";
      ss << "    // 初始化共享内存\n";
      ss << "    if (tid < CHUNKS_PER_REGION) {\n";
      ss << "        sharedErosion[tid] = 0.0;\n";
      ss << "        sharedFlags[tid] = VE_FLAG_VALID;\n";
      ss << "    }\n";
      ss << "    barrier();\n";
      ss << "    \n";
      ss << "    // ============================================\n";
      ss << "    // 阶段 1: 并行计算 Cache2D (256 采样点, 每线程 1 个)\n";
      ss << "    // 16 Chunks × 16 采样点 = 256, 每线程处理 1 个采样点\n";
      ss << "    // ============================================\n";
      ss << "    // tid 0-255 对应 16 Chunks × 16 采样点 (4×4)\n";
      ss << "    uint cacheChunk = tid / 16u;     // 0-15: Chunk 索引\n";
      ss << "    uint sampleIdx = tid % 16u;      // 0-15: Chunk 内采样点索引\n";
      ss << "    uint px = sampleIdx % 4u;        // 0-3: X 方向\n";
      ss << "    uint pz = sampleIdx / 4u;        // 0-3: Z 方向\n";
      ss << "    \n";
      ss << "    int chunkWorldX = (baseChunkX + int(cacheChunk % uint(REGION_SIZE))) * 16;\n";
      ss << "    int chunkWorldZ = (baseChunkZ + int(cacheChunk / uint(REGION_SIZE))) * 16;\n";
      ss << "    // 采样点偏移: 0, 4, 8, 12 (每 4 blocks 一个)\n";
      ss << "    float worldX = float(chunkWorldX + int(px) * 4);\n";
      ss << "    float worldZ = float(chunkWorldZ + int(pz) * 4);\n";
      ss << "    \n";
      ss << "    uint chunkCache2dBase = poolBase + cacheChunk * CACHE2D_FLOATS_PER_CHUNK;\n";
      ss << "    \n";
      ss << "    // 计算 7 个标准噪声\n";
      ss << "    for (uint noiseType = 0u; noiseType < CACHE2D_NUM_STANDARD_NOISES; noiseType++) {\n";
      ss << "        float value = computeStandardNoise(noiseType, worldX, worldZ);\n";
      ss << "        uint noiseIdx = noiseType * CACHE2D_POINTS_2D + pz * CACHE2D_POINTS_X + px;\n";
      ss << "        \n";
      ss << "        // 写入 CPU readback buffer\n";
      ss << "        uOutput.results[regionIdx].chunks[cacheChunk].cache2dGrid[noiseIdx] = value;\n";
      ss << "        \n";
      ss << "        // 写入 Region Pool\n";
      ss << "        if (usePoolDirect) {\n";
      ss << "            uRegionPool.data[chunkCache2dBase + noiseIdx] = value;\n";
      ss << "        }\n";
      ss << "        \n";
      ss << "        // 记录中心点的 erosion 到共享内存 (px=1,pz=1 对应 block 4,4)\n";
      ss << "        if (px == 1u && pz == 1u && noiseType == NOISE_EROSION) {\n";
      ss << "            sharedErosion[cacheChunk] = value;\n";
      ss << "        }\n";
      ss << "    }\n";
      ss << "    \n";

      // 自定义噪声计算 (仅写入 GPU Pool)
      if (customCache2DCount > 0)
      {
        ss << "    // 计算自定义噪声 (仅 GPU Pool)\n";
        ss << "    if (usePoolDirect) {\n";
        ss << "        for (uint customIdx = 0u; customIdx < CACHE2D_NUM_CUSTOM_NOISES; customIdx++) {\n";
        ss << "            uint noiseType = CACHE2D_NUM_BUILTIN_NOISES + customIdx;\n";
        ss << "            float value = computeCustomNoise(customIdx, worldX, worldZ);\n";
        ss << "            uint noiseIdx = noiseType * CACHE2D_POINTS_2D + pz * CACHE2D_POINTS_X + px;\n";
        ss << "            uRegionPool.data[chunkCache2dBase + noiseIdx] = value;\n";
        ss << "        }\n";
        ss << "    }\n";
      }

      ss << "    \n";
      ss << "    barrier();  // 等待所有 Cache2D 计算完成\n";
      ss << "    \n";
      ss << "    // ============================================\n";
      ss << "    // 阶段 2: 并行计算 Surface Heights (256 采样点, 每线程 1 个)\n";
      ss << "    // ============================================\n";
      ss << "    // tid 0-255 对应 16 Chunks × 16 采样点\n";
      ss << "    uint surfChunk = tid / 16u;     // 0-15\n";
      ss << "    uint surfSampleIdx = tid % 16u; // 0-15\n";
      ss << "    uint sx = surfSampleIdx % 4u;\n";
      ss << "    uint sz = surfSampleIdx / 4u;\n";
      ss << "    \n";
      ss << "    int surfChunkWorldX = (baseChunkX + int(surfChunk % uint(REGION_SIZE))) * 16;\n";
      ss << "    int surfChunkWorldZ = (baseChunkZ + int(surfChunk / uint(REGION_SIZE))) * 16;\n";
      ss << "    float surfSampleX = float(surfChunkWorldX + int(sx) * 4 + 2);\n";
      ss << "    float surfSampleZ = float(surfChunkWorldZ + int(sz) * 4 + 2);\n";
      ss << "    \n";
      ss << "    int height = computeSurfaceY(surfSampleX, surfSampleZ);\n";
      ss << "    \n";
      ss << "    // 写入 Region Pool\n";
      ss << "    // 打包方式: 偶数索引线程负责写入完整的 packed float\n";
      ss << "    // 使用 shared memory 暂存所有线程的高度值\n";
      ss << "    sharedSurfaceHeights[tid] = height;\n";
      ss << "    barrier();\n";
      ss << "    \n";
      ss << "    if (usePoolDirect && (surfSampleIdx & 1u) == 0u) {\n";
      ss << "        // 偶数索引线程: 打包自己和下一个线程的高度值\n";
      ss << "        uint chunkSurfaceBase = surfaceHeightsBase + surfChunk * (SURFACE_HEIGHTS_PER_CHUNK / 2u);\n";
      ss << "        uint packedIdx = surfSampleIdx / 2u;\n";
      ss << "        \n";
      ss << "        int h0 = sharedSurfaceHeights[tid];       // 当前线程的高度\n";
      ss << "        int h1 = sharedSurfaceHeights[tid + 1u];  // 下一个线程的高度\n";
      ss << "        \n";
      ss << "        uint h16_0 = uint(clamp(h0, -32768, 32767) + 32768);\n";
      ss << "        uint h16_1 = uint(clamp(h1, -32768, 32767) + 32768);\n";
      ss << "        uint packed = h16_0 | (h16_1 << 16u);\n";
      ss << "        \n";
      ss << "        uRegionPool.data[chunkSurfaceBase + packedIdx] = uintBitsToFloat(packed);\n";
      ss << "    }\n";
      ss << "    \n";
      ss << "    barrier();  // 等待所有 Surface 写入完成\n";
      ss << "    \n";
      ss << "    // ============================================\n";
      ss << "    // 阶段 3: 生成 Chunk 结果 (线程 0-15 各写一个 Chunk)\n";
      ss << "    // ============================================\n";
      ss << "    if (tid < CHUNKS_PER_REGION) {\n";
      ss << "        float erosion = sharedErosion[tid];\n";
      ss << "        bool maybeDeepDark = (erosion < -0.225);\n";
      ss << "        uint flags = VE_FLAG_VALID;\n";
      ss << "        if (maybeDeepDark) flags |= VE_FLAG_DEEP_DARK;\n";
      ss << "        \n";
      ss << "        uOutput.results[regionIdx].chunks[tid].surfaceY = 0;\n";
      ss << "        uOutput.results[regionIdx].chunks[tid].surfaceSectionY = 0;\n";
      ss << "        uOutput.results[regionIdx].chunks[tid].flags = flags;\n";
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

      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] Merged IR is null");
        return GpuResult::ErrorUnknown;
      }
      const DensityIR *primaryIR = m_mergedNoiseIR.get();
      uint32_t customCount = getCustomCache2DCount();

      // ========================================================================
      // 准备动态生成的 IR 源码
      // ========================================================================
      std::string standardNoisesCode, customNoisesCode, surfaceLevelCode;
      std::string customConstantsCode, customDispatchCode;
      prepareGeneratedSources(m_veIRs, m_veIRNoiseOffsets, m_cache2dAnalysis, m_irSet,
                              customCount,
                              standardNoisesCode, customNoisesCode, surfaceLevelCode,
                              customConstantsCode, customDispatchCode);

      // ========================================================================
      // 构建 ShaderBuildRequest
      // ========================================================================
      ShaderBuildRequest req;
      req.shaderName = "worldgen.vertical_existence";
      req.rootSourceName = "worldgen/vertical_existence.comp.glsl.in";
      req.shaderType = ShaderType::Compute;
      req.entryPoint = "main";
      req.dumpGlsl = true;
      req.dumpGlslPath = "ve_classify_shader.glsl";
      req.preprocessOptions.emitLineMarkers = false;

      // 注册嵌入式 shader 模板源
      registerEmbeddedWorldgenShaderSources(req.sources);

      // 注册动态生成的 IR 代码为虚拟源文件
      req.sources.registerSource(
          "worldgen/generated/ve_standard_noises.glsl",
          standardNoisesCode, "generated:ve_standard_noises");
      req.sources.registerSource(
          "worldgen/generated/ve_surface_level.glsl",
          surfaceLevelCode, "generated:ve_surface_level");
      if (customCount > 0)
      {
        req.sources.registerSource(
            "worldgen/generated/ve_custom_noises.glsl",
            customNoisesCode, "generated:ve_custom_noises");
        req.sources.registerSource(
            "worldgen/generated/ve_custom_constants.glsl",
            customConstantsCode, "generated:ve_custom_constants");
        req.sources.registerSource(
            "worldgen/generated/ve_custom_dispatch.glsl",
            customDispatchCode, "generated:ve_custom_dispatch");
      }

      // 设置模板变量 (${VAR} 注入)
      uint32_t totalNoiseCount = 11 + customCount;
      uint32_t floatsPerChunk = totalNoiseCount * 16;
      uint32_t floatsPerRegion = floatsPerChunk * VE_CHUNKS_PER_REGION;
      uint32_t veSurfaceHeightsRegion = VE_SURFACE_HEIGHTS_PER_CHUNK * VE_CHUNKS_PER_REGION;
      uint32_t regionSlotFloats = floatsPerRegion + (veSurfaceHeightsRegion + 1) / 2 + 16;

      auto &defs = req.preprocessOptions.defines;
      defs["CUSTOM_NOISE_COUNT"] = std::to_string(customCount);
      defs["TOTAL_NOISE_COUNT"] = std::to_string(totalNoiseCount);
      defs["CACHE2D_FLOATS_PER_CHUNK"] = std::to_string(floatsPerChunk);
      defs["CACHE2D_FLOATS_PER_REGION"] = std::to_string(floatsPerRegion);
      defs["SURFACE_HEIGHTS_PER_REGION"] = std::to_string(veSurfaceHeightsRegion);
      defs["REGION_SLOT_FLOATS"] = std::to_string(regionSlotFloats);
      defs["HAS_CUSTOM_NOISES"] = customCount > 0 ? "1" : "0";
      defs["NEEDS_SPLINE"] = primaryIR->splines.empty() ? "0" : "1";
      defs["NEEDS_END_ISLAND"] = primaryIR->endIslandData.empty() ? "0" : "1";
      defs["NEEDS_PERLIN_SIMPLEX"] = primaryIR->perlinSimplexData.empty() ? "0" : "1";
      defs["NEEDS_BLENDED"] = primaryIR->blendedNoiseData.empty() ? "0" : "1";

      // ========================================================================
      // 构建 Shader (预处理 + 编译 GLSL → SPIR-V)
      // ========================================================================
      ShaderBuilder shaderBuilder;
      ShaderBuildResult buildResult = shaderBuilder.build(req);
      if (!buildResult.success)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] Shader build failed: {}",
                      buildResult.errorMessage);
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_INFO("[VerticalExistenceGpuExecutor] VE shader built: glslHash={}, spirvHash={}, spirvBytes={}",
                   buildResult.glslHash.c_str(),
                   buildResult.spirvHash.c_str(),
                   buildResult.spirvCode.size() * sizeof(uint32_t));

      // ========================================================================
      // 创建 Shader Module
      // ========================================================================
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = buildResult.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = buildResult.spirvCode.data();

      VkShaderModule shaderModule;
      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &shaderModule) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VerticalExistenceGpuExecutor] Failed to create shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      // ========================================================================
      // 创建 Compute Pipeline
      // ========================================================================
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

      vkDestroyShaderModule(device, shaderModule, nullptr);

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

#if !CRUST_GPU_DEBUG_READBACK
      // Production 模式: 刷新待初始化的 SkipSamplingY slot
      if (m_regionCache2dPool && m_regionCache2dPool->hasPendingSkipSamplingYInit())
      {
        m_regionCache2dPool->flushPendingSkipSamplingYInit(m_commandBuffer);
      }
#endif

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

      // 等待完成 (readback 已省略 — Cache2D 直接寫入 Region Pool SSBO)
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      // NOTE: readbackResults() 不再調用
      // VE shader 直接寫入 Region Pool SSBO，Section shader 從同一 SSBO 讀取
      // CPU 端的 flags/surfaceY/cache2dGrid readback 均已廢棄
      return GpuResult::Success;
    }

    // ============================================================================
    // 三重緩衝整合: createFrameVEDescriptorSet
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::createFrameVEDescriptorSet(
        VkBuffer paramsBuffer, VkDescriptorSet &outDescSet)
    {
      if (!m_initialized)
        return GpuResult::ErrorNotInitialized;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 從現有 pool 分配 descriptor set
      // 注意: 為了支持多幀, 需要擴大 descriptor pool
      // 這裡使用簡單方案: 從 VE 自己的 pool 分配
      // 如果 pool 不夠大, 需要在 initialize() 時預留更多 set
      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_classifyDescSetLayout;

      VkResult vr = vkAllocateDescriptorSets(device, &allocInfo, &outDescSet);
      if (vr != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[VE] Failed to allocate per-frame descriptor set: %d", (int)vr);
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // 更新 descriptor set: binding 0 = paramsBuffer, binding 1 = output (佔位), binding 2 = regionPool
      VkDescriptorBufferInfo paramsInfo = {paramsBuffer, 0, VK_WHOLE_SIZE};
      VkDescriptorBufferInfo outputInfo = {m_classifyOutputBuffer, 0, VK_WHOLE_SIZE};
      VkBuffer regionBuf = m_regionPoolBuffer != VK_NULL_HANDLE ? m_regionPoolBuffer : m_classifyOutputBuffer;
      VkDescriptorBufferInfo regionPoolInfo = {regionBuf, 0, VK_WHOLE_SIZE};

      VkWriteDescriptorSet writes[3] = {};
      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = outDescSet;
      writes[0].dstBinding = 0;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[0].pBufferInfo = &paramsInfo;

      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = outDescSet;
      writes[1].dstBinding = 1;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pBufferInfo = &outputInfo;

      writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[2].dstSet = outDescSet;
      writes[2].dstBinding = 2;
      writes[2].descriptorCount = 1;
      writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[2].pBufferInfo = &regionPoolInfo;

      vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);

      GPU_LOG_DEBUG("[VE] Per-frame descriptor set created");
      return GpuResult::Success;
    }

    // ============================================================================
    // 三重緩衝整合: recordDispatch
    // ============================================================================

    GpuResult VerticalExistenceGpuExecutor::recordDispatch(
        VkCommandBuffer cmdBuf,
        VkDescriptorSet veDescSet,
        size_t regionCount)
    {
      if (!m_initialized || regionCount == 0)
        return GpuResult::Success;

      // Bind VE pipeline
      vkCmdBindPipeline(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE, m_classifyPipeline);

      // Bind descriptor sets: Set 0 = per-frame classify, Set 1 = shared noise
      VkDescriptorSet sets[2] = {veDescSet, m_noiseDescSet};
      vkCmdBindDescriptorSets(cmdBuf, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_classifyPipelineLayout, 0, 2, sets, 0, nullptr);

      // Dispatch: 每個 workgroup 處理一個 Region
      vkCmdDispatch(cmdBuf, static_cast<uint32_t>(regionCount), 1, 1);

      GPU_LOG_DEBUG("[VE] recordDispatch: %zu regions", regionCount);
      return GpuResult::Success;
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
      // 每 Chunk 464 bytes (16 header + 448 cache2dGrid)
      // ChunkResult 结构: int(4) + int(4) + uint(4) + uint(4) + float[112](448) = 464
      // Cache2D: 7 标准噪声 × 16 采样点 (4×4 网格, 间隔 4 blocks)
      constexpr size_t BYTES_PER_CHUNK = 464;
      constexpr size_t BYTES_PER_REGION = BYTES_PER_CHUNK * VE_CHUNKS_PER_REGION; // 464 × 9 = 4176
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

          // GPU 输出布局 (每 Chunk 464 bytes):
          // offset 0: int32_t surfaceY (已废弃，不再由 VE 计算)
          // offset 4: int32_t surfaceSectionY (已废弃)
          // offset 8: uint32_t flags
          // offset 12: uint32_t _pad0
          // offset 16: float cache2dGrid[112] (7 噪声 × 16 采样点, 4×4 网格)
          const uint8_t *src = regionBase + localIdx * BYTES_PER_CHUNK;

          // surfaceY 和 surfaceSectionY 不再由 VE 计算，忽略这些字段
          // int32_t surfaceY = *reinterpret_cast<const int32_t *>(src + 0);       // 已废弃
          // int32_t surfaceSectionY = *reinterpret_cast<const int32_t *>(src + 4); // 已废弃
          uint32_t flags = *reinterpret_cast<const uint32_t *>(src + 8);
          const float *cache2dGridData = reinterpret_cast<const float *>(src + 16);

          // 存储到 LightweightVEResult (8 bytes)
          // surfaceY 和 surfaceSectionY 设为 0，表面高度缓存在 Region Pool 中
          dst->lightweightResult.surfaceY = 0;
          dst->lightweightResult.surfaceSectionY = 0;
          dst->lightweightResult.cache2dSlot = -1; // 稍后由调用者设置
          dst->lightweightResult.flags = static_cast<uint8_t>(flags);

          // 只复制 7 个标准噪声 (GPU 只计算这些)
          // Large Biomes 噪声 (7-10) 不由 VE 计算，保持为 0
          // Cache2D 使用 4×4 = 16 采样点 (间隔 4 blocks: 0, 4, 8, 12)
          constexpr size_t STANDARD_NOISE_COUNT = 7;
          constexpr size_t POINTS_2D = 16; // 4×4 采样点
          std::memcpy(dst->cache2dGrid.data, cache2dGridData, STANDARD_NOISE_COUNT * POINTS_2D * sizeof(float));

          dst->computed = true;
        }
      }

      vmaUnmapMemory(allocator, m_classifyOutputAlloc);

      return GpuResult::Success;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN