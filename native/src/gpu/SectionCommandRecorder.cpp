#include "gpu/SectionGpuExecutor.h"

namespace crust
{
  namespace gpu
  {
    GpuResult SectionGpuExecutor::recordFrameCommands(
        uint32_t frameIndex,
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        bool isBeardifierBatch)
    {
      auto &core = VulkanCore::instance();
      auto &frame = m_frames[frameIndex];
      auto &resources = ResourceSystem::instance();

      // --- 錄制 Command Buffer ---
      vkResetCommandBuffer(frame.res.commandBuffer, 0);
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(frame.res.commandBuffer, &beginInfo);

      // ================================================================
      // VE Dispatch (在 Section phases 之前)
      // ================================================================
#if !CRUST_GPU_DEBUG_READBACK
      if (frame.veRegionCount > 0 && m_veExecutor && m_veExecutor->isInitialized() &&
          frame.veClassifyDescSet != VK_NULL_HANDLE)
      {
        // 重置 VkEvent 避免上一幀的殘留信號狀態
        vkCmdResetEvent(frame.res.commandBuffer, frame.veCompleteEvent,
                        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);

        // 刷新待初始化的 SkipSamplingY slot (VE 新分配的 slot)
        if (m_regionCache2dPool && m_regionCache2dPool->hasPendingSkipSamplingYInit())
        {
          m_regionCache2dPool->flushPendingSkipSamplingYInit(frame.res.commandBuffer);
        }

        // 錄製 VE dispatch
        m_veExecutor->recordDispatch(
            frame.res.commandBuffer,
            frame.veClassifyDescSet,
            frame.veRegionCount);

        // VkEvent: VE 寫入完成信號
        vkCmdSetEvent(frame.res.commandBuffer, frame.veCompleteEvent,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE dispatch recorded (%zu regions)",
                      frameIndex, frame.veRegionCount);
      }
#endif

      // ================================================================
      // 切換 m_res 指標到 per-frame 資源
      // executeTwoPhaseDispatch() 和 Phase 3 透過 m_res-> 自動使用 per-frame 版本
      // ================================================================
      m_res = &frame.res;

      // Sub-executor SSBOs (via friend access)
      // BiomeGpuExecutor
      GpuBuffer saved_biome_taskSSBO, saved_biome_prefixSumSSBO, saved_biome_columnInfoSSBO;
      GpuBuffer saved_biome_globalConfigUBO, saved_biome_biomeOutputSSBO, saved_biome_indirectBuffer;
      VkDescriptorSet saved_biome_descriptorSet = VK_NULL_HANDLE;
      if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized())
      {
        auto *bio = m_biomeGpuExecutor.get();
        saved_biome_taskSSBO = bio->m_taskSSBO;
        bio->m_taskSSBO = frame.biomeTaskSSBO;
        saved_biome_prefixSumSSBO = bio->m_prefixSumSSBO;
        bio->m_prefixSumSSBO = frame.biomePrefixSumSSBO;
        saved_biome_columnInfoSSBO = bio->m_columnInfoSSBO;
        bio->m_columnInfoSSBO = frame.biomeColumnInfoSSBO;
        saved_biome_globalConfigUBO = bio->m_globalConfigUBO;
        bio->m_globalConfigUBO = frame.biomeGlobalConfigUBO;
        saved_biome_biomeOutputSSBO = bio->m_biomeOutputSSBO;
        bio->m_biomeOutputSSBO = frame.biomeOutputSSBO;
        saved_biome_indirectBuffer = bio->m_indirectBuffer;
        bio->m_indirectBuffer = frame.biomeIndirectBuffer;
        saved_biome_descriptorSet = bio->m_descriptorSet;
        bio->m_descriptorSet = frame.biomeDescriptor;
      }
      // AquiferGridGpuExecutor
      GpuBuffer saved_aq_taskSSBO, saved_aq_prefixSumSSBO, saved_aq_outputSSBO, saved_aq_indirectSSBO;
      VkDescriptorSet saved_aq_descriptorSet = VK_NULL_HANDLE;
      if (m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
      {
        auto *aq = m_aquiferGridExecutor.get();
        saved_aq_taskSSBO = aq->m_taskSSBO;
        aq->m_taskSSBO = frame.aquiferTaskSSBO;
        saved_aq_prefixSumSSBO = aq->m_prefixSumSSBO;
        aq->m_prefixSumSSBO = frame.aquiferPrefixSumSSBO;
        saved_aq_outputSSBO = aq->m_outputSSBO;
        aq->m_outputSSBO = frame.aquiferOutputSSBO;
        saved_aq_indirectSSBO = aq->m_indirectSSBO;
        aq->m_indirectSSBO = frame.aquiferIndirectSSBO;
        saved_aq_descriptorSet = aq->m_descriptorSet;
        aq->m_descriptorSet = frame.aquiferDescriptor;
      }

      // 錄制 Phase 1/1.5/2/2.5 (復用舊邏輯)
#if !CRUST_GPU_DEBUG_READBACK
      // SkipSamplingY 刷新: 只在沒有 VE dispatch 時才在這裡刷新
      // (如果有 VE dispatch，已在上面的 VE 區塊中刷新了)
      if (frame.veRegionCount == 0 &&
          m_regionCache2dPool && m_regionCache2dPool->hasPendingSkipSamplingYInit())
        m_regionCache2dPool->flushPendingSkipSamplingYInit(m_res->commandBuffer);

      // VE → Section 同步: 等待 VE 寫入 Region Pool SSBO 完成
      if (frame.veRegionCount > 0 && frame.veCompleteEvent != VK_NULL_HANDLE)
      {
        // 同一 Command Buffer 內的 VE dispatch → Section Phase 1 同步
        VkMemoryBarrier veBarrier = {};
        veBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        veBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        veBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdWaitEvents(m_res->commandBuffer, 1, &frame.veCompleteEvent,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        1, &veBarrier, 0, nullptr, 0, nullptr);
        GPU_LOG_DEBUG("[TripleBuffer] VE→Section VkEvent wait inserted");
      }
      if (frame.needsCrossFrameVESync)
      {
        // 跨幀 VE 同步: 確保先前提交到同一 Queue 的 VE Region Pool 寫入可見
        // 使用 Buffer Barrier 精確定位 Region Pool SSBO，避免全管線等待
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          VkBufferMemoryBarrier regionPoolBarrier = {};
          regionPoolBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          regionPoolBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          regionPoolBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
          regionPoolBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          regionPoolBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          regionPoolBarrier.buffer = m_regionCache2dPool->getBuffer();
          regionPoolBarrier.offset = 0;
          regionPoolBarrier.size = static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize());
          vkCmdPipelineBarrier(m_res->commandBuffer,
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
          vkCmdPipelineBarrier(m_res->commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &crossFrameBarrier, 0, nullptr, 0, nullptr);
        }
        GPU_LOG_DEBUG("[TripleBuffer] Cross-frame VE barrier inserted (region pool targeted)");
      }
#endif

