#include "gpu/SectionGpuExecutor.h"

#include <chrono>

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
      auto &frame = m_frameRing.frame(frameIndex);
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
      if (!m_frameRing.useTransferQueue() &&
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
      if (!m_frameRing.useTransferQueue() &&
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
      if (m_frameRing.useTransferQueue())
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
      if (frameIndex >= m_frameRing.frameCount())
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_frameRing.frame(frameIndex);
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

    GpuResult SectionGpuExecutor::executeTwoPhaseDispatch(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        bool isBeardifierBatch)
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
        config.minWorldY = m_config.minWorldY;
        config.worldHeight = m_config.worldHeight;
        config.cellWidth = m_config.densityCellWidth;
        config.cellHeight = m_config.densityCellHeight;
        config.interpNodeCount = m_config.interpolatedNodeCount;
        config.maxWorldY = m_config.maxWorldY;
        config.seaLevel = m_config.seaLevel;
        config.layout = m_layout;
        builder.setConfig(config);
        m_res->flatTaskResult = builder.build(columns, columnCount, m_regionCache2dPool);
      }

      // ========================================================================
      // Phase 1 Interp: 扁平化架构 - 使用 FlatTaskBuilder
      // ========================================================================

      if (m_phase1InterpPipeline != VK_NULL_HANDLE && m_res->interpCacheSSBO.isValid())
      {
        const auto &buildResult = m_res->flatTaskResult;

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
            void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase1TaskSSBO);
            if (mapped)
            {
              size_t taskDataSize = buildResult.interpTasks.size() * COLUMN_INTERP_TASK_SIZE;
              std::memcpy(mapped, buildResult.interpTasks.data(), taskDataSize);
              ResourceSystem::instance().unmapBuffer(m_res->phase1TaskSSBO);
            }
          }

          // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase1PrefixSumSSBO);
            if (mapped)
            {
              // SSBO 結構: { uint taskCount; uint totalItems; uint prefixSum[]; }
              // Point-First 架構: totalItems = 總空間點數 (不含 interpNodeCount)
              uint32_t *data = static_cast<uint32_t *>(mapped);

              // Header
              data[0] = buildResult.columnCount;        // taskCount
              data[1] = buildResult.totalSpatialPoints; // totalItems (總空間點數，用於 dispatch 邊界檢查)

              // PrefixSum 數組 (從 offset 2 開始)
              size_t prefixSumCount = buildResult.interpPrefixSum.size();
              std::memcpy(&data[2], buildResult.interpPrefixSum.data(), prefixSumCount * sizeof(uint32_t));

              ResourceSystem::instance().unmapBuffer(m_res->phase1PrefixSumSSBO);
            }
          }

          // 3. Indirect Dispatch 缓冲
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase1IndirectBuffer);
            if (mapped)
            {
              uint32_t *cmd = static_cast<uint32_t *>(mapped);
              cmd[0] = buildResult.interpDispatch.groupCountX;
              cmd[1] = buildResult.interpDispatch.groupCountY;
              cmd[2] = buildResult.interpDispatch.groupCountZ;
              ResourceSystem::instance().unmapBuffer(m_res->phase1IndirectBuffer);

              GPU_LOG_DEBUG("[Phase1Interp] Indirect dispatch: {} spatial points -> {} groups",
                            buildResult.totalSpatialPoints, buildResult.interpDispatch.groupCountX);
            }
          }

          // 4. GlobalConfig UBO (與 shader 中的 GlobalConfig UBO 一致)
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase1GlobalConfigUBO);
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
              cfg->cellWidth = m_config.densityCellWidth;
              cfg->cellHeight = m_config.densityCellHeight;
              cfg->cellCountXZ = 16 / m_config.densityCellWidth;
              cfg->interpNodeCount = buildResult.interpTasks.empty() ? 0
                                                                     : buildResult.interpTasks[0].interpNodeCount;

              // Cache2D 配置: 固定 11 + 自定義數量
              // 每噪聲 16 個採樣點 (4×4 網格), 邊界點從相鄰 Chunk 讀取
              constexpr uint32_t FIXED_NOISE_COUNT = 11;
              uint32_t customNoiseCount = m_config.customCache2dCount;
              cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 16;
              cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
              cfg->_pad0 = 0;
              cfg->_pad1 = 0;
              ResourceSystem::instance().unmapBuffer(m_res->phase1GlobalConfigUBO);
            }
          }

          // 5. ColumnInfo SSBO (供 Phase 2 使用)
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_res->columnInfoSSBO);
            if (mapped)
            {
              size_t columnInfoSize = buildResult.columnInfos.size() * COLUMN_INFO_SIZE;
              std::memcpy(mapped, buildResult.columnInfos.data(), columnInfoSize);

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

              ResourceSystem::instance().unmapBuffer(m_res->columnInfoSSBO);
            }
          }

          // 绑定 Phase 1 Interp Pipeline 和 Descriptor Sets
          vkCmdBindPipeline(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase1InterpPipeline);
          VkDescriptorSet phase1InterpSets[2] = {m_res->phase1InterpDescriptor, m_set1Descriptor};
          vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  m_phase1InterpPipelineLayout, 0, 2, phase1InterpSets, 0, nullptr);

          // 使用 Indirect Dispatch
          vkCmdDispatchIndirect(m_res->commandBuffer, m_res->phase1IndirectBuffer.buffer, 0);

