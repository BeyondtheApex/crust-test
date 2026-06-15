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
    class VerticalExistenceGpuExecutor;
    class AquiferGridGpuExecutor;
    class BiomeGpuExecutor;
    struct MutableGpuResources;

    /// Dependencies needed by SectionFrameRing to create/destroy per-frame resources.
    /// Passed explicitly instead of reaching back into SectionGpuExecutor state.
    struct SectionFrameContextDeps
    {
      bool initialized = false;
      VerticalExistenceGpuExecutor* veExecutor = nullptr;
      const MutableGpuResources* defaultResources = nullptr;
      bool hasBeardifier = false;
      AquiferGridGpuExecutor* aquiferGridExecutor = nullptr;
      BiomeGpuExecutor* biomeGpuExecutor = nullptr;
      GpuRegionCache2DPool* regionCache2dPool = nullptr;
      GpuRegionCache2DPool* regionPool = nullptr;
      VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSetLayout phase1InterpSetLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout phase2SetLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout phase3SetLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout beardifierSetLayout = VK_NULL_HANDLE;
      const NoiseSSBOBundle* noiseBundle = nullptr;
    };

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
      VkCommandBuffer commandBufferAux = VK_NULL_HANDLE; // 并行 aux CB (Phase 2.5 + 1.5)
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

      // ====== Phase 3 separate CB (waits for main + aux semaphores) ======
      VkCommandBuffer commandBufferPhase3 = VK_NULL_HANDLE;

      // ====== VE dispatch CB (parallel path: VE runs first, signals timeline) ======
      VkCommandBuffer commandBufferVE = VK_NULL_HANDLE;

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

      // ====== Aux timeline semaphore (signals Phase 2.5+1.5 completion) ======
      VkSemaphore semAuxDone = VK_NULL_HANDLE;
      uint64_t auxTimelineValue = 0;

      // ====== Merged upload heap (P1: Phase 1/2/3 task+prefix+indirect+config in one buffer) ======
      GpuBuffer uploadHeap;
      VkDeviceSize phase1UploadOffset = 0;
      VkDeviceSize phase2UploadOffset = 0;
      VkDeviceSize phase3UploadOffset = 0;
      // sub-offsets within each phase's region:
      VkDeviceSize phase1TaskOff = 0, phase1PrefixOff = 0, phase1IndirectOff = 0, phase1ConfigOff = 0;
      VkDeviceSize phase2TaskOff = 0, phase2PrefixOff = 0, phase2IndirectOff = 0, phase2ConfigOff = 0;
      VkDeviceSize phase3TaskOff = 0, phase3PrefixOff = 0, phase3IndirectOff = 0;
      // Aquifer + Biome offsets (populated if executors are initialized)
      VkDeviceSize aqTaskOff = 0, aqPrefixOff = 0, aqIndirectOff = 0;
      VkDeviceSize biomeTaskOff = 0, biomePrefixOff = 0, biomeIndirectOff = 0, biomeConfigOff = 0;
      bool hasAquiferHeap = false, hasBiomeHeap = false;
    };

    class SectionFrameRing
    {
    public:
      FrameContext& frame(uint32_t i) { return m_frames[i]; }
      const FrameContext& frame(uint32_t i) const { return m_frames[i]; }
      FrameContext* frames() { return m_frames; }
      const FrameContext* frames() const { return m_frames; }
      uint32_t frameCount() const { return m_frameCount; }
      void setFrameCount(uint32_t v) { m_frameCount = v; }
      uint32_t currentFrame() const { return m_currentFrame; }
      void setCurrentFrame(uint32_t v) { m_currentFrame = v; }
      uint32_t framesInFlight() const { return m_framesInFlight; }
      void incFramesInFlight() { m_framesInFlight++; }
      void decFramesInFlight() { if (m_framesInFlight > 0) m_framesInFlight--; }
      void setFramesInFlight(uint32_t v) { m_framesInFlight = v; }
      uint32_t oldestPendingFrame() const { return m_oldestPendingFrame; }
      void setOldestPendingFrame(uint32_t v) { m_oldestPendingFrame = v; }
      bool isMultiFrameInitialized() const { return m_multiFrameInitialized; }
      void setMultiFrameInitialized(bool v) { m_multiFrameInitialized = v; }
      bool useTransferQueue() const { return m_useTransferQueue; }
      void setUseTransferQueue(bool v) { m_useTransferQueue = v; }
      bool useTimelineSemaphore() const { return m_useTimelineSemaphore; }
      void setUseTimelineSemaphore(bool v) { m_useTimelineSemaphore = v; }

      void unpinFrameRegionSlots(FrameContext& f, GpuRegionCache2DPool* pool);
      void resetFrameSubmitState(FrameContext& f);
      void abortFrameSubmit(FrameContext& f, GpuRegionCache2DPool* pool);
      GpuResult restoreSignaledFrameFence(FrameContext& f, VkDevice device);

      /// Create per-frame resources for all frames.
      GpuResult createFrameContexts(uint32_t frameCount, const SectionFrameContextDeps& deps);

      /// Destroy all per-frame resources.
      void destroyFrameContexts(const SectionFrameContextDeps& deps);

    private:
      FrameContext m_frames[MAX_FRAMES_IN_FLIGHT];
      uint32_t m_frameCount = 1;
      uint32_t m_currentFrame = 0;
      uint32_t m_framesInFlight = 0;
      uint32_t m_oldestPendingFrame = 0;
      bool m_multiFrameInitialized = false;
      bool m_useTransferQueue = false;
      bool m_useTimelineSemaphore = false;
      GpuResult createFrameDescriptorSets(uint32_t frameIndex, const SectionFrameContextDeps& deps);
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_FRAME_RING_H
