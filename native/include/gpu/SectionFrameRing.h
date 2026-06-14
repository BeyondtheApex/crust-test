/**
 * @file SectionFrameRing.h
 * @brief Per-frame resource types for SectionGpuExecutor.
 */

#ifndef CRUST_SECTION_FRAME_RING_H
#define CRUST_SECTION_FRAME_RING_H

#include "gpu/FlatTaskBuilder.h"
#include "gpu/GpuCommon.h"
#include "gpu/ResourceSystem.h"
#include "gpu/SectionBatchQueue.h"

#include <cstdint>
#include <vector>

namespace crust
{
  namespace gpu
  {
    class GpuRegionCache2DPool;

    // ============================================================================
    // Swappable GPU resources
    // ============================================================================

    /**
     * @struct MutableGpuResources
     * @brief GPU resources currently swapped between default and per-frame use.
     *
     * This remains a transitional bridge while `SectionGpuExecutor` is split.
     * The long-term goal is to pass explicit frame resource views instead of
     * switching a mutable `m_res` pointer.
     */
    struct MutableGpuResources
    {
      // ====== Command / Sync ======
      VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
      VkFence fence = VK_NULL_HANDLE;

#if !CRUST_GPU_DEBUG_READBACK
      VkEvent phase1CompleteEvent = VK_NULL_HANDLE;
      VkEvent phase2CompleteEvent = VK_NULL_HANDLE;
      VkEvent phase25CompleteEvent = VK_NULL_HANDLE;
#endif

      // ====== Phase 1 Interp resources ======
      GpuBuffer phase1TaskSSBO;
      GpuBuffer phase1PrefixSumSSBO;
      GpuBuffer phase1IndirectBuffer;
      GpuBuffer phase1GlobalConfigUBO;
      GpuBuffer interpCacheSSBO;
      GpuBuffer columnInfoSSBO;
      GpuBuffer cacheAllInCellSSBO;
      VkDescriptorSet phase1InterpDescriptor = VK_NULL_HANDLE;

      // ====== Phase 2 Density resources ======
      GpuBuffer densityOutputSSBO;
      GpuBuffer phase2TaskSSBO;
      GpuBuffer phase2PrefixSumSSBO;
      GpuBuffer phase2IndirectBuffer;
      GpuBuffer phase2GlobalConfigUBO;
      VkDescriptorSet phase2Descriptor = VK_NULL_HANDLE;

      // ====== Beardifier resources ======
      GpuBuffer beardifierSSBO;
      VkDescriptorSet beardifierDescriptor = VK_NULL_HANDLE;

      // ====== Phase 3 Block Generation resources ======
      GpuBuffer blockOutputSSBO;
      GpuBuffer phase3TaskSSBO;
      GpuBuffer phase3PrefixSumSSBO;
      GpuBuffer phase3IndirectBuffer;
      VkDescriptorSet phase3Descriptor = VK_NULL_HANDLE;

      // ====== Task metadata ======
      FlatTaskBuildResult flatTaskResult;
    };

    // ============================================================================
    // Multi-frame support
    // ============================================================================

    /// Maximum simultaneous frames in flight for the current Section executor.
    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 3;

    /**
     * @struct FrameContext
     * @brief Per-frame GPU resource context.
     */
    struct FrameContext
    {
      // ====== Command Pool (per-frame, not in MutableGpuResources) ======
      VkCommandPool commandPool = VK_NULL_HANDLE;

      // ====== Swappable resources ======
      MutableGpuResources res;

      // ====== Phase 3 Block Staging ======
      GpuBuffer blockStagingBuffer;

      // ====== Phase 2.5 Aquifer Grid resources ======
      GpuBuffer aquiferTaskSSBO;
      GpuBuffer aquiferPrefixSumSSBO;
      GpuBuffer aquiferOutputSSBO;
      GpuBuffer aquiferIndirectSSBO;

      // ====== Phase 1.5 Biome resources ======
      GpuBuffer biomeTaskSSBO;
      GpuBuffer biomePrefixSumSSBO;
      GpuBuffer biomeOutputSSBO;
      GpuBuffer biomeStagingBuffer;
      GpuBuffer biomeIndirectBuffer;
      GpuBuffer biomeGlobalConfigUBO;
      GpuBuffer biomeColumnInfoSSBO;

      // ====== Per-frame descriptor sets outside MutableGpuResources ======
      VkDescriptorSet aquiferDescriptor = VK_NULL_HANDLE;
      VkDescriptorSet biomeDescriptor = VK_NULL_HANDLE;

      // ====== Per-frame metadata ======
      bool submitted = false;
      size_t totalSections = 0;
      std::vector<ChunkColumnTaskGroup> columns;

      // ====== VE triple-buffer resources ======
      GpuBuffer veParamsBuffer;
      VkDescriptorSet veClassifyDescSet = VK_NULL_HANDLE;
      VkEvent veCompleteEvent = VK_NULL_HANDLE;
      size_t veRegionCount = 0;
      bool needsCrossFrameVESync = false;

      // ====== In-flight Region Pool slot protection ======
      std::vector<uint32_t> pinnedRegionSlots;

      // ====== Transfer Queue async copy ======
      VkCommandPool transferCommandPool = VK_NULL_HANDLE;
      VkCommandBuffer transferCommandBuffer = VK_NULL_HANDLE;
      bool transferSubmitted = false;
      bool transferFailed = false;

      // ====== Timeline semaphore ======
      VkSemaphore timelineSemaphore = VK_NULL_HANDLE;
      uint64_t timelineValue = 0;
    };

    void unpinFrameRegionSlots(FrameContext &frame, GpuRegionCache2DPool *regionPool);
    void resetFrameSubmitState(FrameContext &frame);
    void abortFrameSubmit(FrameContext &frame, GpuRegionCache2DPool *regionPool);
    GpuResult restoreSignaledFrameFence(FrameContext &frame, VkDevice device);

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_FRAME_RING_H
