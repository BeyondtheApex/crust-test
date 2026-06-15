/**
 * @file SectionGpuExecutor.cpp
 * @brief GPU Section 生成执行器实现
 *
 * 实现两阶段 GPU 生成管线:
 * - Phase 1: per-Column 计算 Cache2D (2D 噪声缓存)
 * - Phase 2: per-Section 计算密度 + 可选群系输出
 *
 * 着色器变体通过 Specialization Constants 实现:
 * - Normal: 完整密度计算
 * - NormalWithStruct: 完整密度 + Beardifier 调整
 */

#include "gpu/SectionGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/SectionTaskUploader.h"
#include "gpu/VerticalExistenceGpuExecutor.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "generator/density_ir.h"

#include <utility>
#include <unordered_set>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    SectionGpuExecutor::~SectionGpuExecutor()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }



    void SectionGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      vkDeviceWaitIdle(device);
      destroyFrameContexts();
      m_res = &m_defaultRes;

      // 释放 Fence
      if (m_res->fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(device, m_res->fence, nullptr);
        m_res->fence = VK_NULL_HANDLE;
      }

#if !CRUST_GPU_DEBUG_READBACK
      // 釋放 VkEvent
      if (m_res->phase1CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase1CompleteEvent, nullptr);
        m_res->phase1CompleteEvent = VK_NULL_HANDLE;
      }
      if (m_res->phase2CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase2CompleteEvent, nullptr);
        m_res->phase2CompleteEvent = VK_NULL_HANDLE;
      }
      if (m_res->phase25CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase25CompleteEvent, nullptr);
        m_res->phase25CompleteEvent = VK_NULL_HANDLE;
      }
