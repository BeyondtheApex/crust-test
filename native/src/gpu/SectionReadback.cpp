#include "gpu/SectionGpuExecutor.h"

namespace crust
{
  namespace gpu
  {
    GpuResult SectionGpuExecutor::waitAndReadback(
        uint32_t frameIndex, void *outputBuffer, size_t outputOffset)
    {
      if (frameIndex >= m_frameCount)
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_frames[frameIndex];
      if (!frame.submitted)
        return GpuResult::Success; // 未提交,無需等待

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待 GPU 完成 (Timeline Semaphore 或 Fence)
      if (m_useTimelineSemaphore && frame.timelineSemaphore != VK_NULL_HANDLE)
      {
        GpuResult wr = core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
        if (wr != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] waitAndReadback timeline wait failed");
          m_deviceLost = true;
          return GpuResult::ErrorDeviceLost;
        }
      }
      else
      {
        VkResult vr = vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] waitAndReadback fence failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          return GpuResult::ErrorDeviceLost;
        }
      }

      // Transfer Queue 提交失敗: staging buffer 沒有收到 copy, 數據不可用
      if (frame.transferFailed)
      {
        GPU_LOG_WARN("[TripleBuffer] Frame %u readback skipped (transfer submit failed)", frameIndex);
        resetFrameSubmitState(frame);
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 從 Staging Buffer 讀回 Block 數據 (持久映射優先)
      if (outputBuffer && frame.blockStagingBuffer.isValid())
      {
        VmaAllocator allocator = core.getVmaAllocator();
        const uint16_t *gpuBlocks = nullptr;
        bool needsUnmap = false;

        if (frame.blockStagingBuffer.isMapped())
        {
          vmaInvalidateAllocation(allocator, frame.blockStagingBuffer.allocation, 0, VK_WHOLE_SIZE);
          gpuBlocks = static_cast<const uint16_t *>(frame.blockStagingBuffer.mappedPtr);
        }
        else
        {
          void *mappedBlocks = nullptr;
          vmaMapMemory(allocator, frame.blockStagingBuffer.allocation, &mappedBlocks);
          gpuBlocks = static_cast<const uint16_t *>(mappedBlocks);
          needsUnmap = true;
        }

        uint8_t *outData = static_cast<uint8_t *>(outputBuffer) + outputOffset;

        const size_t sectionDataSize = m_layout.sectionOutputStride;
        const size_t blocksOffset = m_layout.sectionBlockOffset;
        const size_t blocksSize = m_layout.sectionBlockBytes;

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < frame.columns.size(); col++)
        {
          uint32_t readyMask = frame.columns[col].getReadySectionMask();
          for (uint32_t secY = 0; secY < m_layout.sectionsPerColumn; secY++)
          {
            if ((readyMask & (1u << secY)) == 0)
              continue;
            const uint16_t *src = gpuBlocks + outputSectionIdx * m_layout.blocksPerSection;
            uint8_t *dst = outData + outputSectionIdx * sectionDataSize;
            std::memcpy(dst + blocksOffset, src, blocksSize);
            outputSectionIdx++;
          }
        }
        if (needsUnmap)
          vmaUnmapMemory(allocator, frame.blockStagingBuffer.allocation);
        GPU_LOG_DEBUG("[TripleBuffer] Frame %u readback: %u sections", frameIndex, outputSectionIdx);
      }

      resetFrameSubmitState(frame);
      if (m_framesInFlight > 0)
        m_framesInFlight--;
      return GpuResult::Success;
    }

    // ========================================================================
    // mapBlockStagingBuffer / unmapBlockStagingBuffer: 直接映射讀回
    // 持久映射 staging buffer 优先, 回退到 vmaMapMemory
    // ========================================================================
    const uint16_t *SectionGpuExecutor::mapBlockStagingBuffer(uint32_t frameIndex)
    {
      if (frameIndex >= m_frameCount)
        return nullptr;
      auto &frame = m_frames[frameIndex];

      // 從 staging buffer 讀取
      if (!frame.blockStagingBuffer.isValid())
        return nullptr;

      // 持久映射: 直接使用预映射指针
      if (frame.blockStagingBuffer.isMapped())
      {
        // 对于 non-coherent 内存, invalidate 确保 CPU 看到 GPU 写入
        vmaInvalidateAllocation(VulkanCore::instance().getVmaAllocator(),
                                frame.blockStagingBuffer.allocation, 0, VK_WHOLE_SIZE);
        return static_cast<const uint16_t *>(frame.blockStagingBuffer.mappedPtr);
      }

      // 回退: 传统 map
      void *mapped = nullptr;
      vmaMapMemory(VulkanCore::instance().getVmaAllocator(),
                   frame.blockStagingBuffer.allocation, &mapped);
      return static_cast<const uint16_t *>(mapped);
    }

    void SectionGpuExecutor::unmapBlockStagingBuffer(uint32_t frameIndex)
    {
      if (frameIndex >= m_frameCount)
        return;
      auto &frame = m_frames[frameIndex];

      if (!frame.blockStagingBuffer.isValid())
        return;

      // 持久映射: 不需要 unmap
      if (frame.blockStagingBuffer.isMapped())
        return;

      // 回退: 传统 unmap
      vmaUnmapMemory(VulkanCore::instance().getVmaAllocator(),
                     frame.blockStagingBuffer.allocation);
    }

    // ========================================================================
    // readbackBiomeResultsForFrame: 讀回指定幀的 Biome 結果
    // ========================================================================
    GpuResult SectionGpuExecutor::readbackBiomeResultsForFrame(
        uint32_t frameIndex, size_t sectionCount,
        uint16_t *outPalettes, uint8_t *outIndices, uint16_t *outPaletteSizes)
    {
      if (frameIndex >= m_frameCount)
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_frames[frameIndex];
      if (sectionCount == 0)
        return GpuResult::Success;

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // 從 biomeStagingBuffer 讀取
      const GpuBuffer &srcBuffer = frame.biomeStagingBuffer;
      if (!srcBuffer.isValid())
        return GpuResult::Success;

      // 從源 Buffer 讀回原始 Biome ID (持久映射优先)
      const uint32_t *rawBiomes = nullptr;
      bool needsUnmap = false;
      if (srcBuffer.isMapped())
      {
        vmaInvalidateAllocation(allocator, srcBuffer.allocation, 0, VK_WHOLE_SIZE);
        rawBiomes = static_cast<const uint32_t *>(srcBuffer.mappedPtr);
      }
      else
      {
        void *mappedBiome = nullptr;
        vmaMapMemory(allocator, srcBuffer.allocation, &mappedBiome);
        rawBiomes = static_cast<const uint32_t *>(mappedBiome);
        needsUnmap = true;
      }

      // 轉換為 palette 格式 (與 readbackBiomeResults 相同邏輯)
      for (size_t s = 0; s < sectionCount; s++)
      {
        const uint32_t *sectionBiomes = rawBiomes + s * 64;
        uint16_t palette[16] = {0};
        uint16_t paletteSize = 0;

        for (int i = 0; i < 64; i++)
        {
          uint16_t biomeId = static_cast<uint16_t>(sectionBiomes[i]);
          // 查找或添加到 palette
          int found = -1;
          for (int p = 0; p < paletteSize; p++)
          {
            if (palette[p] == biomeId)
            {
              found = p;
              break;
            }
          }
          if (found < 0 && paletteSize < 16)
          {
            found = paletteSize;
            palette[paletteSize++] = biomeId;
          }
          outIndices[s * 64 + i] = static_cast<uint8_t>(found >= 0 ? found : 0);
        }

        std::memcpy(outPalettes + s * 16, palette, 16 * sizeof(uint16_t));
        outPaletteSizes[s] = paletteSize;
      }

      if (needsUnmap)
        vmaUnmapMemory(allocator, srcBuffer.allocation);
      return GpuResult::Success;
    }

    // ========================================================================
    // waitAllFrames: 等待所有在途幀完成
    // ========================================================================
    GpuResult SectionGpuExecutor::waitAllFrames()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      for (uint32_t i = 0; i < m_frameCount; i++)
      {
        if (m_frames[i].submitted)
        {
          vkWaitForFences(device, 1, &m_frames[i].res.fence, VK_TRUE, UINT64_MAX);
          resetFrameSubmitState(m_frames[i]);
        }
      }
      m_framesInFlight = 0;
      return GpuResult::Success;
    }

  } // namespace gpu
} // namespace crust
