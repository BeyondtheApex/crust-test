#include "gpu/SectionReadback.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/SectionFrameRing.h"
#include "gpu/BiomeGpuExecutor.h"
#include "gpu/AquiferGridGpuExecutor.h"
#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"

namespace crust
{
  namespace gpu
  {
    // ---- SectionReadbackView accessor implementations ----

    SectionFrameRing& SectionReadbackView::frameRing() const { return *frameRingPtr; }
    bool& SectionReadbackView::deviceLost() const { return *deviceLostPtr; }
    WorldgenBufferLayout& SectionReadbackView::layout() const { return *layoutPtr; }
    MutableGpuResources& SectionReadbackView::res() const { return *resPtr; }
    bool& SectionReadbackView::phase15Initialized() const { return *phase15InitializedPtr; }
    std::unique_ptr<BiomeGpuExecutor>& SectionReadbackView::biomeGpuExecutor() const { return *biomeGpuExecutorSlot; }
#if CRUST_GPU_DEBUG_READBACK
    uint32_t& SectionReadbackView::densityOutputChannelCount() const { return *densityOutputChannelCountPtr; }
    std::unique_ptr<AquiferGridGpuExecutor>& SectionReadbackView::aquiferGridExecutor() const { return *aquiferGridExecutorSlot; }
    AquiferGridBuildResult& SectionReadbackView::lastAquiferBuildResult() const { return *lastAquiferBuildResultPtr; }
    bool& SectionReadbackView::phase25Initialized() const { return *phase25InitializedPtr; }
#endif

    // ---- SectionReadback ----

    SectionReadback::SectionReadback(SectionReadbackView view) : m_view(view) {}

    GpuResult SectionReadback::waitAndReadback(
        uint32_t frameIndex, void *outputBuffer, size_t outputOffset)
    {
      if (frameIndex >= m_view.frameRing().frameCount())
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_view.frameRing().frame(frameIndex);
      if (!frame.submitted)
        return GpuResult::Success; // 未提交,無需等待

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待 GPU 完成 (Timeline Semaphore 或 Fence)
      if (m_view.frameRing().useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
      {
        GpuResult wr = core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
        if (wr != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] waitAndReadback timeline wait failed");
          m_view.deviceLost() = true;
          return GpuResult::ErrorDeviceLost;
        }
      }
      else
      {
        VkResult vr = vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] waitAndReadback fence failed: %d", (int)vr);
          m_view.deviceLost() = (vr == VK_ERROR_DEVICE_LOST);
          return GpuResult::ErrorDeviceLost;
        }
      }

