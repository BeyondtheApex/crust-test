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

      void addBuffer(uint32_t binding, VkDescriptorType type, VkBuffer buffer, VkDeviceSize size)
      {
        if (buffer == VK_NULL_HANDLE || size == 0)
          return;
        Entry entry = {};
        entry.binding = binding;
        entry.type = type;
        entry.info = {buffer, 0, size};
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
        }

        // --- VE per-frame 資源 ---
        if (deps.veExecutor && deps.veExecutor->isInitialized())
        {
          // VE Params Buffer (per-frame)
          VkDeviceSize veParamsSize = sizeof(VerticalScanParamsUBO) * deps.veExecutor->getMaxBatchSize();
          auto r = resources.createBuffer(veParamsSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.veParamsBuffer);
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
          r = resources.createBuffer(deps.defaultResources->phase1TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase1TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase1PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase1PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(deps.defaultResources->phase1IndirectBuffer.size, &frame.res.phase1IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createUniformBuffer(deps.defaultResources->phase1GlobalConfigUBO.size, &frame.res.phase1GlobalConfigUBO);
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
          r = resources.createBuffer(deps.defaultResources->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.columnInfoSSBO);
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
          r = resources.createBuffer(deps.defaultResources->phase2TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase2TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase2PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase2PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(deps.defaultResources->phase2IndirectBuffer.size, &frame.res.phase2IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createUniformBuffer(deps.defaultResources->phase2GlobalConfigUBO.size, &frame.res.phase2GlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Beardifier SSBO (per-frame) ---
        if (deps.hasBeardifier && deps.defaultResources->beardifierSSBO.isValid())
        {
          r = resources.createBuffer(deps.defaultResources->beardifierSSBO.size,
                                     BufferUsage::StorageBuffer | BufferUsage::HostVisible,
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
          r = resources.createBuffer(deps.defaultResources->phase3TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase3TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(deps.defaultResources->phase3PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase3PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(deps.defaultResources->phase3IndirectBuffer.size, &frame.res.phase3IndirectBuffer);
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
          r = resources.createBuffer(aqTaskSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.aquiferTaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(aqPrefixSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.aquiferPrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(aqIndirectSize, &frame.aquiferIndirectSSBO);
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
          r = resources.createBuffer(biomeTaskSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.biomeTaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(biomePrefixSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.biomePrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(biomeIndirectSize, &frame.biomeIndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createUniformBuffer(biomeConfigSize, &frame.biomeGlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
          if (deps.defaultResources->columnInfoSSBO.isValid())
          {
            r = resources.createBuffer(deps.defaultResources->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.biomeColumnInfoSSBO);
            if (r != GpuResult::Success)
              return fail(r);
          }
        }

        GPU_LOG_INFO("[TripleBuffer] Frame %u: Phase3/Aquifer/Biome resources created", i);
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
      if (deps.phase1InterpSetLayout != VK_NULL_HANDLE && fctx.res.phase1TaskSSBO.isValid())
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
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase1TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase1PrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.interpCacheSSBO);
        if (deps.regionCache2dPool)
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.res.phase1GlobalConfigUBO);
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
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase3TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase3PrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::AQUIFER_GRID, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.columnInfoSSBO);
        writer.update(device);
      }

      // 分配 Phase 2 Descriptor Set
      if (deps.phase2SetLayout != VK_NULL_HANDLE && fctx.res.phase2TaskSSBO.isValid())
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
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase2TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.res.phase2PrefixSumSSBO);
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
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.res.phase2GlobalConfigUBO);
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
        writer.addBuffer(WorldgenDescriptorBindings::Biome::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeTaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomePrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeColumnInfoSSBO);
        if (deps.regionCache2dPool && deps.regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Biome::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Biome::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.biomeOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, fctx.biomeGlobalConfigUBO);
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
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferTaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferPrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, fctx.aquiferOutputSSBO);
        if (deps.regionCache2dPool && deps.regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           deps.regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(deps.regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::NOISE_DATA, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, *deps.noiseDataSSBO);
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

        // Descriptor sets are managed by the pool, no individual free needed
        resetFrameSubmitState(f);
      }

      setMultiFrameInitialized(false);
      GPU_LOG_INFO("[TripleBuffer] Frame contexts destroyed");
    }




  } // namespace gpu
} // namespace crust