      auto phaseResult = executeTwoPhaseDispatch(columns, columnCount, isBeardifierBatch);

      // 錄制 Phase 3 (復用舊邏輯中的 Phase 3 部分)
      if (phaseResult == GpuResult::Success && m_enableBlockGeneration &&
          m_phase3Pipeline != VK_NULL_HANDLE && m_res->phase3TaskSSBO.isValid())
      {
        // 上傳 Phase 3 任務 (使用 m_res->flatTaskResult,因為 executeTwoPhaseDispatch 已更新它)
        if (!m_res->flatTaskResult.blockGenTasks.empty())
        {
          // Task SSBO
          void *mapped = resources.mapBuffer(m_res->phase3TaskSSBO);
          if (mapped)
          {
            std::memcpy(mapped, m_res->flatTaskResult.blockGenTasks.data(),
                        m_res->flatTaskResult.blockGenTasks.size() * sizeof(SectionBlockTask));
            resources.unmapBuffer(m_res->phase3TaskSSBO);
          }
          // PrefixSum SSBO
          mapped = resources.mapBuffer(m_res->phase3PrefixSumSSBO);
          if (mapped)
          {
            auto *data = static_cast<uint32_t *>(mapped);
            data[0] = (uint32_t)m_res->flatTaskResult.blockGenTasks.size();
            data[1] = m_res->flatTaskResult.totalBlockGenBlocks;
            std::memcpy(&data[2], m_res->flatTaskResult.blockGenPrefixSum.data(),
                        m_res->flatTaskResult.blockGenPrefixSum.size() * sizeof(uint32_t));
            resources.unmapBuffer(m_res->phase3PrefixSumSSBO);
          }
          // Indirect
          mapped = resources.mapBuffer(m_res->phase3IndirectBuffer);
          if (mapped)
          {
            VkDispatchIndirectCommand cmd;
            cmd.x = m_res->flatTaskResult.blockGenDispatch.groupCountX;
            cmd.y = m_res->flatTaskResult.blockGenDispatch.groupCountY;
            cmd.z = m_res->flatTaskResult.blockGenDispatch.groupCountZ;
            std::memcpy(mapped, &cmd, sizeof(cmd));
            resources.unmapBuffer(m_res->phase3IndirectBuffer);
          }

          // Clear + Barrier + Dispatch (與舊邏輯相同)
          vkCmdFillBuffer(m_res->commandBuffer, m_res->blockOutputSSBO.buffer, 0,
                          m_res->blockOutputSSBO.size, 0);

          VkMemoryBarrier fillBarrier = {};
          fillBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
          fillBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
          fillBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
          vkCmdPipelineBarrier(m_res->commandBuffer,
                               VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0, 1, &fillBarrier, 0, nullptr, 0, nullptr);

          // Phase 2→3 Barriers
          std::vector<VkBufferMemoryBarrier> p3Barriers;
          if (m_res->densityOutputSSBO.isValid())
          {
            VkBufferMemoryBarrier b = {};
            b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.buffer = m_res->densityOutputSSBO.buffer;
            b.offset = 0;
            b.size = VK_WHOLE_SIZE;
            p3Barriers.push_back(b);
          }
          // Barrier 2: Aquifer Grid (Phase 2.5 → Phase 3)
          if (m_phase25Initialized && m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
          {
            const auto &aqSSBO = m_aquiferGridExecutor->getOutputSSBO();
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

            // Phase 2.5 writes skipSamplingAboveY into RegionCache2DPool; Phase 3
            // reads it from the same buffer.
            if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
            {
              VkBufferMemoryBarrier b = {};
              b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
              b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
              b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
              b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.buffer = m_regionCache2dPool->getBuffer();
              b.offset = 0;
              b.size = static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize());
              p3Barriers.push_back(b);
            }
          }
          if (!p3Barriers.empty())
          {
#if !CRUST_GPU_DEBUG_READBACK
            std::vector<VkEvent> waitEvts;
            if (m_res->phase2CompleteEvent)
              waitEvts.push_back(m_res->phase2CompleteEvent);
            if (m_res->phase25CompleteEvent)
              waitEvts.push_back(m_res->phase25CompleteEvent);
            if (!waitEvts.empty())
              vkCmdWaitEvents(m_res->commandBuffer, (uint32_t)waitEvts.size(), waitEvts.data(),
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              0, nullptr, (uint32_t)p3Barriers.size(), p3Barriers.data(), 0, nullptr);
            else
#endif
              vkCmdPipelineBarrier(m_res->commandBuffer,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   0, 0, nullptr, (uint32_t)p3Barriers.size(), p3Barriers.data(), 0, nullptr);
          }

          // Dispatch Phase 3
          vkCmdBindPipeline(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase3Pipeline);
          VkDescriptorSet p3Sets[] = {m_res->phase3Descriptor, m_set1Descriptor};
          vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  m_phase3PipelineLayout, 0, 2, p3Sets, 0, nullptr);
          vkCmdDispatchIndirect(m_res->commandBuffer, m_res->phase3IndirectBuffer.buffer, 0);
        }
      }