      // Transfer Queue 提交失敗: staging buffer 沒有收到 copy, 數據不可用
      if (frame.transferFailed)
      {
        GPU_LOG_WARN("[TripleBuffer] Frame %u readback skipped (transfer submit failed)", frameIndex);
        m_view.frameRing().resetFrameSubmitState(frame);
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

        const size_t sectionDataSize = m_view.layout().sectionOutputStride;
        const size_t blocksOffset = m_view.layout().sectionBlockOffset;
        const size_t blocksSize = m_view.layout().sectionBlockBytes;

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < frame.columns.size(); col++)
        {
          uint32_t readyMask = frame.columns[col].getReadySectionMask();
          for (uint32_t secY = 0; secY < m_view.layout().sectionsPerColumn; secY++)
          {
            if ((readyMask & (1u << secY)) == 0)
              continue;
            const uint16_t *src = gpuBlocks + outputSectionIdx * m_view.layout().blocksPerSection;
            uint8_t *dst = outData + outputSectionIdx * sectionDataSize;
            std::memcpy(dst + blocksOffset, src, blocksSize);
            outputSectionIdx++;
          }
        }
        if (needsUnmap)
          vmaUnmapMemory(allocator, frame.blockStagingBuffer.allocation);
        GPU_LOG_DEBUG("[TripleBuffer] Frame %u readback: %u sections", frameIndex, outputSectionIdx);
      }

      m_view.frameRing().resetFrameSubmitState(frame);
      if (m_view.frameRing().framesInFlight() > 0)
        m_view.frameRing().decFramesInFlight();
      return GpuResult::Success;
    }

    // ========================================================================
    // mapBlockStagingBuffer / unmapBlockStagingBuffer: 直接映射讀回
    // 持久映射 staging buffer 优先, 回退到 vmaMapMemory
    // ========================================================================
    const uint16_t *SectionReadback::mapBlockStagingBuffer(uint32_t frameIndex)
    {
      if (frameIndex >= m_view.frameRing().frameCount())
        return nullptr;
      auto &frame = m_view.frameRing().frame(frameIndex);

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

    void SectionReadback::unmapBlockStagingBuffer(uint32_t frameIndex)
    {
      if (frameIndex >= m_view.frameRing().frameCount())
        return;
      auto &frame = m_view.frameRing().frame(frameIndex);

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
    GpuResult SectionReadback::readbackBiomeResultsForFrame(
        uint32_t frameIndex, size_t sectionCount,
        uint16_t *outPalettes, uint8_t *outIndices, uint16_t *outPaletteSizes)
    {
      if (frameIndex >= m_view.frameRing().frameCount())
        return GpuResult::ErrorInvalidParameter;

      auto &frame = m_view.frameRing().frame(frameIndex);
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
    GpuResult SectionReadback::waitAllFrames()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      for (uint32_t i = 0; i < m_view.frameRing().frameCount(); i++)
      {
        auto &frame = m_view.frameRing().frame(i);
        if (frame.submitted)
        {
          if (m_view.frameRing().useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
          {
            GpuResult wr = core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
            if (wr != GpuResult::Success)
            {
              GPU_LOG_ERROR("[TripleBuffer] waitAllFrames timeline wait failed for frame %u", i);
              m_view.deviceLost() = true;
              return GpuResult::ErrorDeviceLost;
            }
          }
          else
          {
            VkResult vr = vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
            if (vr != VK_SUCCESS)
            {
              GPU_LOG_ERROR("[TripleBuffer] waitAllFrames fence wait failed for frame %u: %d", i, (int)vr);
              m_view.deviceLost() = (vr == VK_ERROR_DEVICE_LOST);
              return m_view.deviceLost() ? GpuResult::ErrorDeviceLost : GpuResult::ErrorFenceSignalFailed;
            }
          }
          m_view.frameRing().resetFrameSubmitState(frame);
        }
      }
      m_view.frameRing().setFramesInFlight(0);
      return GpuResult::Success;
    }

    // ========================================================================
    // readbackBiomeResults: 傳統同步路徑的完整 Biome 回讀
    // ========================================================================
    GpuResult SectionReadback::readbackBiomeResults(
        size_t sectionCount,
        uint16_t *outPalettes,
        uint8_t *outIndices,
        uint16_t *outPaletteSizes)
    {
      if (!m_view.phase15Initialized() || !m_view.biomeGpuExecutor())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Phase 1.5 not initialized, cannot readback biomes");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0 || !outPalettes || !outIndices || !outPaletteSizes)
      {
        return GpuResult::Success;
      }

      // 分配臨時緩衝區存儲原始 biome ID
      std::vector<uint32_t> rawBiomes(sectionCount * m_view.layout().biomeSamplesPerSection);
      GpuResult result = m_view.biomeGpuExecutor()->readbackResults(sectionCount, rawBiomes.data());
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to readback raw biome results: %d",
                      static_cast<int>(result));
        return result;
      }

      // 轉換為調色盤格式
      const size_t quartsPerSection = m_view.layout().biomeSamplesPerSection;
      const size_t maxPaletteSize = m_view.layout().biomePaletteCapacity;

      for (size_t s = 0; s < sectionCount; ++s)
      {
        // 構建調色盤
        std::unordered_map<uint32_t, uint8_t> biomeToIndex;
        uint16_t paletteSize = 0;

        uint16_t *sectionPalette = outPalettes + s * maxPaletteSize;
        uint8_t *sectionIndices = outIndices + s * quartsPerSection;

        for (size_t q = 0; q < quartsPerSection; ++q)
        {
          uint32_t biomeId = rawBiomes[s * quartsPerSection + q];

          auto it = biomeToIndex.find(biomeId);
          if (it == biomeToIndex.end())
          {
            // 新 biome，加入調色盤
            if (paletteSize < maxPaletteSize)
            {
              biomeToIndex[biomeId] = static_cast<uint8_t>(paletteSize);
              sectionPalette[paletteSize] = static_cast<uint16_t>(biomeId & 0xFFFF);
              sectionIndices[q] = static_cast<uint8_t>(paletteSize);
              paletteSize++;
            }
            else
            {
              // 調色盤已滿，使用最後一個
              GPU_LOG_WARN("[SectionGpuExecutor] Section %zu has more than %zu unique biomes", s, maxPaletteSize);
              sectionIndices[q] = static_cast<uint8_t>(maxPaletteSize - 1);
            }
          }
          else
          {
            sectionIndices[q] = it->second;
          }
        }

        outPaletteSizes[s] = paletteSize;
      }

      GPU_LOG_DEBUG("[SectionGpuExecutor] Biome readback completed: %zu sections", sectionCount);
      return GpuResult::Success;
    }

    GpuResult SectionReadback::readbackBiomeResultsRaw(
        size_t sectionCount,
        uint32_t *outBiomes)
    {
      if (!m_view.phase15Initialized() || !m_view.biomeGpuExecutor())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Phase 1.5 not initialized, cannot readback biomes");
        return GpuResult::ErrorNotInitialized;
      }

      return m_view.biomeGpuExecutor()->readbackResults(sectionCount, outBiomes);
    }

    // ============================================================================
    // Density 結果讀取 (用於調試)
    // ============================================================================

