#include "gpu/SectionCommandRecorder.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/SectionTaskUploader.h"

#include <chrono>

namespace crust
{
  namespace gpu
  {
    SectionFrameRing& SectionCommandRecorderView::frameRing() const
    {
      return *frameRingPtr;
    }

    VerticalExistenceGpuExecutor* SectionCommandRecorderView::veExecutor() const
    {
      return *veExecutorSlot;
    }

    GpuRegionCache2DPool* SectionCommandRecorderView::regionCache2dPool() const
    {
      return *regionCache2dPoolSlot;
    }

    std::unique_ptr<AquiferGridGpuExecutor>& SectionCommandRecorderView::aquiferGridExecutor() const
    {
      return *aquiferGridExecutorSlot;
    }

    std::unique_ptr<BiomeGpuExecutor>& SectionCommandRecorderView::biomeGpuExecutor() const
    {
      return *biomeGpuExecutorSlot;
    }

    SectionGpuExecutorConfig& SectionCommandRecorderView::config() const
    {
      return *configPtr;
    }

    WorldgenBufferLayout& SectionCommandRecorderView::layout() const
    {
      return *layoutPtr;
    }

    bool& SectionCommandRecorderView::enableBlockGenerationFlag() const
    {
      return *enableBlockGenerationPtr;
    }

    bool& SectionCommandRecorderView::hasBeardifier() const
    {
      return *hasBeardifierPtr;
    }

    bool& SectionCommandRecorderView::phase15Initialized() const
    {
      return *phase15InitializedPtr;
    }

    bool& SectionCommandRecorderView::phase25Initialized() const
    {
      return *phase25InitializedPtr;
    }

    VkPipeline& SectionCommandRecorderView::phase1InterpPipeline() const
    {
      return *phase1InterpPipelinePtr;
    }

    VkPipelineLayout& SectionCommandRecorderView::phase1InterpPipelineLayout() const
    {
      return *phase1InterpPipelineLayoutPtr;
    }

    VkPipeline& SectionCommandRecorderView::phase2Pipeline() const
    {
      return *phase2PipelinePtr;
    }

    VkPipelineLayout& SectionCommandRecorderView::phase2PipelineLayout() const
    {
      return *phase2PipelineLayoutPtr;
    }

    VkPipeline& SectionCommandRecorderView::phase2BeardifierPipeline() const
    {
      return *phase2BeardifierPipelinePtr;
    }

    VkPipelineLayout& SectionCommandRecorderView::phase2BeardifierPipelineLayout() const
    {
      return *phase2BeardifierPipelineLayoutPtr;
    }

    VkPipeline& SectionCommandRecorderView::phase3Pipeline() const
    {
      return *phase3PipelinePtr;
    }

    VkPipelineLayout& SectionCommandRecorderView::phase3PipelineLayout() const
    {
      return *phase3PipelineLayoutPtr;
    }

    VkDescriptorSet& SectionCommandRecorderView::set1Descriptor() const
    {
      return *set1DescriptorPtr;
    }

#if CRUST_GPU_DEBUG_READBACK
    AquiferGridBuildResult& SectionCommandRecorderView::lastAquiferBuildResult() const
    {
      return *lastAquiferBuildResultPtr;
    }
#endif

    SectionCommandRecorder::SectionCommandRecorder(SectionCommandRecorderView view)
        : m_exec(view)
    {
    }

