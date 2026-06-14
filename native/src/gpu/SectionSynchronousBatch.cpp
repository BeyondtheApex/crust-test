#include "gpu/SectionGpuExecutor.h"

#include <cstring>
#include <vector>

namespace crust
{
  namespace gpu
  {
    GpuResult SectionGpuExecutor::executeBatch(const ChunkColumnTaskGroup *columns, size_t columnCount,
                                               ChunkColumn **chunkColumns,
                                               void *outputBuffer, size_t outputOffset)
    {
      if (!m_initialized)
      {
        return GpuResult::ErrorNotInitialized;
      }

      // 检查设备是否已丢失
      if (m_deviceLost)
      {
        return GpuResult::ErrorDeviceLost;
      }

      if (columnCount == 0 || columnCount > m_layout.maxColumnsPerBatch)
      {
        return GpuResult::ErrorInvalidParameter;
      }

      // 计算总 Section 数量
      size_t totalSections = 0;
      for (size_t i = 0; i < columnCount; i++)
      {
        totalSections += columns[i].countReadySections();
      }

      if (totalSections == 0)
      {
        return GpuResult::Success; // 没有需要处理的 Section
      }

      if (totalSections > m_layout.maxSectionsPerBatch)
      {
        return GpuResult::ErrorInvalidParameter;
      }

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待上一次执行完成
      VkResult fenceWaitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, UINT64_MAX);
      if (fenceWaitResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkWaitForFences failed: VkResult = %d", static_cast<int>(fenceWaitResult));
        return GpuResult::ErrorSubmitFailed;
      }

      VkResult fenceResetResult = vkResetFences(device, 1, &m_res->fence);
      if (fenceResetResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkResetFences failed: VkResult = %d", static_cast<int>(fenceResetResult));
        return GpuResult::ErrorSubmitFailed;
      }

      // 录制 Command Buffer
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkResetCommandBuffer(m_res->commandBuffer, 0);
      vkBeginCommandBuffer(m_res->commandBuffer, &beginInfo);

#if !CRUST_GPU_DEBUG_READBACK
      // Production 模式: 刷新待初始化的 SkipSamplingY slot
      if (m_regionCache2dPool && m_regionCache2dPool->hasPendingSkipSamplingYInit())
      {
        m_regionCache2dPool->flushPendingSkipSamplingYInit(m_res->commandBuffer);
      }
#endif

      // 两阶段调度模式
      // Execute Phase 1 Interp (如果有 Interpolated 节点)
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段
      GPU_LOG_DEBUG("[SectionGpuExecutor] ===== BATCH START: %zu columns, %zu sections =====", columnCount, totalSections);
      {
        auto result = m_commandRecorder.executeTwoPhaseDispatch(*m_res, columns, columnCount);
        if (result != GpuResult::Success)
        {
          vkEndCommandBuffer(m_res->commandBuffer);
          return result;
        }
      }

      // ========================================================================
      // Phase 3: Block Generation (扁平化架構 - Indirect Dispatch)
      // ========================================================================

