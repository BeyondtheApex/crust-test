#include "gpu/SectionGpuExecutor.h"

#include "gpu/GpuRegionCache2DPool.h"


namespace crust
{
  namespace gpu
  {
    class DescriptorWriteBuilder
    {
    public:
      explicit DescriptorWriteBuilder(VkDescriptorSet set)
          : m_set(set)
      {
      }

      void reserve(size_t count)
      {
        m_entries.reserve(count);
      }

      void addBuffer(uint32_t binding, VkDescriptorType type, const GpuBuffer &buffer)
      {
        if (!buffer.isValid())
          return;
        addBuffer(binding, type, buffer.buffer, buffer.size);
      }

      void addBuffer(uint32_t binding, VkDescriptorType type, VkBuffer buffer, VkDeviceSize size,
                     VkDeviceSize offset = 0)
      {
        if (buffer == VK_NULL_HANDLE || size == 0)
          return;
        Entry entry = {};
        entry.binding = binding;
        entry.type = type;
        entry.info = {buffer, offset, size};
        m_entries.push_back(entry);
      }

      void update(VkDevice device) const
      {
        if (m_entries.empty())
          return;

        std::vector<VkWriteDescriptorSet> writes;
        writes.reserve(m_entries.size());
        for (const auto &entry : m_entries)
        {
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set;
          write.dstBinding = entry.binding;
          write.descriptorCount = 1;
          write.descriptorType = entry.type;
          write.pBufferInfo = &entry.info;
          writes.push_back(write);
        }
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
      }

    private:
      struct Entry
      {
        uint32_t binding = 0;
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        VkDescriptorBufferInfo info = {};
      };

      VkDescriptorSet m_set = VK_NULL_HANDLE;
      std::vector<Entry> m_entries;
    };