    GpuResult SectionCommandRecorder::recordFrameCommands(
        uint32_t frameIndex,
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        bool isBeardifierBatch)
    {
      auto &core = VulkanCore::instance();
      auto &frame = m_exec.frameRing().frame(frameIndex);
      auto &res = frame.res;

      // --- 并行 dispatch 检测 (多 queue + timeline semaphore) ---
      bool useParallel = core.hasComputeQueue2()
                         && res.commandBufferAux != VK_NULL_HANDLE
                         && frame.commandBufferPhase3 != VK_NULL_HANDLE
                         && frame.commandBufferVE != VK_NULL_HANDLE
                         && frame.semAuxDone != VK_NULL_HANDLE
                         && m_exec.frameRing().useTimelineSemaphore()
                         && frame.timelineSemaphore != VK_NULL_HANDLE;

      // --- 录制 aux CB (Phase 2.5 + Phase 1.5, 并行 queue 提交) ---
      if (useParallel)
      {
        auto auxResult = recordAuxDispatch(res, columns, columnCount, &frame);
        if (auxResult != GpuResult::Success)
          return auxResult;
      }

      // --- 錄制主 Command Buffer (VE + Phase 1 + Phase 2) ---
      vkResetCommandBuffer(res.commandBuffer, 0);
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      if (vkBeginCommandBuffer(res.commandBuffer, &beginInfo) != VK_SUCCESS)
        return GpuResult::ErrorCommandBufferFailed;

      // ================================================================
      // VE Dispatch (在 Section phases 之前)
      // ================================================================
#if !CRUST_GPU_DEBUG_READBACK
      // 并行模式: VE 在独立 CB 中，用 timeline semaphore 同步
      if (useParallel && frame.commandBufferVE != VK_NULL_HANDLE &&
          frame.veRegionCount > 0 && m_exec.veExecutor() && m_exec.veExecutor()->isInitialized() &&
          frame.veClassifyDescSet != VK_NULL_HANDLE)
      {
        vkResetCommandBuffer(frame.commandBufferVE, 0);
        if (vkBeginCommandBuffer(frame.commandBufferVE, &beginInfo) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;

        vkCmdResetEvent(frame.commandBufferVE, frame.veCompleteEvent,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

        if (m_exec.regionCache2dPool() && m_exec.regionCache2dPool()->hasPendingSkipSamplingYInit())
          m_exec.regionCache2dPool()->flushPendingSkipSamplingYInit(frame.commandBufferVE);

        m_exec.veExecutor()->recordDispatch(
            frame.commandBufferVE,
            frame.veClassifyDescSet,
            frame.veRegionCount);

        vkCmdSetEvent(frame.commandBufferVE, frame.veCompleteEvent,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        if (vkEndCommandBuffer(frame.commandBufferVE) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;

        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE dispatch recorded (parallel VE CB, %zu regions)",
                      frameIndex, frame.veRegionCount);
      }
      else if (useParallel && frame.commandBufferVE != VK_NULL_HANDLE)
      {
        // 并行模式无 VE 数据: 记录一个空 CB 以正常触发 timeline 信号
        vkResetCommandBuffer(frame.commandBufferVE, 0);
        if (vkBeginCommandBuffer(frame.commandBufferVE, &beginInfo) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;
        if (vkEndCommandBuffer(frame.commandBufferVE) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;
      }
      else if (!useParallel && frame.veRegionCount > 0 && m_exec.veExecutor() && m_exec.veExecutor()->isInitialized() &&
               frame.veClassifyDescSet != VK_NULL_HANDLE)
      {
        // 串行模式: VE 在主 CB 中, 用 VkEvent 同步
        vkCmdResetEvent(res.commandBuffer, frame.veCompleteEvent,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

        if (m_exec.regionCache2dPool() && m_exec.regionCache2dPool()->hasPendingSkipSamplingYInit())
        {
          m_exec.regionCache2dPool()->flushPendingSkipSamplingYInit(res.commandBuffer);
        }

        m_exec.veExecutor()->recordDispatch(
            res.commandBuffer,
            frame.veClassifyDescSet,
            frame.veRegionCount);

        vkCmdSetEvent(res.commandBuffer, frame.veCompleteEvent,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE dispatch recorded (%zu regions)",
                      frameIndex, frame.veRegionCount);
      }
#endif

      // 錄制 Phase 1/1.5/2/2.5 (復用舊邏輯)
#if !CRUST_GPU_DEBUG_READBACK
      // SkipSamplingY 刷新: 只在沒有 VE dispatch 時才在這裡刷新
      // (如果有 VE dispatch，已在上面的 VE 區塊中刷新了)
      if (frame.veRegionCount == 0 &&
          m_exec.regionCache2dPool() && m_exec.regionCache2dPool()->hasPendingSkipSamplingYInit())
        m_exec.regionCache2dPool()->flushPendingSkipSamplingYInit(res.commandBuffer);

      // VE → Section 同步: 等待 VE 寫入 Region Pool SSBO 完成
      if (frame.veRegionCount > 0 && frame.veCompleteEvent != VK_NULL_HANDLE)
      {
        // 同一 Command Buffer 內的 VE dispatch → Section Phase 1 同步
        VkMemoryBarrier veBarrier = {};
        veBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        veBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        veBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdWaitEvents(res.commandBuffer, 1, &frame.veCompleteEvent,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        1, &veBarrier, 0, nullptr, 0, nullptr);
        GPU_LOG_DEBUG("[TripleBuffer] VE→Section VkEvent wait inserted");
      }
      if (frame.needsCrossFrameVESync)
      {
        // 跨幀 VE 同步: 確保先前提交到同一 Queue 的 VE Region Pool 寫入可見
        // 使用 Buffer Barrier 精確定位 Region Pool SSBO，避免全管線等待
        if (m_exec.regionCache2dPool() && m_exec.regionCache2dPool()->isInitialized())
        {
          VkBufferMemoryBarrier regionPoolBarrier = {};
          regionPoolBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          regionPoolBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          regionPoolBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
          regionPoolBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          regionPoolBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          regionPoolBarrier.buffer = m_exec.regionCache2dPool()->getBuffer();
          regionPoolBarrier.offset = 0;
          regionPoolBarrier.size = static_cast<VkDeviceSize>(m_exec.regionCache2dPool()->getBufferSize());
          vkCmdPipelineBarrier(res.commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 0, nullptr, 1, &regionPoolBarrier, 0, nullptr);
        }
        else
        {
          // Fallback: 全局 memory barrier
          VkMemoryBarrier crossFrameBarrier = {};
          crossFrameBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
          crossFrameBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          crossFrameBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
          vkCmdPipelineBarrier(res.commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &crossFrameBarrier, 0, nullptr, 0, nullptr);
        }
        GPU_LOG_DEBUG("[TripleBuffer] Cross-frame VE barrier inserted (region pool targeted)");
      }
#endif

      auto phaseResult = executeTwoPhaseDispatch(res, columns, columnCount, isBeardifierBatch, &frame, useParallel);
      if (phaseResult != GpuResult::Success)
      {
        return phaseResult;
      }

      // --- 录制 Phase 3 + Copy ---
      if (useParallel)
      {
        // 并行模式: 结束主 CB，用独立 phase3 CB
        if (vkEndCommandBuffer(res.commandBuffer) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;

        vkResetCommandBuffer(frame.commandBufferPhase3, 0);
        if (vkBeginCommandBuffer(frame.commandBufferPhase3, &beginInfo) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;

        GpuResult p3Result = recordPhase3AndCopy(frame.commandBufferPhase3, frame, res);
        if (p3Result != GpuResult::Success)
          return p3Result;

        if (vkEndCommandBuffer(frame.commandBufferPhase3) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;
      }
      else
      {
        // 串行模式: Phase 3 继续在主 CB 中
        GpuResult p3Result = recordPhase3AndCopy(res.commandBuffer, frame, res);
        if (p3Result != GpuResult::Success)
          return p3Result;

        if (vkEndCommandBuffer(res.commandBuffer) != VK_SUCCESS)
          return GpuResult::ErrorCommandBufferFailed;
      }

      return GpuResult::Success;
    }

    // ========================================================================
    // recordTransferCommands: Transfer Queue 異步拷貝 (P1 優化)
    // ========================================================================
    GpuResult SectionCommandRecorder::recordTransferCommands(uint32_t frameIndex)
    {
      if (frameIndex >= m_exec.frameRing().frameCount())
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_exec.frameRing().frame(frameIndex);
      auto &core = VulkanCore::instance();

      if (frame.transferCommandBuffer == VK_NULL_HANDLE)
        return GpuResult::ErrorCommandBufferFailed;

      uint32_t computeFamily = core.getQueueFamilyIndices().computeFamily.value();
      uint32_t transferFamily = core.getQueueFamilyIndices().transferFamily.value();

      vkResetCommandBuffer(frame.transferCommandBuffer, 0);

      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      VkResult vr = vkBeginCommandBuffer(frame.transferCommandBuffer, &beginInfo);
      if (vr != VK_SUCCESS)
        return GpuResult::ErrorCommandBufferFailed;

      // Queue ownership acquire barriers (Transfer Queue 接收 Compute Queue 释放的 buffer)
      std::vector<VkBufferMemoryBarrier> acquireBarriers;
      if (m_exec.enableBlockGenerationFlag() && frame.res.blockOutputSSBO.isValid())
      {
        VkBufferMemoryBarrier b = {};
        b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex = computeFamily;
        b.dstQueueFamilyIndex = transferFamily;
        b.buffer = frame.res.blockOutputSSBO.buffer;
        b.offset = 0;
        b.size = VK_WHOLE_SIZE;
        acquireBarriers.push_back(b);
      }
      if (m_exec.biomeGpuExecutor() && m_exec.biomeGpuExecutor()->isInitialized() && frame.biomeOutputSSBO.isValid())
      {
        VkBufferMemoryBarrier b = {};
        b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        b.srcAccessMask = 0;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.srcQueueFamilyIndex = computeFamily;
        b.dstQueueFamilyIndex = transferFamily;
        b.buffer = frame.biomeOutputSSBO.buffer;
        b.offset = 0;
        b.size = VK_WHOLE_SIZE;
        acquireBarriers.push_back(b);
      }
      if (!acquireBarriers.empty())
      {
        vkCmdPipelineBarrier(frame.transferCommandBuffer,
                             VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, (uint32_t)acquireBarriers.size(), acquireBarriers.data(), 0, nullptr);
      }

      // Block Output → Staging
      if (m_exec.enableBlockGenerationFlag() && frame.res.blockOutputSSBO.isValid() && frame.blockStagingBuffer.isValid())
      {
        VkBufferCopy region = {};
        region.size = frame.res.blockOutputSSBO.size;
        vkCmdCopyBuffer(frame.transferCommandBuffer,
                        frame.res.blockOutputSSBO.buffer, frame.blockStagingBuffer.buffer,
                        1, &region);
      }

      // Biome Output → Staging
      if (frame.biomeOutputSSBO.isValid() && frame.biomeStagingBuffer.isValid())
      {
        VkBufferCopy region = {};
        region.size = frame.biomeOutputSSBO.size;
        vkCmdCopyBuffer(frame.transferCommandBuffer,
                        frame.biomeOutputSSBO.buffer, frame.biomeStagingBuffer.buffer,
                        1, &region);
      }

      vkEndCommandBuffer(frame.transferCommandBuffer);
      return GpuResult::Success;
    }

    GpuResult SectionCommandRecorder::executeTwoPhaseDispatch(
        MutableGpuResources &res,
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        bool isBeardifierBatch,
        FrameContext *frameContext,
        bool skipAuxPhases)
    {

      // NOTE: Phase 1 Cache2D 已移至 VE 阶段
      // 这里只执行 Phase 1 Interp (如果有 Interpolated 节点) - 扁平化架构

      auto &core = VulkanCore::instance();

      // ========================================================================
      // 預構建 FlatTaskResult (供 Phase 1.5 Biome 和 Phase 2 使用)
      // 在執行任何 dispatch 之前構建，確保 biome tasks 可用
      // ========================================================================
      {
        FlatTaskBuilder builder;
        FlatTaskBuilderConfig config;
        config.minWorldY = m_exec.config().minWorldY;
        config.worldHeight = m_exec.config().worldHeight;
        config.cellWidth = m_exec.config().densityCellWidth;
        config.cellHeight = m_exec.config().densityCellHeight;
        config.interpNodeCount = m_exec.config().interpolatedNodeCount;
        config.maxWorldY = m_exec.config().maxWorldY;
        config.seaLevel = m_exec.config().seaLevel;
        config.layout = m_exec.layout();
        builder.setConfig(config);
        res.flatTaskResult = builder.build(columns, columnCount, m_exec.regionCache2dPool());
      }

      // ========================================================================
      // 並行 Phase 組 (reordered): Phase 2.5 → Phase 1.5 → Phase 1
      //
      // Phase 2.5 和 Phase 1.5 不需要等 Phase 1，挪到前面讓主路徑 1→2→3
      // 連續跑不被打斷。三組都只讀 RegionCache2DPool，彼此無數據依賴。
      // ========================================================================

      if (!skipAuxPhases)
      {
      // --------------------------------------------------------------------
      // Phase 2.5: Aquifer Grid
      // 只讀 RegionCache2DPool，輸出到 AquiferGrid SSBO
      // Phase 3 需要讀取此輸出
      // --------------------------------------------------------------------
      AquiferGridBuildResult aquiferBuildResult;
      if (m_exec.phase25Initialized() && m_exec.aquiferGridExecutor() && m_exec.aquiferGridExecutor()->isInitialized())
      {
        aquiferBuildResult = m_exec.aquiferGridExecutor()->buildTasks(columns, columnCount, m_exec.regionCache2dPool());
        if (!aquiferBuildResult.success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2.5 Aquifer Grid task build failed");
          return GpuResult::ErrorInvalidParameter;
        }

        if (aquiferBuildResult.success && aquiferBuildResult.totalGridPoints > 0)
        {
          GpuResult phase25Result = frameContext
              ? m_exec.aquiferGridExecutor()->executeWithResources(
                    aquiferBuildResult,
                    res.commandBuffer,
                    frameContext->aquiferTaskSSBO,
                    frameContext->aquiferPrefixSumSSBO,
                    frameContext->aquiferOutputSSBO,
                    frameContext->aquiferIndirectSSBO,
                    frameContext->aquiferDescriptor)
              : m_exec.aquiferGridExecutor()->execute(aquiferBuildResult, res.commandBuffer);
          if (phase25Result != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2.5 Aquifer Grid execution failed");
            return phase25Result;
          }
          else
          {
            GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2.5 Aquifer Grid dispatched: %zu tasks, %u grid points",
                          aquiferBuildResult.tasks.size(), aquiferBuildResult.totalGridPoints);
#if CRUST_GPU_DEBUG_READBACK
            m_exec.lastAquiferBuildResult() = aquiferBuildResult;
#endif

#if !CRUST_GPU_DEBUG_READBACK
            // Production 模式: 設置 VkEvent 供 Phase 3 等待 Aquifer Grid 完成
            if (res.phase25CompleteEvent != VK_NULL_HANDLE)
            {
              vkCmdSetEvent(res.commandBuffer, res.phase25CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
#endif
          }
        }
      }

      // --------------------------------------------------------------------
      // Phase 1.5: Biome 計算
      // 只讀 RegionCache2DPool，輸出到 BiomeOutput SSBO
      // Phase 3 可選擇讀取此輸出
      // --------------------------------------------------------------------
      if (m_exec.phase15Initialized() && m_exec.biomeGpuExecutor() && m_exec.biomeGpuExecutor()->isInitialized())
      {
        if (res.flatTaskResult.totalBiomeQuarts > 0)
        {
          GpuResult uploadResult = frameContext
              ? m_exec.biomeGpuExecutor()->uploadTasksTo(
                    res.flatTaskResult,
                    frameContext->biomeTaskSSBO,
                    frameContext->biomePrefixSumSSBO,
                    frameContext->biomeColumnInfoSSBO,
                    frameContext->biomeGlobalConfigUBO,
                    frameContext->biomeIndirectBuffer)
              : m_exec.biomeGpuExecutor()->uploadTasks(res.flatTaskResult);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome upload failed");
            return uploadResult;
          }
          else
          {
            GpuResult phase15Result = frameContext
                ? m_exec.biomeGpuExecutor()->executeWithResources(
                      res.flatTaskResult,
                      res.commandBuffer,
                      m_exec.regionCache2dPool(),
                      frameContext->biomeDescriptor,
                      frameContext->biomeIndirectBuffer)
                : m_exec.biomeGpuExecutor()->execute(res.flatTaskResult, res.commandBuffer, m_exec.regionCache2dPool());
            if (phase15Result != GpuResult::Success)
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome execution failed");
              return phase15Result;
            }
            else
            {
              GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 1.5 Biome dispatched: %zu tasks, %u quarts",
                            res.flatTaskResult.biomeTasks.size(), res.flatTaskResult.totalBiomeQuarts);
            }
          }
        }
      }
      } // if (!skipAuxPhases)

      // ========================================================================
      // Phase 1 Interp: 扁平化架构 - 使用 FlatTaskBuilder
      // ========================================================================

      if (m_exec.phase1InterpPipeline() != VK_NULL_HANDLE && res.interpCacheSSBO.isValid())
      {
        const auto &buildResult = res.flatTaskResult;

        if (!buildResult.success || buildResult.totalSpatialPoints == 0)
        {
          GPU_LOG_WARN("[SectionGpuExecutor] No valid tasks for Phase 1 Interp: {}",
                       buildResult.errorMessage ? buildResult.errorMessage : "no points");
        }
        else
        {
          // 上传任务数据到 GPU
          // 1. Task SSBO
          {
            size_t taskDataSize = buildResult.interpTasks.size() * COLUMN_INTERP_TASK_SIZE;
            GpuResult uploadResult = SectionTaskUploader::uploadBytes(res.phase1TaskSSBO, buildResult.interpTasks.data(), taskDataSize);
            if (uploadResult != GpuResult::Success)
              return uploadResult;
          }

          // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
          {
            GpuResult uploadResult = SectionTaskUploader::uploadPrefixSum(res.phase1PrefixSumSSBO,
                                                                          buildResult.columnCount,
                                                                          buildResult.totalSpatialPoints,
                                                                          buildResult.interpPrefixSum.data(),
                                                                          buildResult.interpPrefixSum.size());
            if (uploadResult != GpuResult::Success)
              return uploadResult;
          }

          // 3. Indirect Dispatch 缓冲
          {
            GpuResult uploadResult = SectionTaskUploader::uploadIndirectDispatch(res.phase1IndirectBuffer,
                                                                                buildResult.interpDispatch.groupCountX,
                                                                                buildResult.interpDispatch.groupCountY,
                                                                                buildResult.interpDispatch.groupCountZ);
            if (uploadResult != GpuResult::Success)
              return uploadResult;

            GPU_LOG_DEBUG("[Phase1Interp] Indirect dispatch: {} spatial points -> {} groups",
                          buildResult.totalSpatialPoints, buildResult.interpDispatch.groupCountX);
          }

          // 4. GlobalConfig UBO (與 shader 中的 GlobalConfig UBO 一致)
          {
            void *mapped = ResourceSystem::instance().mapBuffer(res.phase1GlobalConfigUBO);
            if (mapped)
            {
              // 結構與 worldgen/common/phase1/bindings.glsl.in 中的定義一致:
              // layout(std140, set = 0, binding = 4) uniform GlobalConfig {
              //     uint cellWidth;          // Cell 宽度 (4, 8, 12, 16)
              //     uint cellHeight;         // Cell 高度 (4, 8, 12, 16)
              //     uint cellCountXZ;        // 16 / cellWidth
              //     uint interpNodeCount;    // Interpolated 节点数量
              //     uint totalFloatsPerSlot; // Cache2D: (fixedCount + customCount) * 16
              //     uint fixedNoiseCount;    // Cache2D 固定噪声数量 (11)
              //     uint _pad0, _pad1;
              // } uGlobalConfig;
              struct GlobalConfigUBO
              {
                uint32_t cellWidth;
                uint32_t cellHeight;
                uint32_t cellCountXZ;
                uint32_t interpNodeCount;
                uint32_t totalFloatsPerSlot;
                uint32_t fixedNoiseCount;
                uint32_t _pad0, _pad1;
              };

              auto *cfg = static_cast<GlobalConfigUBO *>(mapped);
              cfg->cellWidth = m_exec.config().densityCellWidth;
              cfg->cellHeight = m_exec.config().densityCellHeight;
              cfg->cellCountXZ = 16 / m_exec.config().densityCellWidth;
              cfg->interpNodeCount = buildResult.interpTasks.empty() ? 0
                                                                     : buildResult.interpTasks[0].interpNodeCount;

              // Cache2D 配置: 固定 11 + 自定義數量
              // 每噪聲 16 個採樣點 (4×4 網格), 邊界點從相鄰 Chunk 讀取
              constexpr uint32_t FIXED_NOISE_COUNT = 11;
              uint32_t customNoiseCount = m_exec.config().customCache2dCount;
              cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 16;
              cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
              cfg->_pad0 = 0;
              cfg->_pad1 = 0;
              ResourceSystem::instance().unmapBuffer(res.phase1GlobalConfigUBO);
            }
          }

          // 5. ColumnInfo SSBO (供 Phase 2 使用)
          {
            size_t columnInfoSize = buildResult.columnInfos.size() * COLUMN_INFO_SIZE;
            GpuResult uploadResult = SectionTaskUploader::uploadBytes(res.columnInfoSSBO, buildResult.columnInfos.data(), columnInfoSize);
            if (uploadResult != GpuResult::Success)
              return uploadResult;

#if CRUST_GPU_DEBUG_READBACK
            // 驗證上傳的數據
            if (!buildResult.columnInfos.empty())
            {
              const auto &firstCol = buildResult.columnInfos[0];
              GPU_LOG_INFO("[SectionGpuExecutor] ColumnInfo[0] uploaded: "
                           "currentChunkX={}, currentChunkZ={}, "
                           "regionSlots[0]={}, regionSlots[4]={}",
                           firstCol.regionParams.currentChunkX,
                           firstCol.regionParams.currentChunkZ,
                           firstCol.regionParams.regionSlots[0],
                           firstCol.regionParams.regionSlots[4]);
            }
#endif
          }

          // 绑定 Phase 1 Interp Pipeline 和 Descriptor Sets
          vkCmdBindPipeline(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_exec.phase1InterpPipeline());
          VkDescriptorSet phase1InterpSets[2] = {res.phase1InterpDescriptor, m_exec.set1Descriptor()};
          vkCmdBindDescriptorSets(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  m_exec.phase1InterpPipelineLayout(), 0, 2, phase1InterpSets, 0, nullptr);

          // 使用 Indirect Dispatch
          vkCmdDispatchIndirect(res.commandBuffer, res.phase1IndirectBuffer.buffer,
                               frameContext ? frameContext->phase1IndirectOff : 0);

#if !CRUST_GPU_DEBUG_READBACK
          // Production 模式: 設置 VkEvent 供 Phase 2 使用 WaitEvents 同步
          // Phase 1.5 和 Phase 2.5 已在 Phase 1 之前 dispatch，無需等待
          if (res.phase1CompleteEvent != VK_NULL_HANDLE)
          {
            vkCmdSetEvent(res.commandBuffer, res.phase1CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
          }
#endif

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 1 Interp (flat) dispatched: {} tasks, {} spatial points ({} total corners)",
                        buildResult.interpTasks.size(), buildResult.totalSpatialPoints, buildResult.totalCorners);
        }
      }

      // ========================================================================
      // Phase 分段提交控制 (僅用於調試)
      // CRUST_GPU_DEBUG_READBACK=1: 分段提交等待，便於 debug
      // CRUST_GPU_DEBUG_READBACK=0: 串聯執行，性能最優
      // ========================================================================
#if CRUST_GPU_DEBUG_READBACK
      constexpr bool DEBUG_SEPARATE_PHASES = true;
#else
      constexpr bool DEBUG_SEPARATE_PHASES = false;
#endif
      VkDevice device = core.getDevice();

      auto submitAndWaitPhaseInternal = [&](const char *phaseName) -> GpuResult
      {
        vkEndCommandBuffer(res.commandBuffer);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &res.commandBuffer;

        auto startTime = std::chrono::high_resolution_clock::now();

        VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, res.fence);
        if (submitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s submit failed: VkResult = %d", phaseName, static_cast<int>(submitResult));
          return GpuResult::ErrorSubmitFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] %s: Submitted, waiting for fence...", phaseName);

        // 等待最多 5 秒
        constexpr uint64_t TIMEOUT_NS = 5000000000ULL;
        VkResult waitResult = vkWaitForFences(device, 1, &res.fence, VK_TRUE, TIMEOUT_NS);

        auto endTime = std::chrono::high_resolution_clock::now();
        double elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();

        if (waitResult == VK_TIMEOUT)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s: TIMEOUT after %.1f ms!", phaseName, elapsedMs);
          waitResult = vkWaitForFences(device, 1, &res.fence, VK_TRUE, UINT64_MAX);
          endTime = std::chrono::high_resolution_clock::now();
          elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
          GPU_LOG_ERROR("[SectionGpuExecutor] %s: Finally completed after %.1f ms", phaseName, elapsedMs);
        }

        if (waitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s fence failed: VkResult = %d", phaseName, static_cast<int>(waitResult));
          return GpuResult::ErrorDeviceLost;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] %s: Completed in %.2f ms", phaseName, elapsedMs);

        // 重置 fence 和 command buffer
        vkResetFences(device, 1, &res.fence);
        vkResetCommandBuffer(res.commandBuffer, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(res.commandBuffer, &beginInfo);

        return GpuResult::Success;
      };

      if (DEBUG_SEPARATE_PHASES && m_exec.phase1InterpPipeline() != VK_NULL_HANDLE)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp recorded, submitting separately...");
        auto result = submitAndWaitPhaseInternal("Phase 1 Interp");
        if (result != GpuResult::Success)
        {
          return result;
        }
      }

      // ========================================================================
      // Buffer Memory Barrier: Phase 1 InterpCache → Phase 2 Density
      //
      // 重要: 使用 Buffer Memory Barrier 而非全局 Memory Barrier
      // 這樣 Phase 1.5 (Biome) 和 Phase 2.5 (Aquifer Grid) 可以與 Phase 2 並行執行!
      //
      // 依賴關係:
      //   Phase 1 (InterpCache) ──▶ Phase 2 (Density)
      //   Phase 1.5 (Biome)     ──▶ Phase 3 (獨立輸出，不阻塞 Phase 2)
      //   Phase 2.5 (Aquifer)   ──▶ Phase 3 (獨立輸出，不阻塞 Phase 2)
      // ========================================================================
      if (res.interpCacheSSBO.isValid())
      {
        VkBufferMemoryBarrier interpBarrier = {};
        interpBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        interpBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        interpBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        interpBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        interpBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        interpBarrier.buffer = res.interpCacheSSBO.buffer;
        interpBarrier.offset = 0;
        interpBarrier.size = VK_WHOLE_SIZE;

#if !CRUST_GPU_DEBUG_READBACK
        // Production 模式: 使用 VkEvent + WaitEvents
        // 只等待 Phase 1 完成，不阻塞 Phase 1.5 和 Phase 2.5 的並行執行
        if (res.phase1CompleteEvent != VK_NULL_HANDLE)
        {
          vkCmdWaitEvents(
              res.commandBuffer,
              1, &res.phase1CompleteEvent,       // 只等待 Phase 1 完成事件
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 1 寫入完成
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 2 讀取開始
              0, nullptr,                           // 無全局 Memory Barrier
              1, &interpBarrier,                    // InterpCache Buffer Memory Barrier
              0, nullptr);

          GPU_LOG_DEBUG("[SectionGpuExecutor] VkEvent WaitEvents: InterpCache (Phase 1 → Phase 2)");
        }
        else
        {
          // Fallback: 如果 Event 未創建，使用 Pipeline Barrier
          vkCmdPipelineBarrier(
              res.commandBuffer,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
              0,
              0, nullptr,
              1, &interpBarrier,
              0, nullptr);
        }
#else
        // Debug 模式: 使用 Pipeline Barrier (等待所有 compute shader，便於調試)
        vkCmdPipelineBarrier(
            res.commandBuffer,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 1 寫入完成
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 2 讀取開始
            0,
            0, nullptr,        // 無全局 Memory Barrier
            1, &interpBarrier, // 只等待 InterpCache SSBO
            0, nullptr);

        GPU_LOG_DEBUG("[SectionGpuExecutor] Buffer Barrier: InterpCache (Phase 1 → Phase 2)");
#endif
      }

      // ========================================================================
      // Phase 2: Density 計算 (依賴 Phase 1 InterpCache)
      //
      // 對每個方塊位置 (4096) 計算完整 IR 樹，
      // Interpolated 節點從 InterpCache 做三線性插值。
      // 注意: Phase 1.5 和 Phase 2.5 可以與 Phase 2 並行執行!
      //
      // 依賴: Phase 1 (InterpCache) → Phase 2
      // 輸出: DensityOutput SSBO → Phase 3
      // ========================================================================

      // 验证 Phase 2 资源
      if (m_exec.phase2Pipeline() == VK_NULL_HANDLE)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2 pipeline not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 注意: res.flatTaskResult 已在函數開頭預構建

      if (!res.flatTaskResult.success || res.flatTaskResult.densityTasks.empty())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No valid tasks for Phase 2: {}",
                     res.flatTaskResult.errorMessage ? res.flatTaskResult.errorMessage : "no density tasks");
      }
      else
      {
        // 上传 Phase 2 任务数据到 GPU
        // 1. Task SSBO (SectionDensityTask[])
        {
          size_t taskDataSize = res.flatTaskResult.densityTasks.size() * SECTION_DENSITY_TASK_SIZE;
          GpuResult uploadResult = SectionTaskUploader::uploadBytes(res.phase2TaskSSBO, res.flatTaskResult.densityTasks.data(), taskDataSize);
          if (uploadResult != GpuResult::Success)
            return uploadResult;
        }

        // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
        {
          GpuResult uploadResult = SectionTaskUploader::uploadPrefixSum(res.phase2PrefixSumSSBO,
                                                                        static_cast<uint32_t>(res.flatTaskResult.densityTasks.size()),
                                                                        res.flatTaskResult.totalBlocks,
                                                                        res.flatTaskResult.densityPrefixSum.data(),
                                                                        res.flatTaskResult.densityPrefixSum.size());
          if (uploadResult != GpuResult::Success)
            return uploadResult;
        }

        // 3. Indirect Dispatch 缓冲
        {
          GpuResult uploadResult = SectionTaskUploader::uploadIndirectDispatch(res.phase2IndirectBuffer,
                                                                              res.flatTaskResult.densityDispatch.groupCountX,
                                                                              res.flatTaskResult.densityDispatch.groupCountY,
                                                                              res.flatTaskResult.densityDispatch.groupCountZ);
          if (uploadResult != GpuResult::Success)
            return uploadResult;

          GPU_LOG_DEBUG("[Phase2] Indirect dispatch: {} blocks -> {} groups",
                        res.flatTaskResult.totalBlocks, res.flatTaskResult.densityDispatch.groupCountX);
        }

        // 4. GlobalConfig UBO (Phase 2 专用配置)
        {
          void *mapped = ResourceSystem::instance().mapBuffer(res.phase2GlobalConfigUBO);
          if (mapped)
          {
            // 結構與 worldgen/common/phase2/bindings.glsl.in 中的 GlobalConfig 定義一致
            struct Phase2GlobalConfigUBO
            {
              uint32_t cellWidth;
              uint32_t cellHeight;
              uint32_t cellCountXZ;
              uint32_t interpNodeCount;
              uint32_t pointsX;
              uint32_t pointsY;
              uint32_t pointsZ;
              uint32_t totalPoints;
              uint32_t totalFloatsPerSlot;
              uint32_t fixedNoiseCount;
              uint32_t _pad0, _pad1;
            };

            auto *cfg = static_cast<Phase2GlobalConfigUBO *>(mapped);
            uint32_t cellWidth = m_exec.config().densityCellWidth;
            uint32_t cellHeight = m_exec.config().densityCellHeight;
            uint32_t cellCountXZ = 16 / cellWidth;

            cfg->cellWidth = cellWidth;
            cfg->cellHeight = cellHeight;
            cfg->cellCountXZ = cellCountXZ;
            cfg->interpNodeCount = m_exec.config().interpolatedNodeCount;

            // Per-block 模式: 16×16×16 = 4096 per Section
            cfg->pointsX = 16;
            cfg->pointsY = 16;
            cfg->pointsZ = 16;
            cfg->totalPoints = m_exec.layout().blocksPerSection;

            // Cache2D 配置
            // 每噪聲 16 個採樣點 (4×4 網格), 邊界點從相鄰 Chunk 讀取
            constexpr uint32_t FIXED_NOISE_COUNT = 11;
            uint32_t customNoiseCount = m_exec.config().customCache2dCount;
            cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 16;
            cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
            cfg->_pad0 = 0;
            cfg->_pad1 = 0;
            ResourceSystem::instance().unmapBuffer(res.phase2GlobalConfigUBO);
          }
        }

        // 绑定 Phase 2 Pipeline 和 Descriptor Sets
        // 选择常规管线或 Beardifier 变体
        bool useBeardifier = isBeardifierBatch && m_exec.hasBeardifier()
                             && m_exec.phase2BeardifierPipeline() != VK_NULL_HANDLE;
        VkPipeline phase2Pipe = useBeardifier ? m_exec.phase2BeardifierPipeline() : m_exec.phase2Pipeline();
        VkPipelineLayout phase2Layout = useBeardifier ? m_exec.phase2BeardifierPipelineLayout() : m_exec.phase2PipelineLayout();

        vkCmdBindPipeline(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, phase2Pipe);
        // Set 0: Phase 2 扁平化任务资源
        vkCmdBindDescriptorSets(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                phase2Layout, 0, 1, &res.phase2Descriptor, 0, nullptr);
        // Set 1: 噪声数据
        vkCmdBindDescriptorSets(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                phase2Layout, 1, 1, &m_exec.set1Descriptor(), 0, nullptr);
        // Set 2: Beardifier 结构数据 (仅 Beardifier 变体)
        if (useBeardifier && res.beardifierDescriptor != VK_NULL_HANDLE)
        {
          vkCmdBindDescriptorSets(res.commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  phase2Layout, 2, 1, &res.beardifierDescriptor, 0, nullptr);
        }

        // 使用 Indirect Dispatch - 所有 Section 一次性分派
        vkCmdDispatchIndirect(res.commandBuffer, res.phase2IndirectBuffer.buffer,
                             frameContext ? frameContext->phase2IndirectOff : 0);

#if !CRUST_GPU_DEBUG_READBACK
        // Production 模式: 設置 VkEvent 供 Phase 3 等待
        if (res.phase2CompleteEvent != VK_NULL_HANDLE)
        {
          vkCmdSetEvent(res.commandBuffer, res.phase2CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
#endif

        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2 Density (flat) dispatched: {} tasks, {} blocks, {} groups",
                      res.flatTaskResult.densityTasks.size(), res.flatTaskResult.totalBlocks,
                      res.flatTaskResult.densityDispatch.groupCountX);
      }

      // DEBUG: 在 Phase 2 之后分段提交
      if (DEBUG_SEPARATE_PHASES)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Density recorded, submitting separately...");
        auto result = submitAndWaitPhaseInternal("Phase 2 Density");
        if (result != GpuResult::Success)
        {
          return result;
        }
      }

      return GpuResult::Success;
    }

    GpuResult SectionCommandRecorder::recordAuxDispatch(
        MutableGpuResources &res,
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        FrameContext *frameContext)
    {
      if (res.commandBufferAux == VK_NULL_HANDLE)
        return GpuResult::Success;

      vkResetCommandBuffer(res.commandBufferAux, 0);
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      if (vkBeginCommandBuffer(res.commandBufferAux, &beginInfo) != VK_SUCCESS)
        return GpuResult::ErrorCommandBufferFailed;

      // --------------------------------------------------------------------
      // Phase 2.5: Aquifer Grid
      // --------------------------------------------------------------------
      AquiferGridBuildResult aquiferBuildResult;
      if (m_exec.phase25Initialized() && m_exec.aquiferGridExecutor() && m_exec.aquiferGridExecutor()->isInitialized())
      {
        aquiferBuildResult = m_exec.aquiferGridExecutor()->buildTasks(columns, columnCount, m_exec.regionCache2dPool());
        if (!aquiferBuildResult.success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2.5 Aquifer Grid task build failed");
          vkEndCommandBuffer(res.commandBufferAux);
          return GpuResult::ErrorInvalidParameter;
        }

        if (aquiferBuildResult.success && aquiferBuildResult.totalGridPoints > 0)
        {
          GpuResult phase25Result = frameContext
              ? m_exec.aquiferGridExecutor()->executeWithResources(
                    aquiferBuildResult,
                    res.commandBufferAux,
                    frameContext->aquiferTaskSSBO,
                    frameContext->aquiferPrefixSumSSBO,
                    frameContext->aquiferOutputSSBO,
                    frameContext->aquiferIndirectSSBO,
                    frameContext->aquiferDescriptor)
              : m_exec.aquiferGridExecutor()->execute(aquiferBuildResult, res.commandBufferAux);
          if (phase25Result != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2.5 Aquifer Grid execution failed");
            vkEndCommandBuffer(res.commandBufferAux);
            return phase25Result;
          }
          else
          {
            GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2.5 Aquifer Grid dispatched (aux CB): %zu tasks, %u grid points",
                          aquiferBuildResult.tasks.size(), aquiferBuildResult.totalGridPoints);
#if CRUST_GPU_DEBUG_READBACK
            m_exec.lastAquiferBuildResult() = aquiferBuildResult;
#endif
          }
        }
      }

      // --------------------------------------------------------------------
      // Phase 1.5: Biome
      // --------------------------------------------------------------------
      if (m_exec.phase15Initialized() && m_exec.biomeGpuExecutor() && m_exec.biomeGpuExecutor()->isInitialized())
      {
        if (res.flatTaskResult.totalBiomeQuarts > 0)
        {
          GpuResult uploadResult = frameContext
              ? m_exec.biomeGpuExecutor()->uploadTasksTo(
                    res.flatTaskResult,
                    frameContext->biomeTaskSSBO,
                    frameContext->biomePrefixSumSSBO,
                    frameContext->biomeColumnInfoSSBO,
                    frameContext->biomeGlobalConfigUBO,
                    frameContext->biomeIndirectBuffer)
              : m_exec.biomeGpuExecutor()->uploadTasks(res.flatTaskResult);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome upload failed");
            vkEndCommandBuffer(res.commandBufferAux);
            return uploadResult;
          }
          else
          {
            GpuResult phase15Result = frameContext
                ? m_exec.biomeGpuExecutor()->executeWithResources(
                      res.flatTaskResult,
                      res.commandBufferAux,
                      m_exec.regionCache2dPool(),
                      frameContext->biomeDescriptor,
                      frameContext->biomeIndirectBuffer)
                : m_exec.biomeGpuExecutor()->execute(res.flatTaskResult, res.commandBufferAux, m_exec.regionCache2dPool());
            if (phase15Result != GpuResult::Success)
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome execution failed");
              vkEndCommandBuffer(res.commandBufferAux);
              return phase15Result;
            }
            else
            {
              GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 1.5 Biome dispatched (aux CB): %zu tasks, %u quarts",
                            res.flatTaskResult.biomeTasks.size(), res.flatTaskResult.totalBiomeQuarts);
            }
          }
        }
      }

