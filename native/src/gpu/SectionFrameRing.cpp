#include "gpu/SectionGpuExecutor.h"

#include "gpu/GpuRegionCache2DPool.h"

#include <cstring>
#include <unordered_set>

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


    GpuResult SectionGpuExecutor::createFrameContexts(uint32_t frameCount)
    {
      if (!m_initialized)
        return GpuResult::ErrorNotInitialized;

      if (frameCount < 1 || frameCount > MAX_FRAMES_IN_FLIGHT)
      {
        GPU_LOG_ERROR("[TripleBuffer] Invalid frame count: %u (max %u)", frameCount, MAX_FRAMES_IN_FLIGHT);
        return GpuResult::ErrorInvalidParameter;
      }

      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      m_frameRing.setFrameCount(frameCount);
      auto fail = [&](GpuResult result) -> GpuResult
      {
        GPU_LOG_ERROR("[TripleBuffer] Frame context creation failed, rolling back partial resources");
        destroyFrameContexts();
        m_frameRing.setFrameCount(1);
        m_frameRing.setCurrentFrame(0);
        m_frameRing.setFramesInFlight(0);
        m_frameRing.setOldestPendingFrame(0);
        m_frameRing.setMultiFrameInitialized(false);
        return result;
      };

      // 能力检测: 决定优化路径
      const auto &caps = core.getDeviceCapabilities();
      m_frameRing.setUseTransferQueue(core.hasTransferQueue() && caps.hasDedicatedTransferQueue);
      m_frameRing.setUseTimelineSemaphore(caps.supportsTimelineSemaphores);

      GPU_LOG_INFO("[TripleBuffer] Optimization: TransferQueue=%s, TimelineSem=%s",
                   m_frameRing.useTransferQueue() ? "ON" : "OFF",
                   m_frameRing.useTimelineSemaphore() ? "ON" : "OFF");

      for (uint32_t i = 0; i < frameCount; i++)
      {
        auto &frame = m_frameRing.frame(i);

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
        if (m_frameRing.useTransferQueue())
        {
          VkCommandPoolCreateInfo transferPoolInfo = {};
          transferPoolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
          transferPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
          transferPoolInfo.queueFamilyIndex = core.getQueueFamilyIndices().transferFamily.value();
          if (vkCreateCommandPool(device, &transferPoolInfo, nullptr, &frame.transferCommandPool) != VK_SUCCESS)
          {
            GPU_LOG_WARN("[TripleBuffer] Transfer command pool creation failed, falling back");
            m_frameRing.setUseTransferQueue(false);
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
              m_frameRing.setUseTransferQueue(false);
            }
          }
        }

        // --- Timeline Semaphore (P1 優化) ---
        if (m_frameRing.useTimelineSemaphore())
        {
          GpuResult tsr = core.createTimelineSemaphore(0, &frame.timelineSemaphore);
          if (tsr != GpuResult::Success)
          {
            GPU_LOG_WARN("[TripleBuffer] Timeline semaphore creation failed, falling back to fence");
            m_frameRing.setUseTimelineSemaphore(false);
          }
          frame.timelineValue = 0;
        }

        // --- VE per-frame 資源 ---
        if (m_veExecutor && m_veExecutor->isInitialized())
        {
          // VE Params Buffer (per-frame)
          VkDeviceSize veParamsSize = sizeof(VerticalScanParamsUBO) * m_veExecutor->getMaxBatchSize();
          auto r = resources.createBuffer(veParamsSize, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.veParamsBuffer);
          if (r != GpuResult::Success)
            return fail(r);

          // VE Descriptor Set (per-frame, 綁定到此幀的 params buffer)
          r = m_veExecutor->createFrameVEDescriptorSet(
              frame.veParamsBuffer.buffer, frame.veClassifyDescSet);
          if (r != GpuResult::Success)
            return fail(r);

          GPU_LOG_INFO("[TripleBuffer] Frame %u: VE params buffer + descriptor set created", i);
        }

        // --- Phase 1 Interp SSBO (與舊代碼相同大小) ---
        GpuResult r;
        if (m_res->phase1TaskSSBO.isValid())
        {
          r = resources.createBuffer(m_res->phase1TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase1TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(m_res->phase1PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase1PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(m_res->phase1IndirectBuffer.size, &frame.res.phase1IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createUniformBuffer(m_res->phase1GlobalConfigUBO.size, &frame.res.phase1GlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (m_res->interpCacheSSBO.isValid())
        {
          r = resources.createBuffer(m_res->interpCacheSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.interpCacheSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (m_res->columnInfoSSBO.isValid())
        {
          r = resources.createBuffer(m_res->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.columnInfoSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (m_res->cacheAllInCellSSBO.isValid())
        {
          r = resources.createBuffer(m_res->cacheAllInCellSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.cacheAllInCellSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Phase 2 Density SSBO ---
        if (m_res->densityOutputSSBO.isValid())
        {
          r = resources.createBuffer(m_res->densityOutputSSBO.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.res.densityOutputSSBO);
          if (r != GpuResult::Success)
            return fail(r);
        }
        if (m_res->phase2TaskSSBO.isValid())
        {
          r = resources.createBuffer(m_res->phase2TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase2TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(m_res->phase2PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase2PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(m_res->phase2IndirectBuffer.size, &frame.res.phase2IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createUniformBuffer(m_res->phase2GlobalConfigUBO.size, &frame.res.phase2GlobalConfigUBO);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Beardifier SSBO (per-frame) ---
        if (m_hasBeardifier && m_res->beardifierSSBO.isValid())
        {
          r = resources.createBuffer(m_res->beardifierSSBO.size,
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
        auto &frame = m_frameRing.frame(i);
        GpuResult r;

        // --- Phase 3 Block Output (DEVICE_LOCAL + Staging) ---
        if (m_res->blockOutputSSBO.isValid())
        {
          // GPU 端 DEVICE_LOCAL + CPU 端持久映射 Staging
          r = resources.createBuffer(m_res->blockOutputSSBO.size,
                                     BufferUsage::StorageBuffer | BufferUsage::TransferSrc | BufferUsage::TransferDst | BufferUsage::DeviceLocal,
                                     &frame.res.blockOutputSSBO);
          if (r != GpuResult::Success)
            return fail(r);

          r = resources.createReadbackBufferPersistent(m_res->blockOutputSSBO.size, &frame.blockStagingBuffer);
          if (r != GpuResult::Success)
            return fail(r);

          // Phase 3 Task/PrefixSum/Indirect
          r = resources.createBuffer(m_res->phase3TaskSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase3TaskSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createBuffer(m_res->phase3PrefixSumSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.res.phase3PrefixSumSSBO);
          if (r != GpuResult::Success)
            return fail(r);
          r = resources.createIndirectBuffer(m_res->phase3IndirectBuffer.size, &frame.res.phase3IndirectBuffer);
          if (r != GpuResult::Success)
            return fail(r);
        }

        // --- Phase 2.5 Aquifer Grid ---
        if (m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
        {
          const auto &aqOut = m_aquiferGridExecutor->getOutputSSBO();
          if (aqOut.isValid())
          {
            r = resources.createBuffer(aqOut.size, BufferUsage::StorageBuffer | BufferUsage::DeviceLocal, &frame.aquiferOutputSSBO);
            if (r != GpuResult::Success)
              return fail(r);
          }
          // Aquifer Task/PrefixSum/Indirect 也需要每幀獨立
          // 直接從 AquiferGridGpuExecutor 的已有 SSBO 讀取精確大小 (friend access)
          size_t aqTaskSize = m_aquiferGridExecutor->m_taskSSBO.size;
          size_t aqPrefixSize = m_aquiferGridExecutor->m_prefixSumSSBO.size;
          size_t aqIndirectSize = m_aquiferGridExecutor->m_indirectSSBO.size;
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
        if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized())
        {
          const auto &biomeOut = m_biomeGpuExecutor->getBiomeOutputSSBO();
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
          // Biome Task/PrefixSum/Indirect/Config — 從已有 SSBO 讀取精確大小 (friend access)
          size_t biomeTaskSize = m_biomeGpuExecutor->m_taskSSBO.size;
          size_t biomePrefixSize = m_biomeGpuExecutor->m_prefixSumSSBO.size;
          size_t biomeIndirectSize = m_biomeGpuExecutor->m_indirectBuffer.size;
          size_t biomeConfigSize = m_biomeGpuExecutor->m_globalConfigUBO.size;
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
          if (m_res->columnInfoSSBO.isValid())
          {
            r = resources.createBuffer(m_res->columnInfoSSBO.size, BufferUsage::StorageBuffer | BufferUsage::HostVisible, &frame.biomeColumnInfoSSBO);
            if (r != GpuResult::Success)
              return fail(r);
          }
        }

        GPU_LOG_INFO("[TripleBuffer] Frame %u: Phase3/Aquifer/Biome resources created", i);
      }

      // --- Descriptor Sets ---
      for (uint32_t i = 0; i < frameCount; i++)
      {
        GpuResult r = createFrameDescriptorSets(i);
        if (r != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] Failed to create descriptor sets for frame %u", i);
          return fail(r);
        }
      }

      m_frameRing.setMultiFrameInitialized(true);
      ;
      m_frameRing.setFramesInFlight(0);
      m_frameRing.setOldestPendingFrame(0);

      GPU_LOG_INFO("[TripleBuffer] Initialized %u frames in flight", frameCount);
      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::createFrameDescriptorSets(uint32_t frameIndex)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      auto &frame = m_frameRing.frame(frameIndex);

      // 分配 Phase 1 Interp Descriptor Set
      if (m_phase1InterpSetLayout != VK_NULL_HANDLE && frame.res.phase1TaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_phase1InterpSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.res.phase1InterpDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.res.phase1InterpDescriptor);
        writer.reserve(6);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase1TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase1PrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::INTERP_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.interpCacheSSBO);
        if (m_regionCache2dPool)
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase1::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           m_regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, frame.res.phase1GlobalConfigUBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase1::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.columnInfoSSBO);
        writer.update(device);
      }

      // 分配 Phase 3 Descriptor Set
      if (m_phase3SetLayout != VK_NULL_HANDLE && frame.res.blockOutputSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_phase3SetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.res.phase3Descriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.res.phase3Descriptor);
        writer.reserve(7);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::DENSITY_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.densityOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::BLOCK_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.blockOutputSSBO);
        if (m_regionPool)
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase3::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           m_regionPool->getBuffer(),
                           static_cast<VkDeviceSize>(m_regionPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase3TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase3PrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::AQUIFER_GRID, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.aquiferOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase3::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.columnInfoSSBO);
        writer.update(device);
      }

      // 分配 Phase 2 Descriptor Set
      if (m_phase2SetLayout != VK_NULL_HANDLE && frame.res.phase2TaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_phase2SetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.res.phase2Descriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.res.phase2Descriptor);
        writer.reserve(8);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase2TaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.phase2PrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.columnInfoSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::INTERP_INPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.interpCacheSSBO);
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Phase2::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           m_regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::DENSITY_OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.densityOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, frame.res.phase2GlobalConfigUBO);
        writer.addBuffer(WorldgenDescriptorBindings::Phase2::CACHE_ALL_IN_CELL, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.cacheAllInCellSSBO);
        writer.update(device);
      }

      // 分配 Beardifier (Set 2) Descriptor Set
      if (m_hasBeardifier && m_beardifierSetLayout != VK_NULL_HANDLE && frame.res.beardifierSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_beardifierSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.res.beardifierDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.res.beardifierDescriptor);
        writer.addBuffer(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.beardifierSSBO);
        writer.update(device);
      }

      // 分配 Biome per-frame Descriptor Set
      if (m_biomeGpuExecutor && m_biomeGpuExecutor->isInitialized() &&
          m_biomeGpuExecutor->m_setLayout != VK_NULL_HANDLE && frame.biomeTaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_biomeGpuExecutor->m_setLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.biomeDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.biomeDescriptor);
        writer.reserve(7);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.biomeTaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.biomePrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.biomeColumnInfoSSBO);
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Biome::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           m_regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Biome::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.biomeOutputSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::GLOBAL_CONFIG, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, frame.biomeGlobalConfigUBO);
        writer.addBuffer(WorldgenDescriptorBindings::Biome::BVH, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, m_biomeGpuExecutor->m_biomeBVHSSBO);
        writer.update(device);
      }

      // 分配 Aquifer per-frame Descriptor Set
      if (m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized() &&
          m_aquiferGridExecutor->m_descriptorSetLayout != VK_NULL_HANDLE && frame.aquiferTaskSSBO.isValid())
      {
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_aquiferGridExecutor->m_descriptorSetLayout;
        if (vkAllocateDescriptorSets(device, &allocInfo, &frame.aquiferDescriptor) != VK_SUCCESS)
          return GpuResult::ErrorDescriptorPoolExhausted;

        DescriptorWriteBuilder writer(frame.aquiferDescriptor);
        writer.reserve(6);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::TASKS, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.aquiferTaskSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::PREFIX_SUM, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.aquiferPrefixSumSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::OUTPUT, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.aquiferOutputSSBO);
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          writer.addBuffer(WorldgenDescriptorBindings::Aquifer::REGION_POOL,
                           VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                           m_regionCache2dPool->getBuffer(),
                           static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize()));
        }
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::NOISE_DATA, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, m_noiseDataSSBO);
        writer.addBuffer(WorldgenDescriptorBindings::Aquifer::COLUMN_INFO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, frame.res.columnInfoSSBO);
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


    void SectionGpuExecutor::destroyFrameContexts()
    {
      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
      {
        auto &f = m_frameRing.frame(i);

        if (f.res.fence != VK_NULL_HANDLE)
        {
          vkWaitForFences(device, 1, &f.res.fence, VK_TRUE, UINT64_MAX);
          vkDestroyFence(device, f.res.fence, nullptr);
          f.res.fence = VK_NULL_HANDLE;
        }

        // Unpin region slots (fence 已完成)
        m_frameRing.unpinFrameRegionSlots(f, m_regionCache2dPool);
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
        if (f.veClassifyDescSet != VK_NULL_HANDLE && m_veExecutor && m_veExecutor->isInitialized())
        {
          VkDescriptorPool vePool = m_veExecutor->getDescriptorPool();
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
        m_frameRing.resetFrameSubmitState(f);
      }

      m_frameRing.setMultiFrameInitialized(false);
      GPU_LOG_INFO("[TripleBuffer] Frame contexts destroyed");
    }
    uint32_t SectionGpuExecutor::submitBatchAsync(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        const VEBatchData *veData,
        bool isBeardifierBatch)
    {
      if (!m_frameRing.isMultiFrameInitialized() || m_deviceLost)
        return UINT32_MAX;

      uint32_t frameIdx = m_frameRing.currentFrame();
      auto &frame = m_frameRing.frame(frameIdx);
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 如果此幀仍在途,等待它完成 (背壓控制)
      if (frame.submitted)
      {
        if (m_frameRing.useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
        {
          core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
        }
        else
        {
          vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
        }
        m_frameRing.resetFrameSubmitState(frame);
        if (m_frameRing.framesInFlight() > 0)
          m_frameRing.decFramesInFlight();
      }

      // Unpin 上一次此 slot 使用的 region slots (fence 已完成, GPU 不再讀取)
      m_frameRing.unpinFrameRegionSlots(frame, m_regionCache2dPool);

      // ================================================================
      // 填充 VE 每幀參數 (fence 已等待完畢, 可安全寫入)
      // ================================================================
      if (veData && veData->regionCount > 0 && frame.veParamsBuffer.isValid())
      {
        auto &resources = ResourceSystem::instance();
        void *mapped = resources.mapBuffer(frame.veParamsBuffer);
        if (mapped)
        {
          std::memcpy(mapped, veData->params,
                      veData->regionCount * sizeof(VerticalScanParamsUBO));
          resources.unmapBuffer(frame.veParamsBuffer);
          // Flush for non-coherent host-visible memory
          vmaFlushAllocation(core.getVmaAllocator(), frame.veParamsBuffer.allocation, 0, VK_WHOLE_SIZE);
        }
        frame.veRegionCount = veData->regionCount;
        frame.needsCrossFrameVESync = veData->needsCrossFrameVESync;
        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE params filled (%zu regions)",
                      frameIdx, veData->regionCount);
      }
      else
      {
        frame.veRegionCount = 0;
        frame.needsCrossFrameVESync = (veData && veData->needsCrossFrameVESync);
      }

      // 保存 Column 元數據 (用於 readback 映射)
      frame.columns.assign(columns, columns + columnCount);
      frame.totalSections = 0;
      for (size_t i = 0; i < columnCount; i++)
        frame.totalSections += columns[i].countReadySections();

      // ================================================================
      // Pin 本幀使用的 Region Pool slots (防止被後續幀的 allocateSlot 驅逐)
      // ================================================================
      if (m_regionCache2dPool)
      {
        std::unordered_set<uint32_t> usedSlots;
        // VE 新分配的 slots
        if (veData && veData->regionCount > 0)
        {
          for (size_t i = 0; i < veData->regionCount; i++)
          {
            if (veData->params[i].regionSlot >= 0)
              usedSlots.insert(static_cast<uint32_t>(veData->params[i].regionSlot));
          }
        }
        // 本幀 columns 引用的 region slots (Phase 1/2/3 會讀取)
        for (size_t i = 0; i < columnCount; i++)
        {
          uint32_t slot = m_regionCache2dPool->getSlotFromChunk(
              columns[i].chunkX, columns[i].chunkZ);
          if (slot != REGION_INVALID_SLOT)
            usedSlots.insert(slot);
        }
        if (!usedSlots.empty())
        {
          frame.pinnedRegionSlots.assign(usedSlots.begin(), usedSlots.end());
          m_regionCache2dPool->pinSlots(frame.pinnedRegionSlots.data(),
                                        frame.pinnedRegionSlots.size());
          GPU_LOG_DEBUG("[TripleBuffer] Frame %u: pinned %zu region slots",
                        frameIdx, frame.pinnedRegionSlots.size());
        }
      }

      // 錄制命令
      GpuResult result = recordFrameCommands(frameIdx, columns, columnCount, isBeardifierBatch);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[TripleBuffer] recordFrameCommands failed for frame %u", frameIdx);
        m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
        return UINT32_MAX;
      }

      // Transfer Queue 模式: 拷贝命令在独立 command buffer 上录制
      if (m_frameRing.useTransferQueue() && frame.transferCommandPool != VK_NULL_HANDLE)
      {
        result = recordTransferCommands(frameIdx);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] recordTransferCommands failed for frame %u", frameIdx);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }
      }

      // ================================================================
      // 提交 Compute Queue
      // ================================================================
      if (m_frameRing.useTimelineSemaphore() && frame.timelineSemaphore != VK_NULL_HANDLE)
      {
        // Timeline Semaphore: Compute 完成后信号 value+1
        // Transfer Queue (如果有) 等待 value+1, 完成后信号 value+2
        uint64_t computeSignalValue = frame.timelineValue + 1;

        VkTimelineSemaphoreSubmitInfo timelineInfo = {};
        timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timelineInfo.signalSemaphoreValueCount = 1;
        timelineInfo.pSignalSemaphoreValues = &computeSignalValue;

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.pNext = &timelineInfo;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &frame.timelineSemaphore;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit (timeline) failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }

        if (m_frameRing.useTransferQueue() && frame.transferCommandBuffer != VK_NULL_HANDLE &&
            frame.transferCommandPool != VK_NULL_HANDLE)
        {
          // Transfer Queue: 等待 Compute 完成 (value+1), 然后执行 copy, 完成后信号 value+2
          uint64_t transferWaitValue = computeSignalValue;
          uint64_t transferSignalValue = computeSignalValue + 1;
          VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

          VkTimelineSemaphoreSubmitInfo transferTimelineInfo = {};
          transferTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          transferTimelineInfo.waitSemaphoreValueCount = 1;
          transferTimelineInfo.pWaitSemaphoreValues = &transferWaitValue;
          transferTimelineInfo.signalSemaphoreValueCount = 1;
          transferTimelineInfo.pSignalSemaphoreValues = &transferSignalValue;

          VkSubmitInfo transferSubmit = {};
          transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          transferSubmit.pNext = &transferTimelineInfo;
          transferSubmit.waitSemaphoreCount = 1;
          transferSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          transferSubmit.pWaitDstStageMask = &waitStage;
          transferSubmit.commandBufferCount = 1;
          transferSubmit.pCommandBuffers = &frame.transferCommandBuffer;
          transferSubmit.signalSemaphoreCount = 1;
          transferSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getTransferQueue(), 1, &transferSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Transfer queue submit failed: %d", (int)vr);
            // Transfer 失敗: staging buffer 不會收到 copy, 標記此幀數據不可用
            frame.timelineValue = computeSignalValue;
            frame.transferFailed = true;
          }
          else
          {
            frame.timelineValue = transferSignalValue;
            frame.transferSubmitted = true;
          }
        }
        else
        {
          // 无 Transfer Queue: value+1 就是最终值 (copy 在 compute CB 尾部)
          frame.timelineValue = computeSignalValue;
        }
      }
      else
      {
        // Fallback: 传统 Fence 模式
        vkResetFences(device, 1, &frame.res.fence);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, frame.res.fence);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          m_frameRing.abortFrameSubmit(frame, m_regionCache2dPool);
          if (m_frameRing.restoreSignaledFrameFence(frame, device) != GpuResult::Success)
          {
            GPU_LOG_ERROR("[TripleBuffer] Failed to restore signaled fence after submit failure");
          }
          return UINT32_MAX;
        }
      }

      frame.submitted = true;
      m_frameRing.incFramesInFlight();

      // 推進到下一幀
      m_frameRing.setCurrentFrame((m_frameRing.currentFrame() + 1) % m_frameRing.frameCount());

      GPU_LOG_DEBUG("[TripleBuffer] Frame %u submitted (%zu sections), next=%u, inFlight=%u",
                    frameIdx, frame.totalSections, m_frameRing.currentFrame(), m_frameRing.framesInFlight());
      return frameIdx;
    }


    bool SectionGpuExecutor::uploadBeardifierData(
        uint32_t frameIndex,
        const void *rigids, uint32_t rigidCount,
        const void *junctions, uint32_t junctionCount)
    {
      if (!m_hasBeardifier || frameIndex >= MAX_FRAMES_IN_FLIGHT)
        return false;

      auto &frame = m_frameRing.frame(frameIndex);
      if (!frame.res.beardifierSSBO.isValid())
        return false;

      // SSBO 布局: Header(16B) + BeardifierRigid[rigidCount] + BeardifierJunction[junctionCount]
      constexpr size_t HEADER_SIZE = 16;
      size_t rigidBytes = rigidCount * sizeof(BeardifierRigid);
      size_t junctionBytes = junctionCount * sizeof(BeardifierJunction);
      size_t totalSize = HEADER_SIZE + rigidBytes + junctionBytes;

      if (totalSize > frame.res.beardifierSSBO.size)
      {
        GPU_LOG_ERROR("[Beardifier] Data exceeds SSBO capacity: {} > {}", totalSize, frame.res.beardifierSSBO.size);
        return false;
      }

      // Map & write
      auto *mapped = static_cast<uint8_t *>(ResourceSystem::instance().mapBuffer(frame.res.beardifierSSBO));
      if (!mapped)
        return false;

      // Header: [pieceCount, junctionCount, _pad0, _pad1]
      auto *header = reinterpret_cast<uint32_t *>(mapped);
      header[0] = rigidCount;
      header[1] = junctionCount;
      header[2] = 0;
      header[3] = 0;

      // Rigids
      if (rigidCount > 0 && rigids)
        memcpy(mapped + HEADER_SIZE, rigids, rigidBytes);

      // Junctions
      if (junctionCount > 0 && junctions)
        memcpy(mapped + HEADER_SIZE + rigidBytes, junctions, junctionBytes);

      ResourceSystem::instance().unmapBuffer(frame.res.beardifierSSBO);
      return true;
    }




  } // namespace gpu
} // namespace crust