      // --- vkCmdCopyBuffer: Block Output → Staging ---
      // Transfer Queue 模式下跳过 (copy 在独立 transfer CB 中执行)
      if (!m_useTransferQueue &&
          m_enableBlockGeneration && m_res->blockOutputSSBO.isValid() && frame.blockStagingBuffer.isValid())
      {
        VkBufferMemoryBarrier copyBarrier = {};
        copyBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        copyBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        copyBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        copyBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        copyBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        copyBarrier.buffer = m_res->blockOutputSSBO.buffer;
        copyBarrier.offset = 0;
        copyBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(m_res->commandBuffer,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &copyBarrier, 0, nullptr);

        VkBufferCopy region = {};
        region.srcOffset = 0;
        region.dstOffset = 0;
        region.size = m_res->blockOutputSSBO.size;
        vkCmdCopyBuffer(m_res->commandBuffer,
                        m_res->blockOutputSSBO.buffer, frame.blockStagingBuffer.buffer,
                        1, &region);
      }

      // --- vkCmdCopyBuffer: Biome Output → Staging ---
      if (!m_useTransferQueue &&
          m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized() &&
          m_biomeGpuExecutor->m_biomeOutputSSBO.isValid() && frame.biomeStagingBuffer.isValid())
      {
        VkBufferMemoryBarrier biomeBarrier = {};
        biomeBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        biomeBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        biomeBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        biomeBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        biomeBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        biomeBarrier.buffer = m_biomeGpuExecutor->m_biomeOutputSSBO.buffer;
        biomeBarrier.offset = 0;
        biomeBarrier.size = VK_WHOLE_SIZE;
        vkCmdPipelineBarrier(m_res->commandBuffer,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 1, &biomeBarrier, 0, nullptr);

        VkBufferCopy biomeRegion = {};
        biomeRegion.srcOffset = 0;
        biomeRegion.dstOffset = 0;
        biomeRegion.size = m_biomeGpuExecutor->m_biomeOutputSSBO.size;
        vkCmdCopyBuffer(m_res->commandBuffer,
                        m_biomeGpuExecutor->m_biomeOutputSSBO.buffer, frame.biomeStagingBuffer.buffer,
                        1, &biomeRegion);
      }