      if (vkEndCommandBuffer(res.commandBufferAux) != VK_SUCCESS)
        return GpuResult::ErrorCommandBufferFailed;

      return GpuResult::Success;
    }

    GpuResult SectionCommandRecorder::recordPhase3AndCopy(
        VkCommandBuffer cb,
        FrameContext &frame,
        MutableGpuResources &res)
    {
      auto &core = VulkanCore::instance();

      // 錄制 Phase 3
      if (m_exec.enableBlockGenerationFlag() &&
          m_exec.phase3Pipeline() != VK_NULL_HANDLE && res.phase3TaskSSBO.isValid())
      {
        if (!res.flatTaskResult.blockGenTasks.empty())
        {
          GpuResult uploadResult = SectionTaskUploader::uploadVector(res.phase3TaskSSBO, res.flatTaskResult.blockGenTasks);
          if (uploadResult != GpuResult::Success)
            return uploadResult;
          uploadResult = SectionTaskUploader::uploadPrefixSum(res.phase3PrefixSumSSBO,
                                                              (uint32_t)res.flatTaskResult.blockGenTasks.size(),
                                                              res.flatTaskResult.totalBlockGenBlocks,
                                                              res.flatTaskResult.blockGenPrefixSum.data(),
                                                              res.flatTaskResult.blockGenPrefixSum.size());
          if (uploadResult != GpuResult::Success)
            return uploadResult;
          uploadResult = SectionTaskUploader::uploadIndirectDispatch(res.phase3IndirectBuffer,
                                                                     res.flatTaskResult.blockGenDispatch.groupCountX,
                                                                     res.flatTaskResult.blockGenDispatch.groupCountY,
                                                                     res.flatTaskResult.blockGenDispatch.groupCountZ);
          if (uploadResult != GpuResult::Success)
            return uploadResult;

          // Clear + Barrier + Dispatch
          vkCmdFillBuffer(cb, res.blockOutputSSBO.buffer, 0,
                          res.blockOutputSSBO.size, 0);

          VkMemoryBarrier fillBarrier = {};
          fillBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
          fillBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          fillBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
          vkCmdPipelineBarrier(cb,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &fillBarrier, 0, nullptr, 0, nullptr);

          // Phase 2→3 Barriers
          std::vector<VkBufferMemoryBarrier> p3Barriers;
          if (res.densityOutputSSBO.isValid())
          {
            VkBufferMemoryBarrier b = {};
            b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.buffer = res.densityOutputSSBO.buffer;
            b.offset = 0;
            b.size = VK_WHOLE_SIZE;
            p3Barriers.push_back(b);
          }
          if (m_exec.phase25Initialized() && m_exec.aquiferGridExecutor() && m_exec.aquiferGridExecutor()->isInitialized())
          {
            const auto &aqSSBO = frame.aquiferOutputSSBO;
            if (aqSSBO.isValid())
            {
              VkBufferMemoryBarrier b = {};
              b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
              b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
              b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
              b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.buffer = aqSSBO.buffer;
              b.offset = 0;
              b.size = VK_WHOLE_SIZE;
              p3Barriers.push_back(b);
            }
            if (m_exec.regionCache2dPool() && m_exec.regionCache2dPool()->isInitialized())
            {
              VkBufferMemoryBarrier b = {};
              b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
              b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
              b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
              b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.buffer = m_exec.regionCache2dPool()->getBuffer();
              b.offset = 0;
              b.size = static_cast<VkDeviceSize>(m_exec.regionCache2dPool()->getBufferSize());
              p3Barriers.push_back(b);
            }
          }
          if (!p3Barriers.empty())
          {
            vkCmdPipelineBarrier(cb,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 0, nullptr, (uint32_t)p3Barriers.size(), p3Barriers.data(), 0, nullptr);
          }

          // Dispatch Phase 3
          vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_exec.phase3Pipeline());
          VkDescriptorSet p3Sets[] = {res.phase3Descriptor, m_exec.set1Descriptor()};
          vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  m_exec.phase3PipelineLayout(), 0, 2, p3Sets, 0, nullptr);
          vkCmdDispatchIndirect(cb, res.phase3IndirectBuffer.buffer, frame.phase3IndirectOff);
        }
      }

      // --- vkCmdCopyBuffer: Block Output → Staging ---
      if (!m_exec.frameRing().useTransferQueue() &&
          m_exec.enableBlockGenerationFlag() && res.blockOutputSSBO.isValid() && frame.blockStagingBuffer.isValid())
      {
        VkBufferMemoryBarrier copyBarrier = {};
        copyBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        copyBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        copyBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        copyBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        copyBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        copyBarrier.buffer = res.blockOutputSSBO.buffer;
        copyBarrier.offset = 0;
        copyBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &copyBarrier, 0, nullptr);

        VkBufferCopy region = {};
        region.srcOffset = 0;
        region.dstOffset = 0;
        region.size = res.blockOutputSSBO.size;
        vkCmdCopyBuffer(cb,
                        res.blockOutputSSBO.buffer, frame.blockStagingBuffer.buffer,
                        1, &region);
      }

      // --- vkCmdCopyBuffer: Biome Output → Staging ---
      if (!m_exec.frameRing().useTransferQueue() &&
          m_exec.biomeGpuExecutor() && m_exec.biomeGpuExecutor()->isInitialized() &&
          frame.biomeOutputSSBO.isValid() && frame.biomeStagingBuffer.isValid())
      {
        VkBufferMemoryBarrier biomeBarrier = {};
        biomeBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        biomeBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        biomeBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        biomeBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        biomeBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        biomeBarrier.buffer = frame.biomeOutputSSBO.buffer;
        biomeBarrier.offset = 0;
        biomeBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(cb,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &biomeBarrier, 0, nullptr);

        VkBufferCopy biomeRegion = {};
        biomeRegion.srcOffset = 0;
        biomeRegion.dstOffset = 0;
        biomeRegion.size = frame.biomeOutputSSBO.size;
        vkCmdCopyBuffer(cb,
                        frame.biomeOutputSSBO.buffer, frame.biomeStagingBuffer.buffer,
                        1, &biomeRegion);
      }

      // Transfer Queue 模式: 插入 queue ownership release barrier
      if (m_exec.frameRing().useTransferQueue())
      {
        uint32_t computeFamily = core.getQueueFamilyIndices().computeFamily.value();
        uint32_t transferFamily = core.getQueueFamilyIndices().transferFamily.value();

        std::vector<VkBufferMemoryBarrier> releaseBarriers;
        if (m_exec.enableBlockGenerationFlag() && res.blockOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier b = {};
          b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          b.dstAccessMask = 0;
          b.srcQueueFamilyIndex = computeFamily;
          b.dstQueueFamilyIndex = transferFamily;
          b.buffer = res.blockOutputSSBO.buffer;
          b.offset = 0;
          b.size = VK_WHOLE_SIZE;
          releaseBarriers.push_back(b);
        }
        if (m_exec.biomeGpuExecutor() && m_exec.biomeGpuExecutor()->isInitialized() &&
            frame.biomeOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier b = {};
          b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          b.dstAccessMask = 0;
          b.srcQueueFamilyIndex = computeFamily;
          b.dstQueueFamilyIndex = transferFamily;
          b.buffer = frame.biomeOutputSSBO.buffer;
          b.offset = 0;
          b.size = VK_WHOLE_SIZE;
          releaseBarriers.push_back(b);
        }
        if (!releaseBarriers.empty())
        {
          vkCmdPipelineBarrier(cb,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                               0, 0, nullptr, (uint32_t)releaseBarriers.size(), releaseBarriers.data(), 0, nullptr);
        }
      }

      return GpuResult::Success;
    }


  } // namespace gpu
} // namespace crust