    GpuResult SectionFrameRing::createFrameContexts(uint32_t frameCount, const SectionFrameContextDeps& deps)
    {
      if (!deps.initialized)
        return GpuResult::ErrorNotInitialized;

      if (frameCount < 1 || frameCount > MAX_FRAMES_IN_FLIGHT)
      {
        GPU_LOG_ERROR("[TripleBuffer] Invalid frame count: %u (max %u)", frameCount, MAX_FRAMES_IN_FLIGHT);
        return GpuResult::ErrorInvalidParameter;
      }

      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      setFrameCount(frameCount);
      auto fail = [&](GpuResult result) -> GpuResult
      {
        GPU_LOG_ERROR("[TripleBuffer] Frame context creation failed, rolling back partial resources");
        destroyFrameContexts(deps);
        setFrameCount(1);
        setCurrentFrame(0);
        setFramesInFlight(0);
        setOldestPendingFrame(0);
        setMultiFrameInitialized(false);
        return result;
      };

      // 能力检测: 决定优化路径
      const auto &caps = core.getDeviceCapabilities();
      setUseTimelineSemaphore(caps.supportsTimelineSemaphores);
      // Transfer queue path currently synchronizes compute/copy with timeline semaphores.
      // Without timeline support, keep readback copies in the compute command buffer.
      setUseTransferQueue(core.hasTransferQueue() &&
                                      caps.hasDedicatedTransferQueue &&
                                      caps.supportsTimelineSemaphores);

      GPU_LOG_INFO("[TripleBuffer] Optimization: TransferQueue=%s, TimelineSem=%s",
                   useTransferQueue() ? "ON" : "OFF",
                   useTimelineSemaphore() ? "ON" : "OFF");

      for (uint32_t i = 0; i < frameCount; i++)
      {
        auto &frame = this->frame(i);

        // --- Command Pool + Buffer ---
        VkCommandPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value();
        if (vkCreateCommandPool(device, &poolInfo, nullptr, &frame.commandPool) != VK_SUCCESS)
          return fail(GpuResult::ErrorCommandBufferFailed);

        VkCommandBufferAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = frame.commandPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        if (vkAllocateCommandBuffers(device, &allocInfo, &frame.res.commandBuffer) != VK_SUCCESS)
          return fail(GpuResult::ErrorCommandBufferFailed);

        // --- Aux Command Buffer (Phase 2.5 + 1.5, 并行 queue 提交) ---
        if (core.hasComputeQueue2())
        {
          VkCommandBufferAllocateInfo auxAllocInfo = {};
          auxAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
          auxAllocInfo.commandPool = frame.commandPool;
          auxAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
          auxAllocInfo.commandBufferCount = 1;
          if (vkAllocateCommandBuffers(device, &auxAllocInfo, &frame.res.commandBufferAux) != VK_SUCCESS)
            return fail(GpuResult::ErrorCommandBufferFailed);

          // Phase 3 CB (waits for main + aux timeline signals before executing)
          if (vkAllocateCommandBuffers(device, &auxAllocInfo, &frame.commandBufferPhase3) != VK_SUCCESS)
            return fail(GpuResult::ErrorCommandBufferFailed);

          // VE CB (runs before main & aux, signals timeline value 1)
          if (vkAllocateCommandBuffers(device, &auxAllocInfo, &frame.commandBufferVE) != VK_SUCCESS)
            return fail(GpuResult::ErrorCommandBufferFailed);
        }

        // --- Fence (signaled 初始狀態,第一次 wait 不阻塞) ---
        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(device, &fenceInfo, nullptr, &frame.res.fence) != VK_SUCCESS)
          return fail(GpuResult::ErrorFenceSignalFailed);

#if !CRUST_GPU_DEBUG_READBACK
        // --- VkEvent (Phase 並行控制) ---
        VkEventCreateInfo eventInfo = {};
        eventInfo.sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO;
        if (vkCreateEvent(device, &eventInfo, nullptr, &frame.res.phase1CompleteEvent) != VK_SUCCESS)
          return fail(GpuResult::ErrorFenceSignalFailed);
        if (vkCreateEvent(device, &eventInfo, nullptr, &frame.res.phase2CompleteEvent) != VK_SUCCESS)
          return fail(GpuResult::ErrorFenceSignalFailed);
        if (vkCreateEvent(device, &eventInfo, nullptr, &frame.res.phase25CompleteEvent) != VK_SUCCESS)
          return fail(GpuResult::ErrorFenceSignalFailed);

        // --- VkEvent: VE → Section 同步 ---
        if (vkCreateEvent(device, &eventInfo, nullptr, &frame.veCompleteEvent) != VK_SUCCESS)
          return fail(GpuResult::ErrorFenceSignalFailed);
#endif

        // --- Transfer Queue 資源 (P1 優化) ---
        if (useTransferQueue())
        {
          VkCommandPoolCreateInfo transferPoolInfo = {};
          transferPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
          transferPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
          transferPoolInfo.queueFamilyIndex = core.getQueueFamilyIndices().transferFamily.value();
          if (vkCreateCommandPool(device, &transferPoolInfo, nullptr, &frame.transferCommandPool) != VK_SUCCESS)
          {
            GPU_LOG_WARN("[TripleBuffer] Transfer command pool creation failed, falling back");
            setUseTransferQueue(false);
          }
          else
          {
            VkCommandBufferAllocateInfo transferAllocInfo = {};
            transferAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            transferAllocInfo.commandPool = frame.transferCommandPool;
            transferAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            transferAllocInfo.commandBufferCount = 1;
            if (vkAllocateCommandBuffers(device, &transferAllocInfo, &frame.transferCommandBuffer) != VK_SUCCESS)
            {
              GPU_LOG_WARN("[TripleBuffer] Transfer command buffer allocation failed, falling back");
              vkDestroyCommandPool(device, frame.transferCommandPool, nullptr);
              frame.transferCommandPool = VK_NULL_HANDLE;
              setUseTransferQueue(false);
            }
          }
        }

        // --- Timeline Semaphore (P1 優化) ---
        if (useTimelineSemaphore())
        {
          GpuResult tsr = core.createTimelineSemaphore(0, &frame.timelineSemaphore);
          if (tsr != GpuResult::Success)
          {
            GPU_LOG_WARN("[TripleBuffer] Timeline semaphore creation failed, falling back to fence");
            setUseTimelineSemaphore(false);
          }
          frame.timelineValue = 0;

          // Aux timeline semaphore (Phase 2.5+1.5 completion signal)
          if (core.hasComputeQueue2())
          {
            GpuResult tsr2 = core.createTimelineSemaphore(0, &frame.semAuxDone);
            if (tsr2 != GpuResult::Success)
            {
              GPU_LOG_WARN("[TripleBuffer] Aux timeline semaphore creation failed");
              frame.semAuxDone = VK_NULL_HANDLE;
            }
            else
            {
              frame.auxTimelineValue = 0;
            }
          }
        }

        // --- VE per-frame 資源 ---
        if (deps.veExecutor && deps.veExecutor->isInitialized())
        {
          // VE Params Buffer (per-frame)
          VkDeviceSize veParamsSize = sizeof(VerticalScanParamsUBO) * deps.veExecutor->getMaxBatchSize();
          auto r = resources.createBuffer(veParamsSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.veParamsBuffer);
          if (r != GpuResult::Success)
            return fail(r);

          // VE Descriptor Set (per-frame, 綁定到此幀的 params buffer)
          r = deps.veExecutor->createFrameVEDescriptorSet(
              frame.veParamsBuffer.buffer, frame.veClassifyDescSet);
          if (r != GpuResult::Success)
            return fail(r);

          GPU_LOG_INFO("[TripleBuffer] Frame %u: VE params buffer + descriptor set created", i);
        }

        // --- Phase 1 Interp SSBO (與舊代碼相同大小) ---
        GpuResult r;
        if (deps.defaultResources->phase1TaskSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->phase1TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase1TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase1PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase1PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase1IndirectBuffer.size, BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase1IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase1GlobalConfigUBO.size, BufferUsage::UniformBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase1GlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (deps.defaultResources->interpCacheSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->interpCacheSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.interpCacheSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (deps.defaultResources->columnInfoSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.columnInfoSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (deps.defaultResources->cacheAllInCellSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->cacheAllInCellSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.cacheAllInCellSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Phase 2 Density SSBO ---
        if (deps.defaultResources->densityOutputSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->densityOutputSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.densityOutputSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (deps.defaultResources->phase2TaskSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->phase2TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase2TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase2PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase2PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase2IndirectBuffer.size, BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase2IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase2GlobalConfigUBO.size, BufferUsage::UniformBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase2GlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Beardifier SSBO (per-frame) ---
        if (deps.hasBeardifier && deps.defaultResources->beardifierSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->beardifierSSBO.size,
                                     BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped,
                                     &frame.res.beardifierSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        GPU_LOG_INFO("[TripleBuffer] Frame %u: Command/Fence/Phase1/Phase2 resources created", i);
      }

      // Phase 3 + Aquifer + Biome 資源 (第二段)
      for (uint32_t i = 0; i < frameCount; i++)
      {
        auto &frame = this->frame(i);
        GpuResult r;

        // --- Phase 3 Block Output (DEVICE_LOCAL + Staging) ---
        if (deps.defaultResources->blockOutputSSBO.isValid())
        {
          // GPU 端 DEVICE_LOCAL + CPU 端持久映射 Staging
          r = resources.createBuffer(deps.defaultResources->blockOutputSSBO.size,
                                     BufferUsage::StorageBuffer | BufferUsage::TransferSrc | BufferUsage::TransferDst | BufferUsage::DeviceLocal,
                                     &frame.res.blockOutputSSBO);
          if (r != GpuResult::Success)
            return fail(r);

          r = resources.createReadbackBufferPersistent(deps.defaultResources->blockOutputSSBO.size, &frame.blockStagingBuffer);
          if (r != GpuResult::Success)
            return fail(r);

          // Phase 3 Task/PrefixSum/Indirect
          r = resources.createBuffer(deps.defaultResources->phase3TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase3TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase3PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase3PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase3IndirectBuffer.size, BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.res.phase3IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Phase 2.5 Aquifer Grid ---
        if (deps.aquiferGridExecutor && deps.aquiferGridExecutor->isInitialized())
        {
          const auto &aqOut = deps.aquiferGridExecutor->getOutputSSBO();
          if (aqOut.isValid())
          {
            r = resources.createBuffer(aqOut.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.aquiferOutputSSBO);
            if (r != GpuResult::Success)
              return fail(r);
          }
          // Aquifer Task/PrefixSum/Indirect 也需要每幀獨立
          // 直接從 AquiferGridGpuExecutor 的已有 SSBO 讀取精確大小
          size_t aqTaskSize = deps.aquiferGridExecutor->getTaskSSBO().size;
          size_t aqPrefixSize = deps.aquiferGridExecutor->getPrefixSumSSBO().size;
          size_t aqIndirectSize = deps.aquiferGridExecutor->getIndirectSSBO().size;
          r = resources.createBuffer(aqTaskSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.aquiferTaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(aqPrefixSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.aquiferPrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(aqIndirectSize, BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.aquiferIndirectSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Phase 1.5 Biome ---
        if (deps.biomeGpuExecutor && deps.biomeGpuExecutor->isInitialized())
        {
          const auto &biomeOut = deps.biomeGpuExecutor->getBiomeOutputSSBO();
          if (biomeOut.isValid())
          {
            // DeviceLocal SSBO + 持久映射 Staging
            r = resources.createBuffer(biomeOut.size,
                                       BufferUsage::StorageBuffer | BufferUsage::TransferSrc | BufferUsage::DeviceLocal,
                                       &frame.biomeOutputSSBO);
            if (r != GpuResult::Success)
              return fail(r);
            r = resources.createReadbackBufferPersistent(biomeOut.size, &frame.biomeStagingBuffer);
            if (r != GpuResult::Success)
              return fail(r);
          }
          // Biome Task/PrefixSum/Indirect/Config — 從已有 SSBO 讀取精確大小
          size_t biomeTaskSize = deps.biomeGpuExecutor->getTaskSSBO().size;
          size_t biomePrefixSize = deps.biomeGpuExecutor->getPrefixSumSSBO().size;
          size_t biomeIndirectSize = deps.biomeGpuExecutor->getIndirectBuffer().size;
          size_t biomeConfigSize = deps.biomeGpuExecutor->getGlobalConfigUBO().size;
          r = resources.createBuffer(biomeTaskSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.biomeTaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(biomePrefixSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.biomePrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(biomeIndirectSize, BufferUsage::IndirectBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.biomeIndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(biomeConfigSize, BufferUsage::UniformBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.biomeGlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
          if (deps.defaultResources->columnInfoSSBO.isValid())
          {
            r = resources.createBuffer(deps.defaultResources->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::PersistentMapped, &frame.biomeColumnInfoSSBO);
            if (r != GpuResult::Success)
              return fail(r);
          }
        }

        GPU_LOG_INFO("[TripleBuffer] Frame %u: Phase3/Aquifer/Biome resources created", i);
      }

      // --- Upload Heap (P1: merge Phase 1/2/3 upload buffers) ---
      {
        static constexpr VkDeviceSize UPLOAD_ALIGN = 256;
        auto alignUp = [](VkDeviceSize v) { return (v + UPLOAD_ALIGN - 1) & ~(UPLOAD_ALIGN - 1); };
        for (uint32_t i = 0; i < frameCount; i++)
        {
          auto &frame = this->frame(i);
          const auto &def = *deps.defaultResources;

          VkDeviceSize p1TaskSz = alignUp(def.phase1TaskSSBO.size);
          VkDeviceSize p1PrefixSz = alignUp(def.phase1PrefixSumSSBO.size);
          VkDeviceSize p1IndirectSz = alignUp(def.phase1IndirectBuffer.size);
          VkDeviceSize p1ConfigSz = alignUp(def.phase1GlobalConfigUBO.size);
          VkDeviceSize p1Total = p1TaskSz + p1PrefixSz + p1IndirectSz + p1ConfigSz;

          VkDeviceSize p2TaskSz = alignUp(def.phase2TaskSSBO.size);
          VkDeviceSize p2PrefixSz = alignUp(def.phase2PrefixSumSSBO.size);
          VkDeviceSize p2IndirectSz = alignUp(def.phase2IndirectBuffer.size);
          VkDeviceSize p2ConfigSz = alignUp(def.phase2GlobalConfigUBO.size);
          VkDeviceSize p2Total = p2TaskSz + p2PrefixSz + p2IndirectSz + p2ConfigSz;

          VkDeviceSize p3TaskSz = alignUp(def.phase3TaskSSBO.size);
          VkDeviceSize p3PrefixSz = alignUp(def.phase3PrefixSumSSBO.size);
          VkDeviceSize p3IndirectSz = alignUp(def.phase3IndirectBuffer.size);
          VkDeviceSize p3Total = p3TaskSz + p3PrefixSz + p3IndirectSz;

          // Aquifer (if initialized): task + prefix + indirect
          VkDeviceSize aqTotal = 0;
          VkDeviceSize aqTaskSz = 0, aqPrefixSz = 0, aqIndirectSz = 0;
          if (deps.aquiferGridExecutor && deps.aquiferGridExecutor->isInitialized())
          {
            aqTaskSz = alignUp(deps.aquiferGridExecutor->getTaskSSBO().size);
            aqPrefixSz = alignUp(deps.aquiferGridExecutor->getPrefixSumSSBO().size);
            aqIndirectSz = alignUp(deps.aquiferGridExecutor->getIndirectSSBO().size);
            aqTotal = aqTaskSz + aqPrefixSz + aqIndirectSz;
          }

          // Biome (if initialized): task + prefix + indirect + config
          VkDeviceSize bioTotal = 0;
          VkDeviceSize bioTaskSz = 0, bioPrefixSz = 0, bioIndirectSz = 0, bioConfigSz = 0;
          if (deps.biomeGpuExecutor && deps.biomeGpuExecutor->isInitialized())
          {
            bioTaskSz = alignUp(deps.biomeGpuExecutor->getTaskSSBO().size);
            bioPrefixSz = alignUp(deps.biomeGpuExecutor->getPrefixSumSSBO().size);
            bioIndirectSz = alignUp(deps.biomeGpuExecutor->getIndirectBuffer().size);
            bioConfigSz = alignUp(deps.biomeGpuExecutor->getGlobalConfigUBO().size);
            bioTotal = bioTaskSz + bioPrefixSz + bioIndirectSz + bioConfigSz;
          }

          VkDeviceSize heapTotal = alignUp(p1Total) + alignUp(p2Total) + alignUp(p3Total)
                                   + alignUp(aqTotal) + alignUp(bioTotal);

          GpuResult r = resources.createBuffer(heapTotal,
              BufferUsage::StorageBuffer | BufferUsage::UniformBuffer | BufferUsage::IndirectBuffer |
              BufferUsage::HostVisible | BufferUsage::PersistentMapped,
              &frame.uploadHeap);
          if (r != GpuResult::Success)
            return fail(r);

          VkDeviceSize cur = 0;
          frame.phase1UploadOffset = cur;
          frame.phase1TaskOff    = cur; cur += p1TaskSz;
          frame.phase1PrefixOff  = cur; cur += p1PrefixSz;
          frame.phase1IndirectOff = cur; cur += p1IndirectSz;
          frame.phase1ConfigOff  = cur; cur += p1ConfigSz;
          cur = alignUp(frame.phase1UploadOffset + p1Total);

          frame.phase2UploadOffset = cur;
          frame.phase2TaskOff    = cur; cur += p2TaskSz;
          frame.phase2PrefixOff  = cur; cur += p2PrefixSz;
          frame.phase2IndirectOff = cur; cur += p2IndirectSz;
          frame.phase2ConfigOff  = cur; cur += p2ConfigSz;
          cur = alignUp(frame.phase2UploadOffset + p2Total);

          frame.phase3UploadOffset = cur;
          frame.phase3TaskOff    = cur; cur += p3TaskSz;
          frame.phase3PrefixOff  = cur; cur += p3PrefixSz;
          frame.phase3IndirectOff = cur; cur += p3IndirectSz;
          cur = alignUp(frame.phase3UploadOffset + p3Total);

          // Aquifer offsets
          if (aqTotal > 0)
          {
            frame.hasAquiferHeap = true;
            frame.aqTaskOff    = cur; cur += aqTaskSz;
            frame.aqPrefixOff  = cur; cur += aqPrefixSz;
            frame.aqIndirectOff = cur; cur += aqIndirectSz;
            cur = alignUp(cur);
          }

          // Biome offsets
          if (bioTotal > 0)
          {
            frame.hasBiomeHeap = true;
            frame.biomeTaskOff    = cur; cur += bioTaskSz;
            frame.biomePrefixOff  = cur; cur += bioPrefixSz;
            frame.biomeIndirectOff = cur; cur += bioIndirectSz;
            frame.biomeConfigOff  = cur; cur += bioConfigSz;
            cur = alignUp(cur);
          }

          // Destroy the individual buffers that were created in loops above (replaced by upload heap).
          resources.destroyBuffer(frame.res.phase1TaskSSBO);
          resources.destroyBuffer(frame.res.phase1PrefixSumSSBO);
          resources.destroyBuffer(frame.res.phase1IndirectBuffer);
          resources.destroyBuffer(frame.res.phase1GlobalConfigUBO);
          resources.destroyBuffer(frame.res.phase2TaskSSBO);
          resources.destroyBuffer(frame.res.phase2PrefixSumSSBO);
          resources.destroyBuffer(frame.res.phase2IndirectBuffer);
          resources.destroyBuffer(frame.res.phase2GlobalConfigUBO);
          resources.destroyBuffer(frame.res.phase3TaskSSBO);
          resources.destroyBuffer(frame.res.phase3PrefixSumSSBO);
          resources.destroyBuffer(frame.res.phase3IndirectBuffer);
          if (frame.hasAquiferHeap)
          {
            resources.destroyBuffer(frame.aquiferTaskSSBO);
            resources.destroyBuffer(frame.aquiferPrefixSumSSBO);
            resources.destroyBuffer(frame.aquiferIndirectSSBO);
          }
          if (frame.hasBiomeHeap)
          {
            resources.destroyBuffer(frame.biomeTaskSSBO);
            resources.destroyBuffer(frame.biomePrefixSumSSBO);
            resources.destroyBuffer(frame.biomeIndirectBuffer);
            resources.destroyBuffer(frame.biomeGlobalConfigUBO);
          }

          auto setSubBuf = [&](GpuBuffer& buf, VkDeviceSize off, VkDeviceSize sz) {
            buf.buffer = frame.uploadHeap.buffer;
            buf.allocation = VK_NULL_HANDLE;
            buf.size = sz;
            buf.offset = off;
            buf.mappedPtr = static_cast<uint8_t*>(frame.uploadHeap.mappedPtr) + off;
          };
          setSubBuf(frame.res.phase1TaskSSBO,        frame.phase1TaskOff,    def.phase1TaskSSBO.size);
          setSubBuf(frame.res.phase1PrefixSumSSBO,   frame.phase1PrefixOff,  def.phase1PrefixSumSSBO.size);
          setSubBuf(frame.res.phase1IndirectBuffer,  frame.phase1IndirectOff, def.phase1IndirectBuffer.size);
          setSubBuf(frame.res.phase1GlobalConfigUBO, frame.phase1ConfigOff,  def.phase1GlobalConfigUBO.size);
          setSubBuf(frame.res.phase2TaskSSBO,        frame.phase2TaskOff,    def.phase2TaskSSBO.size);
          setSubBuf(frame.res.phase2PrefixSumSSBO,   frame.phase2PrefixOff,  def.phase2PrefixSumSSBO.size);
          setSubBuf(frame.res.phase2IndirectBuffer,  frame.phase2IndirectOff, def.phase2IndirectBuffer.size);
          setSubBuf(frame.res.phase2GlobalConfigUBO, frame.phase2ConfigOff,  def.phase2GlobalConfigUBO.size);
          setSubBuf(frame.res.phase3TaskSSBO,        frame.phase3TaskOff,    def.phase3TaskSSBO.size);
          setSubBuf(frame.res.phase3PrefixSumSSBO,   frame.phase3PrefixOff,  def.phase3PrefixSumSSBO.size);
          setSubBuf(frame.res.phase3IndirectBuffer,  frame.phase3IndirectOff, def.phase3IndirectBuffer.size);
          if (frame.hasAquiferHeap)
          {
            setSubBuf(frame.aquiferTaskSSBO,      frame.aqTaskOff,    aqTaskSz);
            setSubBuf(frame.aquiferPrefixSumSSBO, frame.aqPrefixOff,  aqPrefixSz);
            setSubBuf(frame.aquiferIndirectSSBO,  frame.aqIndirectOff, aqIndirectSz);
          }
          if (frame.hasBiomeHeap)
          {
            setSubBuf(frame.biomeTaskSSBO,      frame.biomeTaskOff,    bioTaskSz);
            setSubBuf(frame.biomePrefixSumSSBO, frame.biomePrefixOff,  bioPrefixSz);
            setSubBuf(frame.biomeIndirectBuffer, frame.biomeIndirectOff, bioIndirectSz);
            setSubBuf(frame.biomeGlobalConfigUBO, frame.biomeConfigOff, bioConfigSz);
          }

          GPU_LOG_INFO("[TripleBuffer] Frame %u: upload heap %zu bytes", i, (size_t)heapTotal);
        }
      }

      // --- Descriptor Sets ---
      for (uint32_t i = 0; i < frameCount; i++)
      {
        GpuResult r = createFrameDescriptorSets(i, deps);
        if (r != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] Failed to create descriptor sets for frame %u", i);
          return fail(r);
        }
      }

      setMultiFrameInitialized(true);
      ;
      setFramesInFlight(0);
      setOldestPendingFrame(0);

      GPU_LOG_INFO("[TripleBuffer] Initialized %u frames in flight", frameCount);
      return GpuResult::Success;
    }

    GpuResult SectionFrameRing::createFrameDescriptorSets(uint32_t frameIndex, const SectionFrameContextDeps& deps)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      auto &fctx = frame(frameIndex);

      // 分配 Phase 1 Interp Descriptor Set
      if (deps.phase1InterpSetLayout != VK_NULL_HANDLE)
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &deps.phase1InterpSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.res.phase1InterpDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.res.phase1InterpDescriptor);
        writer.reserve(6);
        if (fctx.uploadHeap.isValid())
        {
          VkBuffer heapBuf = fctx.uploadHeap.buffer;
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase1TaskSSBO.size, fctx.phase1TaskOff);
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase1PrefixSumSSBO.size, fctx.phase1PrefixOff);
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                          heapBuf, deps.defaultResources->phase1GlobalConfigUBO.size, fctx.phase1ConfigOff);
        }
        else
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase1TaskSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase1PrefixSumSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.res.phase1GlobalConfigUBO);
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.interpCacheSSBO);
        if (deps.regionCache2dPool)
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.columnInfoSSBO);
        writer.update(device);
      }

      // 分配 Phase 3 Descriptor Set
      if (deps.phase3SetLayout != VK_NULL_HANDLE && fctx.res.blockOutputSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &deps.phase3SetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.res.phase3Descriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.res.phase3Descriptor);
        writer.reserve(7);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::DENSITY_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.densityOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.blockOutputSSBO);
        if (deps.regionPool)
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionPool->getBufferSize()));
        }
        if (fctx.uploadHeap.isValid())
        {
          VkBuffer heapBuf = fctx.uploadHeap.buffer;
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase3TaskSSBO.size, fctx.phase3TaskOff);
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase3PrefixSumSSBO.size, fctx.phase3PrefixOff);
        }
        else
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase3TaskSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase3PrefixSumSSBO);
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::AQUIFER_GRID, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.columnInfoSSBO);
        writer.update(device);
      }

      // 分配 Phase 2 Descriptor Set
      if (deps.phase2SetLayout != VK_NULL_HANDLE)
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &deps.phase2SetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.res.phase2Descriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.res.phase2Descriptor);
        writer.reserve(8);
        if (fctx.uploadHeap.isValid())
        {
          VkBuffer heapBuf = fctx.uploadHeap.buffer;
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase2TaskSSBO.size, fctx.phase2TaskOff);
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, deps.defaultResources->phase2PrefixSumSSBO.size, fctx.phase2PrefixOff);
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                          heapBuf, deps.defaultResources->phase2GlobalConfigUBO.size, fctx.phase2ConfigOff);
        }
        else
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase2TaskSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase2PrefixSumSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.res.phase2GlobalConfigUBO);
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.columnInfoSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::INTERP_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.interpCacheSSBO);
        if (deps.regionCache2dPool && deps.regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.densityOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.cacheAllInCellSSBO);
        writer.update(device);
      }

      // 分配 Beardifier (Set 2) Descriptor Set
      if (deps.hasBeardifier && deps.beardifierSetLayout != VK_NULL_HANDLE && fctx.res.beardifierSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &deps.beardifierSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.res.beardifierDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.res.beardifierDescriptor);
        writer.addBuffer(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.beardifierSSBO);
        writer.update(device);
      }

      // 分配 Biome per-frame Descriptor Set
      if (deps.biomeGpuExecutor && deps.biomeGpuExecutor->isInitialized() &&
          deps.biomeGpuExecutor->getSetLayout() != VK_NULL_HANDLE && fctx.biomeTaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        VkDescriptorSetLayout biomeSetLayout = deps.biomeGpuExecutor->getSetLayout();
        allocInfo.pSetLayouts = &biomeSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.biomeDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.biomeDescriptor);
        writer.reserve(7);
        if (fctx.hasBiomeHeap && fctx.uploadHeap.isValid())
        {
          VkBuffer heapBuf = fctx.uploadHeap.buffer;
          writer.addBuffer(WorldgenDescriptorBindings::Biome::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, fctx.biomeTaskSSBO.size, fctx.biomeTaskOff);
          writer.addBuffer(WorldgenDescriptorBindings::Biome::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, fctx.biomePrefixSumSSBO.size, fctx.biomePrefixOff);
          writer.addBuffer(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                          heapBuf, fctx.biomeGlobalConfigUBO.size, fctx.biomeConfigOff);
        }
        else
        {
          writer.addBuffer(WorldgenDescriptorBindings::Biome::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeTaskSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Biome::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomePrefixSumSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.biomeGlobalConfigUBO);
        }
        writer.addBuffer(WorldgenDescriptorBindings::Biome::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeColumnInfoSSBO);
        if (deps.regionCache2dPool && deps.regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Biome::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Biome::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::BVH, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, deps.biomeGpuExecutor->getBiomeBVHSSBO());
        writer.update(device);
      }

      // 分配 Aquifer per-frame Descriptor Set
      if (deps.aquiferGridExecutor && deps.aquiferGridExecutor->isInitialized() &&
          deps.aquiferGridExecutor->getDescriptorSetLayout() != VK_NULL_HANDLE && fctx.aquiferTaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = deps.descriptorPool;
        allocInfo.descriptorSetCount = 1;
        VkDescriptorSetLayout aqSetLayout = deps.aquiferGridExecutor->getDescriptorSetLayout();
        allocInfo.pSetLayouts = &aqSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &fctx.aquiferDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(fctx.aquiferDescriptor);
        writer.reserve(6);
        if (fctx.hasAquiferHeap && fctx.uploadHeap.isValid())
        {
          VkBuffer heapBuf = fctx.uploadHeap.buffer;
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, fctx.aquiferTaskSSBO.size, fctx.aqTaskOff);
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                          heapBuf, fctx.aquiferPrefixSumSSBO.size, fctx.aqPrefixOff);
        }
        else
        {
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferTaskSSBO);
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferPrefixSumSSBO);
        }
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferOutputSSBO);
        if (deps.regionCache2dPool && deps.regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::NOISE_DATA, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, deps.noiseBundle->noiseData);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.columnInfoSSBO);
        writer.update(device);
      }

      GPU_LOG_INFO("[TripleBuffer] Frame %u descriptor sets created", frameIndex);
      return GpuResult::Success;
    }


    void SectionFrameRing::unpinFrameRegionSlots(FrameContext &frame, GpuRegionCache2DPool *regionPool)
    {
      if (!regionPool || frame.pinnedRegionSlots.empty())
        return;

      regionPool->unpinSlots(frame.pinnedRegionSlots.data(), frame.pinnedRegionSlots.size());
      frame.pinnedRegionSlots.clear();
    }

    void SectionFrameRing::resetFrameSubmitState(FrameContext &frame)
    {
      frame.submitted = false;
      frame.transferSubmitted = false;
      frame.transferFailed = false;
    }

    void SectionFrameRing::abortFrameSubmit(FrameContext &frame, GpuRegionCache2DPool *regionPool)
    {
      unpinFrameRegionSlots(frame, regionPool);
      resetFrameSubmitState(frame);
    }

    GpuResult SectionFrameRing::restoreSignaledFrameFence(FrameContext &frame, VkDevice device)
    {
      if (frame.res.fence == VK_NULL_HANDLE)
        return GpuResult::Success;

      vkDestroyFence(device, frame.res.fence, nullptr);
      frame.res.fence = VK_NULL_HANDLE;

      VkFenceCreateInfo fenceInfo = {};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      if (vkCreateFence(device, &fenceInfo, nullptr, &frame.res.fence) != VK_SUCCESS)
      {
        return GpuResult::ErrorFenceSignalFailed;
      }
      return GpuResult::Success;
    }


    void SectionFrameRing::destroyFrameContexts(const SectionFrameContextDeps& deps)
    {
      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
      {
        auto &f = frame(i);

        if (f.res.fence != VK_NULL_HANDLE)
        {
          vkWaitForFences(device, 1, &f.res.fence, VK_TRUE, UINT64_MAX);
          vkDestroyFence(device, f.res.fence, nullptr);
          f.res.fence = VK_NULL_HANDLE;
        }

        // Unpin region slots (fence 已完成)
        unpinFrameRegionSlots(f, deps.regionCache2dPool);
#if !CRUST_GPU_DEBUG_READBACK
        if (f.res.phase1CompleteEvent)
        {
          vkDestroyEvent(device, f.res.phase1CompleteEvent, nullptr);
          f.res.phase1CompleteEvent = VK_NULL_HANDLE;
        }
        if (f.res.phase2CompleteEvent)
        {
          vkDestroyEvent(device, f.res.phase2CompleteEvent, nullptr);
          f.res.phase2CompleteEvent = VK_NULL_HANDLE;
        }
        if (f.res.phase25CompleteEvent)
        {
          vkDestroyEvent(device, f.res.phase25CompleteEvent, nullptr);
          f.res.phase25CompleteEvent = VK_NULL_HANDLE;
        }
        if (f.veCompleteEvent)
        {
          vkDestroyEvent(device, f.veCompleteEvent, nullptr);
          f.veCompleteEvent = VK_NULL_HANDLE;
        }
#endif
        if (f.commandPool != VK_NULL_HANDLE)
        {
          vkDestroyCommandPool(device, f.commandPool, nullptr);
          f.commandPool = VK_NULL_HANDLE;
        }

        // Transfer Queue 資源清理 (P1)
        if (f.transferCommandPool != VK_NULL_HANDLE)
        {
          vkDestroyCommandPool(device, f.transferCommandPool, nullptr);
          f.transferCommandPool = VK_NULL_HANDLE;
          f.transferCommandBuffer = VK_NULL_HANDLE;
        }

        // Timeline Semaphore 清理 (P1)
        if (f.timelineSemaphore != VK_NULL_HANDLE)
        {
          core.destroySemaphore(f.timelineSemaphore);
          f.timelineSemaphore = VK_NULL_HANDLE;
          f.timelineValue = 0;
        }

        // Aux timeline semaphore 清理
        if (f.semAuxDone != VK_NULL_HANDLE)
        {
          core.destroySemaphore(f.semAuxDone);
          f.semAuxDone = VK_NULL_HANDLE;
          f.auxTimelineValue = 0;
        }

        // Destroy all per-frame buffers
        // Free VE per-frame descriptor sets (from VE executor's pool)
        if (f.veClassifyDescSet != VK_NULL_HANDLE && deps.veExecutor && deps.veExecutor->isInitialized())
        {
          VkDescriptorPool vePool = deps.veExecutor->getDescriptorPool();
          if (vePool != VK_NULL_HANDLE)
          {
            vkFreeDescriptorSets(device, vePool, 1, &f.veClassifyDescSet);
          }
          f.veClassifyDescSet = VK_NULL_HANDLE;
        }
        resources.destroyBuffer(f.veParamsBuffer);
        resources.destroyBuffer(f.res.phase1TaskSSBO);
        resources.destroyBuffer(f.res.phase1PrefixSumSSBO);
        resources.destroyBuffer(f.res.phase1IndirectBuffer);
        resources.destroyBuffer(f.res.phase1GlobalConfigUBO);
        resources.destroyBuffer(f.res.interpCacheSSBO);
        resources.destroyBuffer(f.res.columnInfoSSBO);
        resources.destroyBuffer(f.res.cacheAllInCellSSBO);
        resources.destroyBuffer(f.res.densityOutputSSBO);
        resources.destroyBuffer(f.res.phase2TaskSSBO);
        resources.destroyBuffer(f.res.phase2PrefixSumSSBO);
        resources.destroyBuffer(f.res.phase2IndirectBuffer);
        resources.destroyBuffer(f.res.phase2GlobalConfigUBO);
        resources.destroyBuffer(f.res.beardifierSSBO);
        resources.destroyBuffer(f.res.blockOutputSSBO);
        resources.destroyBuffer(f.blockStagingBuffer);
        resources.destroyBuffer(f.res.phase3TaskSSBO);
        resources.destroyBuffer(f.res.phase3PrefixSumSSBO);
        resources.destroyBuffer(f.res.phase3IndirectBuffer);
        resources.destroyBuffer(f.aquiferTaskSSBO);
        resources.destroyBuffer(f.aquiferPrefixSumSSBO);
        resources.destroyBuffer(f.aquiferOutputSSBO);
        resources.destroyBuffer(f.aquiferIndirectSSBO);
        resources.destroyBuffer(f.biomeTaskSSBO);
        resources.destroyBuffer(f.biomePrefixSumSSBO);
        resources.destroyBuffer(f.biomeOutputSSBO);
        resources.destroyBuffer(f.biomeStagingBuffer);
        resources.destroyBuffer(f.biomeIndirectBuffer);
        resources.destroyBuffer(f.biomeGlobalConfigUBO);
        resources.destroyBuffer(f.biomeColumnInfoSSBO);
        resources.destroyBuffer(f.uploadHeap);

        // Descriptor sets are managed by the pool, no individual free needed
        resetFrameSubmitState(f);
      }

      setMultiFrameInitialized(false);
      GPU_LOG_INFO("[TripleBuffer] Frame contexts destroyed");
    }




  } // namespace gpu
} // namespace crust