      // Transfer Queue 模式: 插入 queue ownership release barrier
      if (m_useTransferQueue)
      {
        uint32_t computeFamily = core.getQueueFamilyIndices().computeFamily.value();
        uint32_t transferFamily = core.getQueueFamilyIndices().transferFamily.value();

        std::vector<VkBufferMemoryBarrier> releaseBarriers;
        if (m_enableBlockGeneration && m_res->blockOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier b = {};
          b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          b.dstAccessMask = 0;
          b.srcQueueFamilyIndex = computeFamily;
          b.dstQueueFamilyIndex = transferFamily;
          b.buffer = m_res->blockOutputSSBO.buffer;
          b.offset = 0;
          b.size = VK_WHOLE_SIZE;
          releaseBarriers.push_back(b);
        }
        if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized() &&
            m_biomeGpuExecutor->m_biomeOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier b = {};
          b.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          b.dstAccessMask = 0;
          b.srcQueueFamilyIndex = computeFamily;
          b.dstQueueFamilyIndex = transferFamily;
          b.buffer = m_biomeGpuExecutor->m_biomeOutputSSBO.buffer;
          b.offset = 0;
          b.size = VK_WHOLE_SIZE;
          releaseBarriers.push_back(b);
        }
        if (!releaseBarriers.empty())
        {
          vkCmdPipelineBarrier(m_res->commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                               0, 0, nullptr, (uint32_t)releaseBarriers.size(), releaseBarriers.data(), 0, nullptr);
        }
      }

      vkEndCommandBuffer(m_res->commandBuffer);

      // ================================================================
      // 恢復 m_res 指標到默認資源
      // ================================================================
      m_res = &m_defaultRes;

      // 恢復 Sub-executor SSBOs
      if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized())
      {
        auto *bio = m_biomeGpuExecutor.get();
        bio->m_taskSSBO = saved_biome_taskSSBO;
        bio->m_prefixSumSSBO = saved_biome_prefixSumSSBO;
        bio->m_columnInfoSSBO = saved_biome_columnInfoSSBO;
        bio->m_globalConfigUBO = saved_biome_globalConfigUBO;
        bio->m_biomeOutputSSBO = saved_biome_biomeOutputSSBO;
        bio->m_indirectBuffer = saved_biome_indirectBuffer;
        bio->m_descriptorSet = saved_biome_descriptorSet;
      }
      if (m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
      {
        auto *aq = m_aquiferGridExecutor.get();
        aq->m_taskSSBO = saved_aq_taskSSBO;
        aq->m_prefixSumSSBO = saved_aq_prefixSumSSBO;
        aq->m_outputSSBO = saved_aq_outputSSBO;
        aq->m_indirectSSBO = saved_aq_indirectSSBO;
        aq->m_descriptorSet = saved_aq_descriptorSet;
      }

      return GpuResult::Success;
    }

    // ========================================================================
    // recordTransferCommands: Transfer Queue 異步拷貝 (P1 優化)
    // ========================================================================
    GpuResult SectionGpuExecutor::recordTransferCommands(uint32_t frameIndex)
    {
      if (frameIndex >= m_frameCount)
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_frames[frameIndex];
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
      if (m_enableBlockGeneration && frame.res.blockOutputSSBO.isValid())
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
      if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized() && frame.biomeOutputSSBO.isValid())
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
      if (m_enableBlockGeneration && frame.res.blockOutputSSBO.isValid() && frame.blockStagingBuffer.isValid())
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


  } // namespace gpu
} // namespace crust