#endif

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

      // 释放噪声 SSBO
      auto &resources = ResourceSystem::instance();
      resources.destroyBuffer(m_noiseBundle.noiseData);
      resources.destroyBuffer(m_noiseBundle.splineData);
      resources.destroyBuffer(m_noiseBundle.blendedNoise);
      resources.destroyBuffer(m_noiseBundle.endIsland);
      resources.destroyBuffer(m_noiseBundle.perlinSimplex);

      // 释放 Descriptor Set Layouts
      if (m_set1Layout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_set1Layout, nullptr);
        m_set1Layout = VK_NULL_HANDLE;
      }

      // 释放 Phase 2 专用资源
      if (m_phase2ShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase2ShaderModule, nullptr);
        m_phase2ShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase2Pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase2Pipeline, nullptr);
        m_phase2Pipeline = VK_NULL_HANDLE;
      }
      if (m_phase2SetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase2SetLayout, nullptr);
        m_phase2SetLayout = VK_NULL_HANDLE;
      }
      if (m_phase2PipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase2PipelineLayout, nullptr);
        m_phase2PipelineLayout = VK_NULL_HANDLE;
      }
      // m_res->phase2Descriptor 由 m_descriptorPool 管理，无需单独释放

      resources.destroyBuffer(m_res->densityOutputSSBO);

      // 释放 Beardifier 变体资源
      if (m_phase2BeardifierShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase2BeardifierShaderModule, nullptr);
        m_phase2BeardifierShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase2BeardifierPipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase2BeardifierPipeline, nullptr);
        m_phase2BeardifierPipeline = VK_NULL_HANDLE;
      }
      if (m_beardifierSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_beardifierSetLayout, nullptr);
        m_beardifierSetLayout = VK_NULL_HANDLE;
      }
      if (m_phase2BeardifierPipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase2BeardifierPipelineLayout, nullptr);
        m_phase2BeardifierPipelineLayout = VK_NULL_HANDLE;
      }
      resources.destroyBuffer(m_res->beardifierSSBO);
      m_hasBeardifier = false;

      // 释放 3D 缓存资源 (Interpolated / CacheAllInCell)
      if (m_phase1InterpShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase1InterpShaderModule, nullptr);
        m_phase1InterpShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase1InterpPipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase1InterpPipeline, nullptr);
        m_phase1InterpPipeline = VK_NULL_HANDLE;
      }

      // 释放 Phase 1 Interp 专用资源 (扁平化架构)
      if (m_phase1InterpSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase1InterpSetLayout, nullptr);
        m_phase1InterpSetLayout = VK_NULL_HANDLE;
      }
      if (m_phase1InterpPipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase1InterpPipelineLayout, nullptr);
        m_phase1InterpPipelineLayout = VK_NULL_HANDLE;
      }
      // m_res->phase1InterpDescriptor 由 m_descriptorPool 管理，无需单独释放

      // 扁平化架构的新资源
      resources.destroyBuffer(m_res->phase1TaskSSBO);
      resources.destroyBuffer(m_res->phase1PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase1IndirectBuffer);
      resources.destroyBuffer(m_res->phase1GlobalConfigUBO);
      resources.destroyBuffer(m_res->columnInfoSSBO);

      // Phase 2 扁平化架构资源
      resources.destroyBuffer(m_res->phase2TaskSSBO);
      resources.destroyBuffer(m_res->phase2PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase2IndirectBuffer);
      resources.destroyBuffer(m_res->phase2GlobalConfigUBO);

      resources.destroyBuffer(m_res->interpCacheSSBO);
      resources.destroyBuffer(m_res->cacheAllInCellSSBO);

      // 清空 Aquifer/OreVein/Climate IR 引用
      for (int i = 0; i < 4; i++)
        m_aquiferNoiseIRs[i] = nullptr;
      for (int i = 0; i < 3; i++)
        m_oreVeinNoiseIRs[i] = nullptr;
      for (int i = 0; i < 6; i++)
        m_climateIRs[i] = nullptr;

      // 释放合并的噪声 IR
      m_mergedNoiseIR.reset();

      // 释放 Phase 3 Block Generation 资源
      if (m_phase3ShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase3ShaderModule, nullptr);
        m_phase3ShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase3Pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase3Pipeline, nullptr);
        m_phase3Pipeline = VK_NULL_HANDLE;
      }
      if (m_phase3PipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase3PipelineLayout, nullptr);
        m_phase3PipelineLayout = VK_NULL_HANDLE;
      }
      if (m_phase3SetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase3SetLayout, nullptr);
        m_phase3SetLayout = VK_NULL_HANDLE;
      }
      // m_res->phase3Descriptor 由 m_descriptorPool 管理,无需单独释放
      m_res->phase3Descriptor = VK_NULL_HANDLE;
      resources.destroyBuffer(m_res->blockOutputSSBO);
      // 注意: 舊的 m_regionParamsUBO 已移除

      // 释放 Phase 3 扁平化架構 SSBO
      resources.destroyBuffer(m_res->phase3TaskSSBO);
      resources.destroyBuffer(m_res->phase3PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase3IndirectBuffer);

      m_enableBlockGeneration = false;

      // 釋放 Phase 2.5 Aquifer Grid 執行器
      if (m_aquiferGridExecutor)
      {
        m_aquiferGridExecutor->shutdown();
        m_aquiferGridExecutor.reset();
      }
      m_phase25Initialized = false;

      // 釋放 Phase 1.5 Biome 執行器
      if (m_biomeGpuExecutor)
      {
        m_biomeGpuExecutor->shutdown();
        m_biomeGpuExecutor.reset();
      }
      m_phase15Initialized = false;

      m_initialized = false;
      GPU_LOG_INFO("SectionGpuExecutor shutdown complete");
    }

    // ============================================================================
    // Aquifer/OreVein IR 设置
    // ============================================================================

    void SectionGpuExecutor::setAquiferOreVeinIRs(const DensityIR *aquiferIRs[4],
                                                  const DensityIR *oreVeinIRs[3])
    {
      for (int i = 0; i < 4; i++)
      {
        m_aquiferNoiseIRs[i] = aquiferIRs ? aquiferIRs[i] : nullptr;
      }
      for (int i = 0; i < 3; i++)
      {
        m_oreVeinNoiseIRs[i] = oreVeinIRs ? oreVeinIRs[i] : nullptr;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Set Aquifer/OreVein IRs: Aquifer={}{}{}{}, OreVein={}{}{}",
                   m_aquiferNoiseIRs[0] ? "1" : "0",
                   m_aquiferNoiseIRs[1] ? "1" : "0",
                   m_aquiferNoiseIRs[2] ? "1" : "0",
                   m_aquiferNoiseIRs[3] ? "1" : "0",
                   m_oreVeinNoiseIRs[0] ? "1" : "0",
                   m_oreVeinNoiseIRs[1] ? "1" : "0",
                   m_oreVeinNoiseIRs[2] ? "1" : "0");
    }

    // ============================================================================
    // Climate IR 设置
    // ============================================================================

    void SectionGpuExecutor::setClimateIRs(const DensityIR *climateIRs[6])
    {
      for (int i = 0; i < 6; i++)
      {
        m_climateIRs[i] = climateIRs ? climateIRs[i] : nullptr;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Set Climate IRs: {}{}{}{}{}{} (depth={} nodes)",
                   m_climateIRs[0] ? "1" : "0",
                   m_climateIRs[1] ? "1" : "0",
                   m_climateIRs[2] ? "1" : "0",
                   m_climateIRs[3] ? "1" : "0",
                   m_climateIRs[4] ? "1" : "0",
                   m_climateIRs[5] ? "1" : "0",
                   m_climateIRs[4] ? m_climateIRs[4]->nodes.size() : 0);
    }

    // ============================================================================
    // BiomeSearchTree 设置
    // ============================================================================

    void SectionGpuExecutor::setBiomeSearchTree(BiomeSearchTree tree)
    {
      m_biomeSearchTree = std::move(tree);
      GPU_LOG_INFO("[SectionGpuExecutor] Set BiomeSearchTree: {} entries",
                   m_biomeSearchTree.entries.size());
    }

    // ============================================================================
    // 缓存分析设置
    // ============================================================================

    void SectionGpuExecutor::setCacheAnalysis(const IRCacheAnalyzer *analyzer)
    {
      m_cacheAnalyzer = analyzer;
      if (analyzer)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Set cache analysis: %u custom Cache2D entries",
                     analyzer->getCustomCache2DCount());
      }
    }

    void SectionGpuExecutor::setRegionCache2DPool(GpuRegionCache2DPool *pool)
    {
      m_regionCache2dPool = pool;

      // 如果 Phase 1 Interp descriptor set 已创建，需要更新 binding 3
      if (m_res->phase1InterpDescriptor != VK_NULL_HANDLE && pool && pool->isInitialized())
      {
        VkDevice device = VulkanCore::instance().getDevice();

        VkDescriptorBufferInfo cache2dInfo = {pool->getBuffer(), 0,
                                              static_cast<VkDeviceSize>(pool->getBufferSize())};

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase1InterpDescriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase1::REGION_POOL;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &cache2dInfo;

        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        GPU_LOG_INFO("[SectionGpuExecutor] Updated Phase 1 Interp Cache2D binding (size={})",
                     pool->getBufferSize());
      }
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult SectionGpuExecutor::initialize(const DensityIR &ir,
                                             const SectionGpuExecutorConfig &config)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("SectionGpuExecutor already initialized");
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      if (!core.isInitialized())
      {
        GPU_LOG_ERROR("VulkanCore not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      m_config = config;
      m_layout = config.bufferLayout;
      if (m_layout.maxColumnsPerBatch == 0)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Missing WorldgenBufferLayout; initialize through WorldGenerator/WorldgenInitDesc");
        return GpuResult::ErrorInvalidParameter;
      }
      GPU_LOG_INFO("Initializing SectionGpuExecutor...");
      GPU_LOG_INFO("[SectionGpuExecutor] Config: enableBiomeOutput={}, biomeSearchTree.entries.size={}",
                   m_config.enableBiomeOutput, ir.biomeSearchTree.entries.size());

      // 存儲 BiomeSearchTree 以供後續 Phase 1.5 初始化使用
      m_biomeSearchTree = ir.biomeSearchTree;

      // 1. 创建 Descriptor Set Layouts
      GpuResult result = m_pipelineResources.createDescriptorSetLayouts();
      if (result != GpuResult::Success)
        return result;

      // 2. 创建 Pipeline Layout
      result = m_pipelineResources.createPipelineLayouts();
      if (result != GpuResult::Success)
        return result;

      // 3. 创建 Buffers
      result = m_pipelineResources.createBuffers();
      if (result != GpuResult::Success)
        return result;

      // 4. 创建合并的噪声 IR 并上传
      // ========================================================================
      // 使用 IRCacheAnalyzer 的合并 IR
      // 这确保了与 VE 阶段使用相同的数据合并顺序 (按 IRType 枚举顺序)
      // ========================================================================
      if (!m_cacheAnalyzer)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] setCacheAnalysis() must be called before initialize()");
        return GpuResult::ErrorInvalidParameter;
      }

      m_mergedNoiseIR = m_cacheAnalyzer->createMergedNoiseIR();
      GPU_LOG_INFO("[SectionGpuExecutor] Using IRCacheAnalyzer's merged IR (unified order)");

      // 从 IRCacheAnalyzer 拷贝噪声偏移量 (按 IRType 枚举顺序)
      const auto &cache2dResult = m_cacheAnalyzer->getCache2DResult();

      // Aquifer IR 偏移量 (对应 IRType 8, 9, 10, 11)
      m_aquiferIRNoiseOffsets[0] = cache2dResult.getNoiseOffset(IRType::BarrierNoise); // IRType 10
      m_aquiferIRNoiseOffsets[1] = cache2dResult.getNoiseOffset(IRType::Floodedness);  // IRType 9
      m_aquiferIRNoiseOffsets[2] = cache2dResult.getNoiseOffset(IRType::FluidSpread);  // IRType 11
      m_aquiferIRNoiseOffsets[3] = cache2dResult.getNoiseOffset(IRType::LavaNoise);    // IRType 8
      GPU_LOG_INFO("[SectionGpuExecutor] Aquifer noise offsets: barrier=%u, flood=%u, spread=%u, lava=%u",
                   m_aquiferIRNoiseOffsets[0], m_aquiferIRNoiseOffsets[1],
                   m_aquiferIRNoiseOffsets[2], m_aquiferIRNoiseOffsets[3]);

      // OreVein IR 偏移量 (对应 IRType 12, 13, 14)
      m_oreVeinIRNoiseOffsets[0] = cache2dResult.getNoiseOffset(IRType::VeinToggle); // IRType 12
      m_oreVeinIRNoiseOffsets[1] = cache2dResult.getNoiseOffset(IRType::VeinRidged); // IRType 13
      m_oreVeinIRNoiseOffsets[2] = cache2dResult.getNoiseOffset(IRType::VeinGap);    // IRType 14
      GPU_LOG_INFO("[SectionGpuExecutor] OreVein noise offsets: toggle=%u, ridged=%u, gap=%u",
                   m_oreVeinIRNoiseOffsets[0], m_oreVeinIRNoiseOffsets[1], m_oreVeinIRNoiseOffsets[2]);

      // Climate IR 偏移量 (主要用于 depth)
      for (int i = 0; i < 6; i++)
      {
        // Climate array: [Temperature, Vegetation, Continentalness, Erosion, Depth, Offset(unused)]
        if (i < 4)
        {
          m_climateIRNoiseOffsets[i] = cache2dResult.getNoiseOffset(static_cast<IRType>(i));
        }
        else if (i == 4)
        {
          m_climateIRNoiseOffsets[i] = cache2dResult.getNoiseOffset(IRType::Depth); // IRType 16
        }
        else
        {
          m_climateIRNoiseOffsets[i] = 0; // unused
        }
      }
      GPU_LOG_INFO("[SectionGpuExecutor] Climate noise offsets: T=%u, V=%u, C=%u, E=%u, D=%u",
                   m_climateIRNoiseOffsets[0], m_climateIRNoiseOffsets[1],
                   m_climateIRNoiseOffsets[2], m_climateIRNoiseOffsets[3], m_climateIRNoiseOffsets[4]);

      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("Failed to create merged noise IR");
        return GpuResult::ErrorInvalidParameter;
      }
      result = m_pipelineResources.uploadNoiseData(*m_mergedNoiseIR);
      if (result != GpuResult::Success)
        return result;

      // 注意: Biome BVH 和输出 SSBO 已移至 Phase 1.5 BiomeGpuExecutor

      // 5. 创建两阶段调度资源 (Pipeline 等资源在这里创建)
      result = m_pipelineResources.createTwoPhaseResources(ir);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create two-phase resources");
        return result;
      }
      GPU_LOG_INFO("[SectionGpuExecutor] Two-phase dispatch enabled");

      m_initialized = true;
      GPU_LOG_INFO("SectionGpuExecutor initialized successfully");
      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::enableBlockGeneration()
    {
      return m_pipelineResources.enableBlockGeneration();
    }

    uint32_t SectionGpuExecutor::submitBatchAsync(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        const VEBatchData *veData,
        bool isBeardifierBatch)
    {
      if (!m_frameRing.isMultiFrameInitialized() || m_deviceLost)
        return UINT32_MAX;

      uint32_t frameIdx = m_frameRing.currentFrame();
      auto &frame = m_frameRing.frame(frameIdx);
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 如果此幀仍在途,等待它完成 (背壓控制)
      if (frame.submitted)
      {
        if (m_frameRing.useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
        {
          GpuResult waitResult = core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
          if (waitResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[TripleBuffer] wait for reusable frame %u failed", frameIdx);
            m_deviceLost = true;
            return UINT32_MAX;
          }
        }
        else
        {
          VkResult waitResult = vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
          if (waitResult != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] fence wait for reusable frame %u failed: %d", frameIdx, (int)waitResult);
            m_deviceLost = (waitResult == VK_ERROR_DEVICE_LOST);
            return UINT32_MAX;
          }
        }
        m_frameRing.resetFrameSubmitState(frame);
        if (m_frameRing.framesInFlight() > 0)
          m_frameRing.decFramesInFlight();
      }

      // Unpin 上一次此 slot 使用的 region slots (fence 已完成, GPU 不再讀取)
      m_frameRing.unpinFrameRegionSlots(frame, m_regionCache2dPool);

      // ================================================================
      // 填充 VE 每幀參數 (fence 已等待完畢, 可安全寫入)
      // ================================================================
      if (veData && veData->regionCount > 0 && frame.veParamsBuffer.isValid())
      {
        GpuResult uploadResult = SectionTaskUploader::uploadVEParams(frame.veParamsBuffer, veData->params,
                                                                     veData->regionCount * sizeof(VerticalScanParamsUBO),
                                                                     core.getVmaAllocator());
        if (uploadResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] Frame %u: VE params upload failed", frameIdx);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }
        frame.veRegionCount = veData->regionCount;
        frame.needsCrossFrameVESync = veData->needsCrossFrameVESync;
        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE params filled (%zu regions)",
                      frameIdx, veData->regionCount);
      }
      else
      {
        frame.veRegionCount = 0;
        frame.needsCrossFrameVESync = (veData && veData->needsCrossFrameVESync);
      }

      // 保存 Column 元數據 (用於 readback 映射)
      frame.columns.assign(columns, columns + columnCount);
      frame.totalSections = 0;
      for (size_t i = 0; i < columnCount; i++)
        frame.totalSections += columns[i].countReadySections();

      // ================================================================
      // Pin 本幀使用的 Region Pool slots (防止被後續幀的 allocateSlot 驅逐)
      // ================================================================
      if (m_regionCache2dPool)
      {
        std::unordered_set<uint32_t> usedSlots;
        // VE 新分配的 slots
        if (veData && veData->regionCount > 0)
        {
          for (size_t i = 0; i < veData->regionCount; i++)
          {
            if (veData->params[i].regionSlot >= 0)
              usedSlots.insert(static_cast<uint32_t>(veData->params[i].regionSlot));
          }
        }
        // 本幀 columns 引用的 region slots (Phase 1/2/3 會讀取)
        for (size_t i = 0; i < columnCount; i++)
        {
          uint32_t slot = m_regionCache2dPool->getSlotFromChunk(
              columns[i].chunkX, columns[i].chunkZ);
          if (slot != REGION_INVALID_SLOT)
            usedSlots.insert(slot);
        }
        if (!usedSlots.empty())
        {
          frame.pinnedRegionSlots.assign(usedSlots.begin(), usedSlots.end());
          m_regionCache2dPool->pinSlots(frame.pinnedRegionSlots.data(),
                                        frame.pinnedRegionSlots.size());
          GPU_LOG_DEBUG("[TripleBuffer] Frame %u: pinned %zu region slots",
                        frameIdx, frame.pinnedRegionSlots.size());
        }
      }

      // 錄制命令
      GpuResult result = m_commandRecorder.recordFrameCommands(frameIdx, columns, columnCount, isBeardifierBatch);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[TripleBuffer] recordFrameCommands failed for frame %u", frameIdx);
        m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
        return UINT32_MAX;
      }

      // Transfer Queue 模式: 拷贝命令在独立 command buffer 上录制
      if (m_frameRing.useTransferQueue() && frame.transferCommandPool != VK_NULL_HANDLE)
      {
        result = m_commandRecorder.recordTransferCommands(frameIdx);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] recordTransferCommands failed for frame %u", frameIdx);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }
      }

      // ================================================================
      // 提交: 并行多 queue 模式 (timeline semaphore + 双 compute queue)
      // ================================================================
      bool useParallel = core.hasComputeQueue2()
                         && frame.res.commandBufferAux != VK_NULL_HANDLE
                         && frame.commandBufferPhase3 != VK_NULL_HANDLE
                         && frame.commandBufferVE != VK_NULL_HANDLE
                         && frame.semAuxDone != VK_NULL_HANDLE
                         && m_frameRing.useTimelineSemaphore()
                         && frame.timelineSemaphore != VK_NULL_HANDLE;

      if (useParallel)
      {
        VkResult vr;

        // Submit 0: VE CB → computeQueue, signal timelineSemaphore value 1
        uint64_t veSignalValue = frame.timelineValue + 1;
        {
          VkTimelineSemaphoreSubmitInfo veTimelineInfo = {};
          veTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          veTimelineInfo.signalSemaphoreValueCount = 1;
          veTimelineInfo.pSignalSemaphoreValues = &veSignalValue;

          VkSubmitInfo veSubmit = {};
          veSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          veSubmit.pNext = &veTimelineInfo;
          veSubmit.commandBufferCount = 1;
          veSubmit.pCommandBuffers = &frame.commandBufferVE;
          veSubmit.signalSemaphoreCount = 1;
          veSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getComputeQueue(), 1, &veSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] VE queue submit failed: %d", (int)vr);
            m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
            m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
            return UINT32_MAX;
          }
          GPU_LOG_DEBUG("[TripleBuffer] VE CB submitted, timelineSemaphore → %llu", (unsigned long long)veSignalValue);
        }

        // Submit 1: aux CB (Phase 2.5+1.5) → computeQueue2, wait timelineSemaphore >= veSignalValue, signal semAuxDone
        uint64_t auxSignalValue = frame.auxTimelineValue + 1;
        {
          uint64_t auxWaitValue = veSignalValue;
          VkPipelineStageFlags auxWaitStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

          VkTimelineSemaphoreSubmitInfo auxTimelineInfo = {};
          auxTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          auxTimelineInfo.waitSemaphoreValueCount = 1;
          auxTimelineInfo.pWaitSemaphoreValues = &auxWaitValue;
          auxTimelineInfo.signalSemaphoreValueCount = 1;
          auxTimelineInfo.pSignalSemaphoreValues = &auxSignalValue;

          VkSubmitInfo auxSubmit = {};
          auxSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          auxSubmit.pNext = &auxTimelineInfo;
          auxSubmit.waitSemaphoreCount = 1;
          auxSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          auxSubmit.pWaitDstStageMask = &auxWaitStage;
          auxSubmit.commandBufferCount = 1;
          auxSubmit.pCommandBuffers = &frame.res.commandBufferAux;
          auxSubmit.signalSemaphoreCount = 1;
          auxSubmit.pSignalSemaphores = &frame.semAuxDone;

          vr = vkQueueSubmit(core.getComputeQueue2(), 1, &auxSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Aux queue submit failed: %d", (int)vr);
            m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
            m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
            return UINT32_MAX;
          }
          frame.auxTimelineValue = auxSignalValue;
          GPU_LOG_DEBUG("[TripleBuffer] Aux CB submitted to queue2 (waits VE ≥ %llu), semAuxDone → %llu",
                        (unsigned long long)veSignalValue, (unsigned long long)auxSignalValue);
        }

        // Submit 2: main CB (Phase 1+2) → computeQueue, wait timelineSemaphore >= veSignalValue, signal timelineSemaphore
        uint64_t mainSignalValue = veSignalValue + 1;
        {
          uint64_t mainWaitValue = veSignalValue;
          VkPipelineStageFlags mainWaitStage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

          VkTimelineSemaphoreSubmitInfo mainTimelineInfo = {};
          mainTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          mainTimelineInfo.waitSemaphoreValueCount = 1;
          mainTimelineInfo.pWaitSemaphoreValues = &mainWaitValue;
          mainTimelineInfo.signalSemaphoreValueCount = 1;
          mainTimelineInfo.pSignalSemaphoreValues = &mainSignalValue;

          VkSubmitInfo mainSubmit = {};
          mainSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          mainSubmit.pNext = &mainTimelineInfo;
          mainSubmit.waitSemaphoreCount = 1;
          mainSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          mainSubmit.pWaitDstStageMask = &mainWaitStage;
          mainSubmit.commandBufferCount = 1;
          mainSubmit.pCommandBuffers = &frame.res.commandBuffer;
          mainSubmit.signalSemaphoreCount = 1;
          mainSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getComputeQueue(), 1, &mainSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Main queue submit failed: %d", (int)vr);
            m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
            m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
            return UINT32_MAX;
          }
          GPU_LOG_DEBUG("[TripleBuffer] Main CB submitted (waits VE ≥ %llu), timelineSemaphore → %llu",
                        (unsigned long long)veSignalValue, (unsigned long long)mainSignalValue);
        }

        // Submit 3: phase3 CB → computeQueue, wait timelineSemaphore >= mainSignalValue AND semAuxDone >= auxSignalValue
        uint64_t phase3SignalValue = mainSignalValue + 1;
        {
          uint64_t waitValues[2] = { mainSignalValue, auxSignalValue };
          VkSemaphore waitSemas[2] = { frame.timelineSemaphore, frame.semAuxDone };
          VkPipelineStageFlags waitStages[2] = { VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT };

          VkTimelineSemaphoreSubmitInfo p3TimelineInfo = {};
          p3TimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          p3TimelineInfo.waitSemaphoreValueCount = 2;
          p3TimelineInfo.pWaitSemaphoreValues = waitValues;
          p3TimelineInfo.signalSemaphoreValueCount = 1;
          p3TimelineInfo.pSignalSemaphoreValues = &phase3SignalValue;

          VkSubmitInfo p3Submit = {};
          p3Submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          p3Submit.pNext = &p3TimelineInfo;
          p3Submit.waitSemaphoreCount = 2;
          p3Submit.pWaitSemaphores = waitSemas;
          p3Submit.pWaitDstStageMask = waitStages;
          p3Submit.commandBufferCount = 1;
          p3Submit.pCommandBuffers = &frame.commandBufferPhase3;
          p3Submit.signalSemaphoreCount = 1;
          p3Submit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getComputeQueue(), 1, &p3Submit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Phase3 queue submit failed: %d", (int)vr);
            m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
            m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
            return UINT32_MAX;
          }
          GPU_LOG_DEBUG("[TripleBuffer] Phase3 CB submitted, waits timelineSemaphore ≥ %llu && semAuxDone ≥ %llu",
                        (unsigned long long)mainSignalValue, (unsigned long long)auxSignalValue);
        }

        // Transfer Queue (if needed): waits for timelineSemaphore >= phase3SignalValue
        uint64_t computeDoneValue = phase3SignalValue;

        if (m_frameRing.useTransferQueue() && frame.transferCommandBuffer != VK_NULL_HANDLE &&
            frame.transferCommandPool != VK_NULL_HANDLE)
        {
          uint64_t transferSignalValue = phase3SignalValue + 1;
          VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

          VkTimelineSemaphoreSubmitInfo transferTimelineInfo = {};
          transferTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          transferTimelineInfo.waitSemaphoreValueCount = 1;
          transferTimelineInfo.pWaitSemaphoreValues = &computeDoneValue;
          transferTimelineInfo.signalSemaphoreValueCount = 1;
          transferTimelineInfo.pSignalSemaphoreValues = &transferSignalValue;

          VkSubmitInfo transferSubmit = {};
          transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          transferSubmit.pNext = &transferTimelineInfo;
          transferSubmit.waitSemaphoreCount = 1;
          transferSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          transferSubmit.pWaitDstStageMask = &waitStage;
          transferSubmit.commandBufferCount = 1;
          transferSubmit.pCommandBuffers = &frame.transferCommandBuffer;
          transferSubmit.signalSemaphoreCount = 1;
          transferSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          VkResult tvr = vkQueueSubmit(core.getTransferQueue(), 1, &transferSubmit, VK_NULL_HANDLE);
          if (tvr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Transfer queue submit failed: %d", (int)tvr);
            frame.timelineValue = computeDoneValue;
            frame.transferFailed = true;
          }
          else
          {
            frame.timelineValue = transferSignalValue;
            frame.transferSubmitted = true;
          }
        }
        else
        {
          frame.timelineValue = computeDoneValue;
        }
      }
      else if (m_frameRing.useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
      {
        // Timeline Semaphore: Compute 完成后信号 value+1
        // Transfer Queue (如果有) 等待 value+1, 完成后信号 value+2
        uint64_t computeSignalValue = frame.timelineValue + 1;

        VkTimelineSemaphoreSubmitInfo timelineInfo = {};
        timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timelineInfo.signalSemaphoreValueCount = 1;
        timelineInfo.pSignalSemaphoreValues = &computeSignalValue;

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.pNext = &timelineInfo;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &frame.timelineSemaphore;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit (timeline) failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }

        if (m_frameRing.useTransferQueue() && frame.transferCommandBuffer != VK_NULL_HANDLE &&
            frame.transferCommandPool != VK_NULL_HANDLE)
        {
          // Transfer Queue: 等待 Compute 完成 (value+1), 然后执行 copy, 完成后信号 value+2
          uint64_t transferWaitValue = computeSignalValue;
          uint64_t transferSignalValue = computeSignalValue + 1;
          VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

          VkTimelineSemaphoreSubmitInfo transferTimelineInfo = {};
          transferTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          transferTimelineInfo.waitSemaphoreValueCount = 1;
          transferTimelineInfo.pWaitSemaphoreValues = &transferWaitValue;
          transferTimelineInfo.signalSemaphoreValueCount = 1;
          transferTimelineInfo.pSignalSemaphoreValues = &transferSignalValue;

          VkSubmitInfo transferSubmit = {};
          transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          transferSubmit.pNext = &transferTimelineInfo;
          transferSubmit.waitSemaphoreCount = 1;
          transferSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          transferSubmit.pWaitDstStageMask = &waitStage;
          transferSubmit.commandBufferCount = 1;
          transferSubmit.pCommandBuffers = &frame.transferCommandBuffer;
          transferSubmit.signalSemaphoreCount = 1;
          transferSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getTransferQueue(), 1, &transferSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Transfer queue submit failed: %d", (int)vr);
            // Transfer 失敗: staging buffer 不會收到 copy, 標記此幀數據不可用
            frame.timelineValue = computeSignalValue;
            frame.transferFailed = true;
          }
          else
          {
            frame.timelineValue = transferSignalValue;
            frame.transferSubmitted = true;
          }
        }
        else
        {
          // 无 Transfer Queue: value+1 就是最终值 (copy 在 compute CB 尾部)
          frame.timelineValue = computeSignalValue;
        }
      }
      else
      {
        // Fallback: 传统 Fence 模式
        vkResetFences(device, 1, &frame.res.fence);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, frame.res.fence);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          if (m_frameRing.restoreSignaledFrameFence(frame, device) != GpuResult::Success)
          {
            GPU_LOG_ERROR("[TripleBuffer] Failed to restore signaled fence after submit failure");
          }
          return UINT32_MAX;
        }
      }

      frame.submitted = true;
      m_frameRing.incFramesInFlight();

      // 推進到下一幀
      m_frameRing.setCurrentFrame((m_frameRing.currentFrame() + 1) % m_frameRing.frameCount());

      GPU_LOG_DEBUG("[TripleBuffer] Frame %u submitted (%zu sections), next=%u, inFlight=%u",
                    frameIdx, frame.totalSections, m_frameRing.currentFrame(), m_frameRing.framesInFlight());
      return frameIdx;
    }
    bool SectionGpuExecutor::uploadBeardifierData(
        uint32_t frameIndex,
        const void *rigids, uint32_t rigidCount,
        const void *junctions, uint32_t junctionCount)
    {
      if (!m_hasBeardifier || frameIndex >= MAX_FRAMES_IN_FLIGHT)
        return false;

      auto &frame = m_frameRing.frame(frameIndex);
      if (!frame.res.beardifierSSBO.isValid())
        return false;

      constexpr size_t HEADER_SIZE = 16;
      size_t rigidBytes = rigidCount * sizeof(BeardifierRigid);
      size_t junctionBytes = junctionCount * sizeof(BeardifierJunction);
      size_t totalSize = HEADER_SIZE + rigidBytes + junctionBytes;

      if (totalSize > frame.res.beardifierSSBO.size)
      {
        GPU_LOG_ERROR("[Beardifier] Data exceeds SSBO capacity: {} > {}", totalSize, frame.res.beardifierSSBO.size);
        return false;
      }

      std::vector<uint8_t> temp(totalSize);
      auto* hdr = reinterpret_cast<uint32_t*>(temp.data());
      hdr[0] = rigidCount; hdr[1] = junctionCount; hdr[2] = 0; hdr[3] = 0;
      if (rigids) std::memcpy(temp.data() + 16, rigids, rigidBytes);
      if (junctions) std::memcpy(temp.data() + 16 + rigidBytes, junctions, junctionBytes);
      return SectionTaskUploader::uploadBytes(frame.res.beardifierSSBO, temp.data(), totalSize) == GpuResult::Success;
    }




#endif // CRUST_USE_VULKAN

  } // namespace gpu
} // namespace crust