      if (m_enableBlockGeneration && m_phase3Pipeline != VK_NULL_HANDLE &&
          m_res->phase3Descriptor != VK_NULL_HANDLE &&
          m_res->phase3TaskSSBO.isValid() && m_res->phase3PrefixSumSSBO.isValid())
      {
        VmaAllocator allocator = core.getVmaAllocator();

        // ====================================================================
        // 構建 Phase 3 扁平化任務 (使用 FlatTaskBuilder 的數據)
        // ====================================================================
        // 注意: Phase 3 任務是基於 Phase 2 任務構建的
        // 從 m_res->flatTaskResult 獲取 blockGenTasks 和 blockGenPrefixSum

        if (m_res->flatTaskResult.blockGenTasks.empty())
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Phase 3: No block generation tasks available");
        }
        else
        {
          // 上傳 Task SSBO
          void *mappedTask = ResourceSystem::instance().mapBuffer(m_res->phase3TaskSSBO);
          if (mappedTask != nullptr)
          {
            size_t taskDataSize = m_res->flatTaskResult.blockGenTasks.size() * sizeof(SectionBlockTask);
            std::memcpy(mappedTask, m_res->flatTaskResult.blockGenTasks.data(), taskDataSize);
            ResourceSystem::instance().unmapBuffer(m_res->phase3TaskSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Task SSBO");
          }

          // 上傳 PrefixSum SSBO (帶元數據頭部)
          // 布局: { taskCount, totalBlocks, prefixSum[taskCount + 1] }
          void *mappedPrefixSum = ResourceSystem::instance().mapBuffer(m_res->phase3PrefixSumSSBO);
          if (mappedPrefixSum != nullptr)
          {
            uint32_t *prefixSumData = static_cast<uint32_t *>(mappedPrefixSum);

            // 頭部: taskCount, totalBlocks
            prefixSumData[0] = static_cast<uint32_t>(m_res->flatTaskResult.blockGenTasks.size()); // taskCount
            prefixSumData[1] = m_res->flatTaskResult.totalBlockGenBlocks;                         // totalBlocks

            // 前綴和數組 (從偏移 2 開始)
            size_t prefixSumArraySize = m_res->flatTaskResult.blockGenPrefixSum.size() * sizeof(uint32_t);
            std::memcpy(&prefixSumData[2], m_res->flatTaskResult.blockGenPrefixSum.data(), prefixSumArraySize);
            ResourceSystem::instance().unmapBuffer(m_res->phase3PrefixSumSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 PrefixSum SSBO");
          }

          // 上傳 Indirect Dispatch 參數
          void *mappedIndirect = ResourceSystem::instance().mapBuffer(m_res->phase3IndirectBuffer);
          if (mappedIndirect != nullptr)
          {
            VkDispatchIndirectCommand indirectCmd;
            indirectCmd.x = m_res->flatTaskResult.blockGenDispatch.groupCountX;
            indirectCmd.y = m_res->flatTaskResult.blockGenDispatch.groupCountY;
            indirectCmd.z = m_res->flatTaskResult.blockGenDispatch.groupCountZ;
            std::memcpy(mappedIndirect, &indirectCmd, sizeof(indirectCmd));
            ResourceSystem::instance().unmapBuffer(m_res->phase3IndirectBuffer);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Indirect Buffer");
          }

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 扁平化任務: %zu tasks, %u blocks, dispatch=(%u,%u,%u)",
                        m_res->flatTaskResult.blockGenTasks.size(),
                        m_res->flatTaskResult.totalBlockGenBlocks,
                        m_res->flatTaskResult.blockGenDispatch.groupCountX,
                        m_res->flatTaskResult.blockGenDispatch.groupCountY,
                        m_res->flatTaskResult.blockGenDispatch.groupCountZ);
        }

        // 注意: 舊的 Region Params UBO (SectionRegionParamsGPU) 已移除
        // Phase 3 現在使用扁平化 Task 結構 (SectionBlockTask)，其中包含 RegionSlotParams

        // 清零 Block Output SSBO (打包模式需要初始化為 0，因為使用 atomicOr)
        vkCmdFillBuffer(m_res->commandBuffer, m_res->blockOutputSSBO.buffer, 0,
                        m_res->blockOutputSSBO.size, 0);

        // Fill → Shader 內存屏障
        VkMemoryBarrier fillBarrier = {};
        fillBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        fillBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        fillBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(m_res->commandBuffer,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &fillBarrier, 0, nullptr, 0, nullptr);

        // ====================================================================
        // Phase 2 + Phase 2.5 → Phase 3 Buffer Memory Barriers
        //
        // Phase 3 需要讀取:
        //   1. Phase 2 輸出: m_res->densityOutputSSBO (Density 採樣值)
        //   2. Phase 2.5 輸出: AquiferGrid SSBO (FluidStatus)
        //
        // 注意: Phase 1.5 (Biome) 輸出是獨立的，Phase 3 可選擇讀取或不讀取
        // ====================================================================
        std::vector<VkBufferMemoryBarrier> phase3Barriers;

        // Barrier 1: Density Output (Phase 2 → Phase 3)
        if (m_res->densityOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier densityBarrier = {};
          densityBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          densityBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          densityBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
          densityBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          densityBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          densityBarrier.buffer = m_res->densityOutputSSBO.buffer;
          densityBarrier.offset = 0;
          densityBarrier.size = VK_WHOLE_SIZE;
          phase3Barriers.push_back(densityBarrier);
        }

        // Barrier 2: Aquifer Grid (Phase 2.5 → Phase 3)
        if (m_phase25Initialized && m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
        {
          const auto &aquiferSSBO = m_aquiferGridExecutor->getOutputSSBO();
          if (aquiferSSBO.isValid())
          {
            VkBufferMemoryBarrier aquiferBarrier = {};
            aquiferBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            aquiferBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            aquiferBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            aquiferBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            aquiferBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            aquiferBarrier.buffer = aquiferSSBO.buffer;
            aquiferBarrier.offset = 0;
            aquiferBarrier.size = VK_WHOLE_SIZE;
            phase3Barriers.push_back(aquiferBarrier);
          }

          // Phase 2.5 also writes skipSamplingAboveY into RegionCache2DPool.
          // Phase 3 reads that value before aquifer interpolation, so make the
          // RegionPool writes visible along with the AquiferGrid SSBO.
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
            phase3Barriers.push_back(regionPoolBarrier);
          }
        }

        if (!phase3Barriers.empty())
        {
#if !CRUST_GPU_DEBUG_READBACK
          // Production 模式: 使用 VkEvent + WaitEvents
          // Phase 3 只等待 Phase 2 和 Phase 2.5，不等待 Phase 1.5
          // 這樣 Phase 1.5 (Biome) 可以完全獨立並行執行
          std::vector<VkEvent> waitEvents;
          if (m_res->phase2CompleteEvent != VK_NULL_HANDLE)
          {
            waitEvents.push_back(m_res->phase2CompleteEvent);
          }
          if (m_res->phase25CompleteEvent != VK_NULL_HANDLE)
          {
            waitEvents.push_back(m_res->phase25CompleteEvent);
          }

          if (!waitEvents.empty())
          {
            vkCmdWaitEvents(
                m_res->commandBuffer,
                static_cast<uint32_t>(waitEvents.size()), waitEvents.data(),
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 2/2.5 寫入完成
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 3 讀取開始
                0, nullptr,                           // 無全局 Memory Barrier
                static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                0, nullptr);

            GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 VkEvent WaitEvents: %zu events, %zu buffer barriers",
                          waitEvents.size(), phase3Barriers.size());
          }
          else
          {
            // Fallback: 如果沒有 Event，使用 Pipeline Barrier
            vkCmdPipelineBarrier(m_res->commandBuffer,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0,
                                 0, nullptr,
                                 static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                                 0, nullptr);
          }
#else
          // Debug 模式: 使用 Pipeline Barrier (等待所有 compute shader，便於調試)
          vkCmdPipelineBarrier(m_res->commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0,
                               0, nullptr,
                               static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                               0, nullptr);

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 Barriers: %zu buffers (Density + Aquifer)",
                        phase3Barriers.size());
#endif
        }

