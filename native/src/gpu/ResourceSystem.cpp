/**
 * @file ResourceSystem.cpp
 * @brief 资源系统实现 - Buffer 与描述符管理
 */

#include "gpu/ResourceSystem.h"
#ifdef CRUST_USE_VULKAN

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // DescriptorAllocator 实现
    // ============================================================================

    DescriptorAllocator::~DescriptorAllocator()
    {
      shutdown();
    }

    GpuResult DescriptorAllocator::initialize(const DescriptorPoolConfig &config)
    {
      m_config = config;
      GPU_LOG_DEBUG("[DescriptorAllocator] 初始化完成");
      return GpuResult::Success;
    }

    VkDescriptorPool DescriptorAllocator::createPool()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      std::vector<VkDescriptorPoolSize> poolSizes = {
          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, m_config.storageBufferCount},
          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, m_config.uniformBufferCount},
          {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, m_config.samplerCount}};

      VkDescriptorPoolCreateInfo poolInfo{};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
      poolInfo.maxSets = m_config.maxSets;
      poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
      poolInfo.pPoolSizes = poolSizes.data();

      VkDescriptorPool pool = VK_NULL_HANDLE;
      VkResult result = vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool);

      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[DescriptorAllocator] 创建描述符池失败: %d", static_cast<int>(result));
        return VK_NULL_HANDLE;
      }

      return pool;
    }

    VkDescriptorPool DescriptorAllocator::grabPool()
    {
      // 尝试从空闲池获取
      if (!m_freePools.empty())
      {
        VkDescriptorPool pool = m_freePools.back();
        m_freePools.pop_back();
        return pool;
      }

      // 创建新池
      return createPool();
    }

    GpuResult DescriptorAllocator::allocate(VkDescriptorSetLayout layout, VkDescriptorSet *outSet)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 确保有当前池
      if (m_currentPool == VK_NULL_HANDLE)
      {
        m_currentPool = grabPool();
        if (m_currentPool == VK_NULL_HANDLE)
        {
          return GpuResult::ErrorDescriptorPoolExhausted;
        }
      }

      VkDescriptorSetAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_currentPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &layout;

      VkResult result = vkAllocateDescriptorSets(device, &allocInfo, outSet);

      if (result == VK_SUCCESS)
      {
        return GpuResult::Success;
      }

      // 池已满，切换到新池
      if (result == VK_ERROR_OUT_OF_POOL_MEMORY ||
          result == VK_ERROR_FRAGMENTED_POOL)
      {

        m_usedPools.push_back(m_currentPool);
        m_currentPool = grabPool();

        if (m_currentPool == VK_NULL_HANDLE)
        {
          return GpuResult::ErrorDescriptorPoolExhausted;
        }

        allocInfo.descriptorPool = m_currentPool;
        result = vkAllocateDescriptorSets(device, &allocInfo, outSet);

        if (result == VK_SUCCESS)
        {
          return GpuResult::Success;
        }
      }

      return GpuResult::ErrorDescriptorPoolExhausted;
    }

    void DescriptorAllocator::reset()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 重置所有已使用的池
      for (auto pool : m_usedPools)
      {
        vkResetDescriptorPool(device, pool, 0);
        m_freePools.push_back(pool);
      }
      m_usedPools.clear();

      // 重置当前池
      if (m_currentPool != VK_NULL_HANDLE)
      {
        vkResetDescriptorPool(device, m_currentPool, 0);
      }
    }

    void DescriptorAllocator::shutdown()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      if (device == VK_NULL_HANDLE)
        return;

      // 销毁所有池
      for (auto pool : m_usedPools)
      {
        vkDestroyDescriptorPool(device, pool, nullptr);
      }
      for (auto pool : m_freePools)
      {
        vkDestroyDescriptorPool(device, pool, nullptr);
      }
      if (m_currentPool != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorPool(device, m_currentPool, nullptr);
      }

      m_usedPools.clear();
      m_freePools.clear();
      m_currentPool = VK_NULL_HANDLE;

      GPU_LOG_DEBUG("[DescriptorAllocator] 已关闭");
    }

    // ============================================================================
    // StagingManager 实现
    // ============================================================================

    StagingManager::~StagingManager()
    {
      shutdown();
    }

    GpuResult StagingManager::initialize(VkDeviceSize totalSize)
    {
      auto &resources = ResourceSystem::instance();

      // 创建 Host Visible + Host Coherent 的 Staging Buffer
      GpuResult result = resources.createBuffer(
          totalSize,
          BufferUsage::TransferSrc | BufferUsage::HostVisible,
          &m_buffer);

      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[StagingManager] 创建 Staging Buffer 失败");
        return result;
      }

      m_totalSize = totalSize;
      m_offset = 0;

      // 映射内存
      m_buffer.mappedPtr = resources.mapBuffer(m_buffer);
      if (!m_buffer.mappedPtr)
      {
        GPU_LOG_ERROR("[StagingManager] 映射 Staging Buffer 失败");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      GPU_LOG_DEBUG("[StagingManager] 初始化完成，大小: %zu MB", totalSize / (1024 * 1024));
      return GpuResult::Success;
    }

    GpuResult StagingManager::allocate(VkDeviceSize size, VkDeviceSize alignment,
                                       VkDeviceSize *outOffset, void **outMappedPtr)
    {
      // 对齐偏移
      VkDeviceSize alignedOffset = (m_offset + alignment - 1) & ~(alignment - 1);

      if (alignedOffset + size > m_totalSize)
      {
        // 空间不足，环绕到开头（假设之前的数据已使用完毕）
        GPU_LOG_WARN("[StagingManager] 空间不足，环绕分配");
        alignedOffset = 0;

        if (size > m_totalSize)
        {
          GPU_LOG_ERROR("[StagingManager] 请求大小超过总容量");
          return GpuResult::ErrorOutOfDeviceMemory;
        }
      }

      *outOffset = alignedOffset;
      *outMappedPtr = static_cast<uint8_t *>(m_buffer.mappedPtr) + alignedOffset;
      m_offset = alignedOffset + size;

      return GpuResult::Success;
    }

    void StagingManager::reset()
    {
      m_offset = 0;
    }

    void StagingManager::shutdown()
    {
      if (m_buffer.isValid())
      {
        ResourceSystem::instance().destroyBuffer(m_buffer);
      }
      m_totalSize = 0;
      m_offset = 0;
      GPU_LOG_DEBUG("[StagingManager] 已关闭");
    }

    // ============================================================================
    // ResourceSystem 实现
    // ============================================================================

    ResourceSystem &ResourceSystem::instance()
    {
      static ResourceSystem s_instance;
      return s_instance;
    }

    ResourceSystem::~ResourceSystem()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    GpuResult ResourceSystem::initialize(VkDeviceSize stagingSize)
    {
      if (m_initialized)
      {
        return GpuResult::Success;
      }

      GPU_LOG_INFO("[ResourceSystem] 开始初始化...");

      // 初始化描述符分配器
      GpuResult result = m_descriptorAllocator.initialize();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[ResourceSystem] 描述符分配器初始化失败");
        return result;
      }

      m_initialized = true;

      // Staging Manager 需要在 m_initialized = true 后初始化
      // 因为它会调用 createBuffer
      result = m_stagingManager.initialize(stagingSize);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[ResourceSystem] Staging 管理器初始化失败");
        shutdown();
        return result;
      }

      GPU_LOG_INFO("[ResourceSystem] 初始化完成");
      return GpuResult::Success;
    }

    void ResourceSystem::shutdown()
    {
      GPU_LOG_INFO("[ResourceSystem] 开始关闭...");

      m_stagingManager.shutdown();
      m_descriptorAllocator.shutdown();

      // 销毁布局缓存
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      if (device != VK_NULL_HANDLE)
      {
        std::lock_guard<std::mutex> lock(m_layoutCacheMutex);
        for (auto &[hash, layout] : m_layoutCache)
        {
          vkDestroyDescriptorSetLayout(device, layout, nullptr);
        }
        m_layoutCache.clear();
      }

      m_initialized = false;
      GPU_LOG_INFO("[ResourceSystem] 已关闭");
    }

    GpuResult ResourceSystem::createBuffer(VkDeviceSize size, BufferUsage usage, GpuBuffer *outBuffer)
    {
      auto &core = VulkanCore::instance();

      // 转换用途标志
      VkBufferUsageFlags vkUsage = 0;
      if (hasFlag(usage, BufferUsage::StorageBuffer))
        vkUsage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
      if (hasFlag(usage, BufferUsage::UniformBuffer))
        vkUsage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
      if (hasFlag(usage, BufferUsage::IndirectBuffer))
        vkUsage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
      if (hasFlag(usage, BufferUsage::TransferSrc))
        vkUsage |= VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      if (hasFlag(usage, BufferUsage::TransferDst))
        vkUsage |= VK_BUFFER_USAGE_TRANSFER_DST_BIT;

      VkBufferCreateInfo bufferInfo{};
      bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      bufferInfo.size = size;
      bufferInfo.usage = vkUsage;
      bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

      // VMA 分配选项
      VmaAllocationCreateInfo allocInfo{};

      if (hasFlag(usage, BufferUsage::DeviceLocal) && hasFlag(usage, BufferUsage::HostVisible))
      {
        // ReBAR / 统一内存: DEVICE_LOCAL + HOST_VISIBLE
        allocInfo.usage = VMA_MEMORY_USAGE_UNKNOWN;
        allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        allocInfo.preferredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      }
      else if (hasFlag(usage, BufferUsage::DeviceLocal))
      {
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
      }
      else if (hasFlag(usage, BufferUsage::HostCached))
      {
        allocInfo.usage = VMA_MEMORY_USAGE_GPU_TO_CPU;
      }
      else if (hasFlag(usage, BufferUsage::HostVisible))
      {
        allocInfo.usage = VMA_MEMORY_USAGE_CPU_TO_GPU;
      }
      else
      {
        allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
      }

      // 持久映射: 创建时即映射, 省去每帧 map/unmap 调用
      if (hasFlag(usage, BufferUsage::PersistentMapped))
      {
        allocInfo.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT;
      }

      VmaAllocationInfo vmaAllocInfo{};
      VkResult result = vmaCreateBuffer(
          core.getVmaAllocator(),
          &bufferInfo,
          &allocInfo,
          &outBuffer->buffer,
          &outBuffer->allocation,
          &vmaAllocInfo);

      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[ResourceSystem] 创建 Buffer 失败: %d", static_cast<int>(result));
        return GpuResult::ErrorBufferAllocationFailed;
      }

      outBuffer->size = size;
      outBuffer->usage = usage;
      outBuffer->mappedPtr = vmaAllocInfo.pMappedData; // 持久映射时非 null

      return GpuResult::Success;
    }

    void ResourceSystem::destroyBuffer(GpuBuffer &buffer)
    {
      if (!buffer.isValid())
        return;

      auto &core = VulkanCore::instance();

      if (buffer.isMapped() && buffer.allocation != VK_NULL_HANDLE)
      {
        vmaUnmapMemory(core.getVmaAllocator(), buffer.allocation);
      }

      if (buffer.allocation != VK_NULL_HANDLE)
        vmaDestroyBuffer(core.getVmaAllocator(), buffer.buffer, buffer.allocation);

      buffer.buffer = VK_NULL_HANDLE;
      buffer.allocation = VK_NULL_HANDLE;
      buffer.size = 0;
      buffer.mappedPtr = nullptr;
    }

    void *ResourceSystem::mapBuffer(GpuBuffer &buffer)
    {
      if (!buffer.isValid())
        return nullptr;
      if (buffer.isMapped())
        return buffer.mappedPtr;

      auto &core = VulkanCore::instance();

      VkResult result = vmaMapMemory(core.getVmaAllocator(), buffer.allocation, &buffer.mappedPtr);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[ResourceSystem] 映射 Buffer 失败: %d", static_cast<int>(result));
        return nullptr;
      }

      return buffer.mappedPtr;
    }

    void ResourceSystem::unmapBuffer(GpuBuffer &buffer)
    {
      if (!buffer.isValid() || !buffer.isMapped())
        return;

      // Persistent-mapped or heap sub-buffer: keep mappedPtr alive.
      if (hasFlag(buffer.usage, BufferUsage::PersistentMapped) || buffer.allocation == VK_NULL_HANDLE)
        return;

      auto &core = VulkanCore::instance();
      vmaUnmapMemory(core.getVmaAllocator(), buffer.allocation);
      buffer.mappedPtr = nullptr;
    }

    GpuResult ResourceSystem::createDescriptorSetLayout(
        const VkDescriptorSetLayoutBinding *bindings,
        uint32_t bindingCount,
        VkDescriptorSetLayout *outLayout)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkDescriptorSetLayoutCreateInfo layoutInfo{};
      layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      layoutInfo.bindingCount = bindingCount;
      layoutInfo.pBindings = bindings;

      VkResult result = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, outLayout);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[ResourceSystem] 创建描述符布局失败: %d", static_cast<int>(result));
        return GpuResult::ErrorUnknown;
      }

      return GpuResult::Success;
    }

    void ResourceSystem::destroyDescriptorSetLayout(VkDescriptorSetLayout layout)
    {
      if (layout == VK_NULL_HANDLE)
        return;

      auto &core = VulkanCore::instance();
      vkDestroyDescriptorSetLayout(core.getDevice(), layout, nullptr);
    }

    void ResourceSystem::updateDescriptorSets(const VkWriteDescriptorSet *writes, uint32_t writeCount)
    {
      auto &core = VulkanCore::instance();
      vkUpdateDescriptorSets(core.getDevice(), writeCount, writes, 0, nullptr);
    }

    GpuResult ResourceSystem::uploadToBuffer(VkCommandBuffer cmdBuffer,
                                             const void *data, VkDeviceSize size,
                                             VkBuffer dstBuffer, VkDeviceSize dstOffset)
    {
      // 从 Staging 分配空间
      VkDeviceSize stagingOffset = 0;
      void *mappedPtr = nullptr;

      GpuResult result = m_stagingManager.allocate(size, 16, &stagingOffset, &mappedPtr);
      if (result != GpuResult::Success)
      {
        return result;
      }

      // 拷贝数据到 Staging
      memcpy(mappedPtr, data, size);

      // 录制拷贝命令
      VkBufferCopy copyRegion{};
      copyRegion.srcOffset = stagingOffset;
      copyRegion.dstOffset = dstOffset;
      copyRegion.size = size;

      vkCmdCopyBuffer(cmdBuffer, m_stagingManager.getBuffer(), dstBuffer, 1, &copyRegion);

      return GpuResult::Success;
    }

    void ResourceSystem::resetFrame()
    {
      m_descriptorAllocator.reset();
      m_stagingManager.reset();
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