#if !CRUST_GPU_DEBUG_READBACK
          // Production 模式: 設置 VkEvent 供 Phase 2 使用 WaitEvents 同步
          // 這樣 Phase 1.5 和 Phase 2.5 可以真正與 Phase 1 並行執行
          if (m_res->phase1CompleteEvent != VK_NULL_HANDLE)
          {
            vkCmdSetEvent(m_res->commandBuffer, m_res->phase1CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
          }
#endif

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 1 Interp (flat) dispatched: {} tasks, {} spatial points ({} total corners)",
                        buildResult.interpTasks.size(), buildResult.totalSpatialPoints, buildResult.totalCorners);
        }
      }

      // ========================================================================
      // 並行 Phase 組: Phase 1 + Phase 1.5 + Phase 2.5
      //
      // 這三個 Phase 都只讀取 RegionCache2DPool (VE 預計算的 2D 緩存)，
      // 彼此之間沒有數據依賴，可以並行執行。
      //
      // 依賴關係:
      //   RegionCache2DPool ──▶ Phase 1   (InterpCache)
      //   RegionCache2DPool ──▶ Phase 1.5 (Biome Output)  [獨立輸出]
      //   RegionCache2DPool ──▶ Phase 2.5 (Aquifer Grid)  [獨立輸出]
      // ========================================================================

      // --------------------------------------------------------------------
      // Phase 1.5: Biome 計算 (與 Phase 1 並行)
      // 只讀 RegionCache2DPool，輸出到 BiomeOutput SSBO
      // Phase 3 可選擇讀取此輸出
      // --------------------------------------------------------------------
      if (m_phase15Initialized && m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized())
      {
        if (m_res->flatTaskResult.totalBiomeQuarts > 0)
        {
          GpuResult uploadResult = m_biomeGpuExecutor->uploadTasks(m_res->flatTaskResult);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome upload failed");
          }
          else
          {
            GpuResult phase15Result = m_biomeGpuExecutor->execute(m_res->flatTaskResult, m_res->commandBuffer, m_regionCache2dPool);
            if (phase15Result != GpuResult::Success)
            {
              GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1.5 Biome execution failed");
            }
            else
            {
              GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 1.5 Biome dispatched: %zu tasks, %u quarts",
                            m_res->flatTaskResult.biomeTasks.size(), m_res->flatTaskResult.totalBiomeQuarts);
            }
          }
        }
      }

      // --------------------------------------------------------------------
      // Phase 2.5: Aquifer Grid (與 Phase 1 並行)
      // 只讀 RegionCache2DPool，輸出到 AquiferGrid SSBO
      // Phase 3 需要讀取此輸出
      // --------------------------------------------------------------------
      AquiferGridBuildResult aquiferBuildResult;
      if (m_phase25Initialized && m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
      {
        aquiferBuildResult = m_aquiferGridExecutor->buildTasks(columns, columnCount, m_regionCache2dPool);
        if (!aquiferBuildResult.success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2.5 Aquifer Grid task build failed");
          return GpuResult::ErrorInvalidParameter;
        }

        if (aquiferBuildResult.success && aquiferBuildResult.totalGridPoints > 0)
        {
          GpuResult phase25Result = m_aquiferGridExecutor->execute(aquiferBuildResult, m_res->commandBuffer);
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
            m_lastAquiferBuildResult = aquiferBuildResult;
#endif

#if !CRUST_GPU_DEBUG_READBACK
            // Production 模式: 設置 VkEvent 供 Phase 3 等待 Aquifer Grid 完成
            if (m_res->phase25CompleteEvent != VK_NULL_HANDLE)
            {
              vkCmdSetEvent(m_res->commandBuffer, m_res->phase25CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
#endif
          }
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
        vkEndCommandBuffer(m_res->commandBuffer);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &m_res->commandBuffer;

        auto startTime = std::chrono::high_resolution_clock::now();

        VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_res->fence);
        if (submitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s submit failed: VkResult = %d", phaseName, static_cast<int>(submitResult));
          return GpuResult::ErrorSubmitFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] %s: Submitted, waiting for fence...", phaseName);

        // 等待最多 5 秒
        constexpr uint64_t TIMEOUT_NS = 5000000000ULL;
        VkResult waitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, TIMEOUT_NS);

        auto endTime = std::chrono::high_resolution_clock::now();
        double elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();

        if (waitResult == VK_TIMEOUT)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s: TIMEOUT after %.1f ms!", phaseName, elapsedMs);
          waitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, UINT64_MAX);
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
        vkResetFences(device, 1, &m_res->fence);
        vkResetCommandBuffer(m_res->commandBuffer, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(m_res->commandBuffer, &beginInfo);

        return GpuResult::Success;
      };

      if (DEBUG_SEPARATE_PHASES && m_phase1InterpPipeline != VK_NULL_HANDLE)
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
      if (m_res->interpCacheSSBO.isValid())
      {
        VkBufferMemoryBarrier interpBarrier = {};
        interpBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        interpBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        interpBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        interpBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        interpBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        interpBarrier.buffer = m_res->interpCacheSSBO.buffer;
        interpBarrier.offset = 0;
        interpBarrier.size = VK_WHOLE_SIZE;

#if !CRUST_GPU_DEBUG_READBACK
        // Production 模式: 使用 VkEvent + WaitEvents
        // 只等待 Phase 1 完成，不阻塞 Phase 1.5 和 Phase 2.5 的並行執行
        if (m_res->phase1CompleteEvent != VK_NULL_HANDLE)
        {
          vkCmdWaitEvents(
              m_res->commandBuffer,
              1, &m_res->phase1CompleteEvent,       // 只等待 Phase 1 完成事件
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
              m_res->commandBuffer,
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
            m_res->commandBuffer,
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
      if (m_phase2Pipeline == VK_NULL_HANDLE)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2 pipeline not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 注意: m_res->flatTaskResult 已在函數開頭預構建

      if (!m_res->flatTaskResult.success || m_res->flatTaskResult.densityTasks.empty())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No valid tasks for Phase 2: {}",
                     m_res->flatTaskResult.errorMessage ? m_res->flatTaskResult.errorMessage : "no density tasks");
      }
      else
      {
        // 上传 Phase 2 任务数据到 GPU
        // 1. Task SSBO (SectionDensityTask[])
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase2TaskSSBO);
          if (mapped)
          {
            size_t taskDataSize = m_res->flatTaskResult.densityTasks.size() * SECTION_DENSITY_TASK_SIZE;
            std::memcpy(mapped, m_res->flatTaskResult.densityTasks.data(), taskDataSize);
            ResourceSystem::instance().unmapBuffer(m_res->phase2TaskSSBO);
          }
        }

        // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase2PrefixSumSSBO);
          if (mapped)
          {
            // SSBO 結構: { uint taskCount; uint totalItems; uint prefixSum[]; }
            uint32_t *data = static_cast<uint32_t *>(mapped);

            // Header
            data[0] = static_cast<uint32_t>(m_res->flatTaskResult.densityTasks.size()); // taskCount
            data[1] = m_res->flatTaskResult.totalBlocks;                                // totalItems (總 block 數)

            // PrefixSum 數組 (從 offset 2 開始)
            size_t prefixSumCount = m_res->flatTaskResult.densityPrefixSum.size();
            std::memcpy(&data[2], m_res->flatTaskResult.densityPrefixSum.data(), prefixSumCount * sizeof(uint32_t));

            ResourceSystem::instance().unmapBuffer(m_res->phase2PrefixSumSSBO);
          }
        }

        // 3. Indirect Dispatch 缓冲
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase2IndirectBuffer);
          if (mapped)
          {
            uint32_t *cmd = static_cast<uint32_t *>(mapped);
            cmd[0] = m_res->flatTaskResult.densityDispatch.groupCountX;
            cmd[1] = m_res->flatTaskResult.densityDispatch.groupCountY;
            cmd[2] = m_res->flatTaskResult.densityDispatch.groupCountZ;
            ResourceSystem::instance().unmapBuffer(m_res->phase2IndirectBuffer);

            GPU_LOG_DEBUG("[Phase2] Indirect dispatch: {} blocks -> {} groups",
                          m_res->flatTaskResult.totalBlocks, m_res->flatTaskResult.densityDispatch.groupCountX);
          }
        }

        // 4. GlobalConfig UBO (Phase 2 专用配置)
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_res->phase2GlobalConfigUBO);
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
            uint32_t cellWidth = m_config.densityCellWidth;
            uint32_t cellHeight = m_config.densityCellHeight;
            uint32_t cellCountXZ = 16 / cellWidth;

            cfg->cellWidth = cellWidth;
            cfg->cellHeight = cellHeight;
            cfg->cellCountXZ = cellCountXZ;
            cfg->interpNodeCount = m_config.interpolatedNodeCount;

            // Per-block 模式: 16×16×16 = 4096 per Section
            cfg->pointsX = 16;
            cfg->pointsY = 16;
            cfg->pointsZ = 16;
            cfg->totalPoints = m_layout.blocksPerSection;

            // Cache2D 配置
            // 每噪聲 16 個採樣點 (4×4 網格), 邊界點從相鄰 Chunk 讀取
            constexpr uint32_t FIXED_NOISE_COUNT = 11;
            uint32_t customNoiseCount = m_config.customCache2dCount;
            cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 16;
            cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
            cfg->_pad0 = 0;
            cfg->_pad1 = 0;
            ResourceSystem::instance().unmapBuffer(m_res->phase2GlobalConfigUBO);
          }
        }

        // 绑定 Phase 2 Pipeline 和 Descriptor Sets
        // 选择常规管线或 Beardifier 变体
        bool useBeardifier = isBeardifierBatch && m_hasBeardifier
                             && m_phase2BeardifierPipeline != VK_NULL_HANDLE;
        VkPipeline phase2Pipe = useBeardifier ? m_phase2BeardifierPipeline : m_phase2Pipeline;
        VkPipelineLayout phase2Layout = useBeardifier ? m_phase2BeardifierPipelineLayout : m_phase2PipelineLayout;

        vkCmdBindPipeline(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, phase2Pipe);
        // Set 0: Phase 2 扁平化任务资源
        vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                phase2Layout, 0, 1, &m_res->phase2Descriptor, 0, nullptr);
        // Set 1: 噪声数据
        vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                phase2Layout, 1, 1, &m_set1Descriptor, 0, nullptr);
        // Set 2: Beardifier 结构数据 (仅 Beardifier 变体)
        if (useBeardifier && m_res->beardifierDescriptor != VK_NULL_HANDLE)
        {
          vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  phase2Layout, 2, 1, &m_res->beardifierDescriptor, 0, nullptr);
        }

        // 使用 Indirect Dispatch - 所有 Section 一次性分派
        vkCmdDispatchIndirect(m_res->commandBuffer, m_res->phase2IndirectBuffer.buffer, 0);

#if !CRUST_GPU_DEBUG_READBACK
        // Production 模式: 設置 VkEvent 供 Phase 3 等待
        if (m_res->phase2CompleteEvent != VK_NULL_HANDLE)
        {
          vkCmdSetEvent(m_res->commandBuffer, m_res->phase2CompleteEvent, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        }
#endif

        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 2 Density (flat) dispatched: {} tasks, {} blocks, {} groups",
                      m_res->flatTaskResult.densityTasks.size(), m_res->flatTaskResult.totalBlocks,
                      m_res->flatTaskResult.densityDispatch.groupCountX);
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



  } // namespace gpu
} // namespace crust