        // 綁定 Phase 3 Pipeline 和 Descriptor Sets (Set 0 + Set 1)
        vkCmdBindPipeline(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase3Pipeline);
        VkDescriptorSet phase3Sets[] = {m_res->phase3Descriptor, m_set1Descriptor};
        vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_phase3PipelineLayout, 0, 2, phase3Sets, 0, nullptr);

        // 無 Push Constants: taskCount 從 PrefixSum SSBO 讀取

        // Indirect Dispatch (扁平化架構)
        vkCmdDispatchIndirect(m_res->commandBuffer, m_res->phase3IndirectBuffer.buffer, 0);

        uint32_t taskCount = static_cast<uint32_t>(m_res->flatTaskResult.blockGenTasks.size());
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 block generation (扁平化): %u tasks, %u blocks",
                      taskCount, m_res->flatTaskResult.totalBlockGenBlocks);
      }

      vkEndCommandBuffer(m_res->commandBuffer);

      // 提交执行
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_res->commandBuffer;

      VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_res->fence);
      if (submitResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to submit command buffer: VkResult = %d", static_cast<int>(submitResult));
        return GpuResult::ErrorSubmitFailed;
      }

      // ========================================================================
      // 如果启用了 Phase 3，等待 GPU 完成并复制 block 数据到 outputBuffer
      // ========================================================================
      if (m_enableBlockGeneration && outputBuffer != nullptr)
      {
        // 等待 GPU 完成
        VkResult waitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, UINT64_MAX);
        if (waitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 vkWaitForFences failed: VkResult = %d", static_cast<int>(waitResult));
          m_deviceLost = (waitResult == VK_ERROR_DEVICE_LOST);
          return GpuResult::ErrorDeviceLost;
        }

        VmaAllocator allocator = core.getVmaAllocator();

        // Map Block Output SSBO
        void *mappedBlocks = nullptr;
        vmaMapMemory(allocator, m_res->blockOutputSSBO.allocation, &mappedBlocks);

        // GPU 输出的是打包的 uint16 (每个 uint32 存储 2 个 block ID)
        // 布局与 CPU 端 uint16 数组兼容，可以直接 memcpy
        const uint16_t *gpuBlocks = static_cast<const uint16_t *>(mappedBlocks);
        uint8_t *outData = static_cast<uint8_t *>(outputBuffer) + outputOffset;

        // 遍历每个 Section，复制 blocks[] 到对应的 SectionData
        // SectionData 布局: Header (128 bytes) + blocks[4096] (8192 bytes) + ...
        // GPU 打包布局: [sectionIdx * 4096 + blockIdx] 直接是 uint16

        const size_t sectionDataSize = m_layout.sectionOutputStride;
        const size_t blocksOffset = m_layout.sectionBlockOffset;
        const size_t blocksSize = m_layout.sectionBlockBytes;

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < columnCount; col++)
        {
          const auto &group = columns[col];
          uint32_t readyMask = group.getReadySectionMask();

          for (uint32_t secY = 0; secY < m_layout.sectionsPerColumn; secY++)
          { // SECTIONS_PER_COLUMN
            if ((readyMask & (1u << secY)) == 0)
              continue;

            const uint16_t *srcBlocks = gpuBlocks + outputSectionIdx * m_layout.blocksPerSection;

            // OutputBuffer 偏移: sectionIdx * SECTION_DATA_SIZE + BLOCKS_OFFSET
            uint8_t *dstSection = outData + outputSectionIdx * sectionDataSize;
            uint16_t *dstBlocks = reinterpret_cast<uint16_t *>(dstSection + blocksOffset);

            // 直接 memcpy (打包布局与 uint16[] 兼容)
            std::memcpy(dstBlocks, srcBlocks, blocksSize);

            outputSectionIdx++;
          }
        }

        vmaUnmapMemory(allocator, m_res->blockOutputSSBO.allocation);

        GPU_LOG_DEBUG("[SectionGpuExecutor] Copied %u sections block data to output buffer",
                      outputSectionIdx);
      }

      return GpuResult::Success;
    }


    GpuResult SectionGpuExecutor::waitIdle()
    {
      if (m_deviceLost)
      {
        return GpuResult::ErrorDeviceLost;
      }
      if (m_initialized && m_res->fence != VK_NULL_HANDLE)
      {
        auto &core = VulkanCore::instance();
        VkResult result = vkWaitForFences(core.getDevice(), 1, &m_res->fence, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] waitIdle vkWaitForFences failed: VkResult = %d", static_cast<int>(result));
          m_deviceLost = (result == VK_ERROR_DEVICE_LOST);
          return (result == VK_ERROR_DEVICE_LOST) ? GpuResult::ErrorDeviceLost : GpuResult::ErrorFenceSignalFailed;
        }
      }
      return GpuResult::Success;
    }



  } // namespace gpu
} // namespace crust