#if CRUST_GPU_DEBUG_READBACK
    GpuResult SectionReadback::readbackDensityResults(
        size_t sectionCount,
        float *outDensity,
        size_t samplesPerSection)
    {
      if (!m_view.res().densityOutputSSBO.isValid())
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Density output SSBO invalid");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0 || outDensity == nullptr)
      {
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map density output SSBO
      void *mappedData = nullptr;
      vmaMapMemory(allocator, m_view.res().densityOutputSSBO.allocation, &mappedData);

      const float *gpuDensity = static_cast<const float *>(mappedData);

      // 複製數據
      size_t totalSamples = sectionCount * samplesPerSection;
      std::memcpy(outDensity, gpuDensity, totalSamples * sizeof(float));

      vmaUnmapMemory(allocator, m_view.res().densityOutputSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Density readback completed: %zu sections × %zu samples",
                    sectionCount, samplesPerSection);
      return GpuResult::Success;
    }
#endif // CRUST_GPU_DEBUG_READBACK

    // ============================================================================
    // 多通道 Density 結果讀取 (用於調試)
    // ============================================================================

#if CRUST_GPU_DEBUG_READBACK
    SectionGpuExecutor::DensityChannelInfo SectionGpuExecutor::getDensityChannelInfo() const
    {
      DensityChannelInfo info{};
      info.channelCount = m_densityOutputChannelCount;
      info.samplesPerSection = m_layout.densityValuesPerSection; // 16×16×16 per-block evaluation
      info.channelStride = m_layout.densityChannelStrideFloats();
      info.totalFloats = info.channelStride * info.channelCount;
      return info;
    }

    GpuResult SectionReadback::readbackDensityAllChannels(
        size_t sectionCount,
        float *outData,
        size_t samplesPerSection)
    {
      if (!m_view.res().densityOutputSSBO.isValid())
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Density output SSBO invalid");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0 || outData == nullptr)
      {
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map density output SSBO
      void *mappedData = nullptr;
      vmaMapMemory(allocator, m_view.res().densityOutputSSBO.allocation, &mappedData);

      const float *gpuData = static_cast<const float *>(mappedData);

      // SSBO 佈局: [density...][veinToggle...][veinRidged...]
      // 每個通道: samplesPerSection × MAX_SECTIONS_PER_BATCH
      size_t channelStride = m_view.layout().densityChannelStrideFloats();

      // 為每個通道複製數據
      for (uint32_t channel = 0; channel < m_view.densityOutputChannelCount(); channel++)
      {
        size_t srcOffset = channel * channelStride;
        size_t dstOffset = channel * sectionCount * samplesPerSection;
        size_t copySize = sectionCount * samplesPerSection;

        std::memcpy(outData + dstOffset, gpuData + srcOffset, copySize * sizeof(float));
      }

      vmaUnmapMemory(allocator, m_view.res().densityOutputSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Multi-channel density readback completed: %zu sections × %zu samples × %u channels",
                    sectionCount, samplesPerSection, m_view.densityOutputChannelCount());
      return GpuResult::Success;
    }
#endif // CRUST_GPU_DEBUG_READBACK

    // ============================================================================
    // [DEBUG] Interpolated Cache 读取 (Legacy - 當前架構不再使用)
    // ============================================================================
    // Note: 此函數保留供調試用途，但當前架構中 Phase 3 不再使用
    // Phase 1 的 Interpolated Cache。Density、veinToggle、veinRidged 均從
    // Phase 2 多通道輸出讀取。

#if CRUST_GPU_DEBUG_READBACK
    size_t SectionReadback::debugReadbackInterpCache(float *outData, size_t maxFloats)
    {
      if (!m_view.res().interpCacheSSBO.isValid())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] InterpCache SSBO invalid");
        return 0;
      }

      if (outData == nullptr || maxFloats == 0)
      {
        return 0;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map interp cache SSBO
      void *mappedData = nullptr;
      VkResult mapResult = vmaMapMemory(allocator, m_view.res().interpCacheSSBO.allocation, &mappedData);
      if (mapResult != VK_SUCCESS || mappedData == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map InterpCache SSBO: VkResult=%d", mapResult);
        return 0;
      }

      const float *gpuData = static_cast<const float *>(mappedData);
      size_t ssboFloats = m_view.res().interpCacheSSBO.size / sizeof(float);
      size_t copyCount = std::min(maxFloats, ssboFloats);

      std::memcpy(outData, gpuData, copyCount * sizeof(float));

      vmaUnmapMemory(allocator, m_view.res().interpCacheSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] InterpCache readback: %zu floats (SSBO size: %zu bytes)",
                    copyCount, m_view.res().interpCacheSSBO.size);
      return copyCount;
    }

    InterpCacheInfo SectionGpuExecutor::getInterpCacheInfo() const
    {
      return m_interpCacheInfo;
    }

    // ============================================================================
    // [DEBUG] Phase 2.5 Aquifer Grid 讀取
    // ============================================================================

    GpuResult SectionReadback::debugReadbackAquiferGrid(std::vector<AquiferGridPoint> &outData)
    {
      if (!m_view.phase25Initialized() || !m_view.aquiferGridExecutor() || !m_view.aquiferGridExecutor()->isInitialized())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Phase 2.5 not initialized, cannot readback AquiferGrid");
        outData.clear();
        return GpuResult::ErrorNotInitialized;
      }

      if (m_view.lastAquiferBuildResult().totalGridPoints == 0)
      {
        GPU_LOG_DEBUG("[SectionGpuExecutor] No AquiferGrid points to readback");
        outData.clear();
        return GpuResult::Success;
      }

      // 使用 AquiferGridGpuExecutor 的 debugReadOutput 方法
      GpuResult result = m_view.aquiferGridExecutor()->debugReadOutput(m_view.lastAquiferBuildResult(), outData);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to readback AquiferGrid: %d", static_cast<int>(result));
        return result;
      }

      GPU_LOG_DEBUG("[SectionGpuExecutor] AquiferGrid readback completed: %zu points", outData.size());
      return GpuResult::Success;
    }

#endif // CRUST_GPU_DEBUG_READBACK

  } // namespace gpu
} // namespace crust
