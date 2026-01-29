/**
 * @file GpuRegionCache2DPool.cpp
 * @brief GPU Region-based 2D 噪声缓存池实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/VulkanCore.h"
#include "gpu/GpuCommon.h"
#include <cstring>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 生命周期
    // ============================================================================

    GpuRegionCache2DPool::~GpuRegionCache2DPool()
    {
      shutdown();
    }

    bool GpuRegionCache2DPool::initialize(uint32_t capacity, uint32_t customNoiseCount)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[RegionCache2DPool] Already initialized");
        return true;
      }

      m_capacity = capacity;
      m_customNoiseCount = customNoiseCount;
      m_slotSize = calcRegionSlotSize(customNoiseCount);

      // 分配槽位信息数组
      m_slots.resize(capacity);

      // 初始化空闲槽位栈 (倒序填充)
      m_freeSlots.reserve(capacity);
      for (uint32_t i = capacity; i > 0; --i)
      {
        m_freeSlots.push_back(i - 1);
      }

      // 创建 GPU Buffer (Host Visible, 持久映射)
      VkDeviceSize bufferSize = static_cast<VkDeviceSize>(capacity) * m_slotSize;

      VkBufferCreateInfo bufferInfo = {};
      bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      bufferInfo.size = bufferSize;
      bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
      bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

      VmaAllocationCreateInfo allocInfo = {};
      allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
      allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                        VMA_ALLOCATION_CREATE_MAPPED_BIT;

      VmaAllocationInfo resultInfo;
      VkResult result = vmaCreateBuffer(
          VulkanCore::instance().getVmaAllocator(),
          &bufferInfo,
          &allocInfo,
          &m_buffer,
          &m_allocation,
          &resultInfo);

      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to create buffer: {}", static_cast<int>(result));
        return false;
      }

      m_mappedData = resultInfo.pMappedData;
      if (!m_mappedData)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to get mapped pointer");
        shutdown();
        return false;
      }

      std::memset(m_mappedData, 0, bufferSize);

      m_initialized = true;
      GPU_LOG_INFO("[RegionCache2DPool] Initialized: {} slots × {} bytes/slot (8+{} noises), total {:.2f} MB",
                   capacity, m_slotSize, m_customNoiseCount, bufferSize / (1024.0 * 1024.0));
      GPU_LOG_INFO("[RegionCache2DPool]   Per-region: {} Chunks × {} floats/Chunk + {} surfaceHeights + {} skipSamplingY",
                   CHUNKS_PER_REGION, calcChunkCache2DFloats(m_customNoiseCount),
                   SURFACE_HEIGHTS_PER_REGION, SKIP_SAMPLING_Y_PER_REGION);

      return true;
    }

    void GpuRegionCache2DPool::shutdown()
    {
      if (!m_initialized)
        return;

      if (m_buffer != VK_NULL_HANDLE)
      {
        vmaDestroyBuffer(VulkanCore::instance().getVmaAllocator(), m_buffer, m_allocation);
        m_buffer = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
        m_mappedData = nullptr;
      }

      m_slotMap.clear();
      m_slots.clear();
      m_lruQueue.clear();
      m_freeSlots.clear();

      m_initialized = false;
      GPU_LOG_INFO("[RegionCache2DPool] Shutdown complete");
    }

    // ============================================================================
    // 槽位管理
    // ============================================================================

    uint32_t GpuRegionCache2DPool::allocateSlot(const RegionPos &regionPos)
    {
      if (!m_initialized)
      {
        return REGION_INVALID_SLOT;
      }

      // 检查是否已存在
      auto it = m_slotMap.find(regionPos);
      if (it != m_slotMap.end())
      {
        touchSlot(it->second);
        return it->second;
      }

      // 需要分配新槽位
      uint32_t slot;
      if (!m_freeSlots.empty())
      {
        slot = m_freeSlots.back();
        m_freeSlots.pop_back();
      }
      else
      {
        slot = evictLRU();
        if (slot == REGION_INVALID_SLOT)
        {
          return REGION_INVALID_SLOT;
        }
      }

      // 设置槽位信息
      SlotInfo &info = m_slots[slot];
      info.pos = regionPos;

      // 初始化 skipSamplingAboveY 为 UNCOMPUTED
      initSlotSkipSamplingY(slot);

      // 添加到 LRU 队列
      m_lruQueue.push_front(slot);
      info.lruIt = m_lruQueue.begin();

      // 添加到映射
      m_slotMap[regionPos] = slot;

      GPU_LOG_DEBUG("[RegionCache2DPool] Allocated slot %u for region (%d, %d)",
                    slot, regionPos.x, regionPos.z);

      return slot;
    }

    bool GpuRegionCache2DPool::hasSlot(const RegionPos &regionPos) const
    {
      return m_slotMap.find(regionPos) != m_slotMap.end();
    }

    uint32_t GpuRegionCache2DPool::getSlot(const RegionPos &regionPos) const
    {
      auto it = m_slotMap.find(regionPos);
      if (it != m_slotMap.end())
      {
        return it->second;
      }
      return REGION_INVALID_SLOT;
    }

    void GpuRegionCache2DPool::touchSlot(uint32_t slot)
    {
      if (slot >= m_capacity)
        return;

      SlotInfo &info = m_slots[slot];
      m_lruQueue.erase(info.lruIt);
      m_lruQueue.push_front(slot);
      info.lruIt = m_lruQueue.begin();
    }

    uint32_t GpuRegionCache2DPool::evictLRU()
    {
      if (m_lruQueue.empty())
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Cannot evict: queue is empty");
        return REGION_INVALID_SLOT;
      }

      uint32_t slot = m_lruQueue.back();
      m_lruQueue.pop_back();

      SlotInfo &info = m_slots[slot];

      // 从映射中移除
      m_slotMap.erase(info.pos);

      // 触发回调
      if (m_evictionCallback)
      {
        m_evictionCallback(info.pos);
      }

      GPU_LOG_DEBUG("[RegionCache2DPool] Evicted slot %u (region %d, %d)",
                    slot, info.pos.x, info.pos.z);

      return slot;
    }

    // ============================================================================
    // GPU 资源访问
    // ============================================================================

    VkDeviceSize GpuRegionCache2DPool::getBufferSize() const
    {
      return static_cast<VkDeviceSize>(m_capacity) * m_slotSize;
    }

    void *GpuRegionCache2DPool::getSlotMappedPtr(uint32_t slot)
    {
      if (!m_initialized || slot >= m_capacity || !m_mappedData)
      {
        return nullptr;
      }
      return static_cast<char *>(m_mappedData) + slot * m_slotSize;
    }

    // ============================================================================
    // skipSamplingAboveY 操作
    // ============================================================================

    void GpuRegionCache2DPool::initSlotSkipSamplingY(uint32_t slot)
    {
      if (!m_initialized || slot >= m_capacity || !m_mappedData)
      {
        return;
      }

      // 获取 skipSamplingAboveY 数组在 Slot 内的起始地址
      char *slotBase = static_cast<char *>(m_mappedData) + slot * m_slotSize;
      int32_t *skipYArray = reinterpret_cast<int32_t *>(slotBase + getSkipSamplingYOffset());

      // 将所有 16 个值设为 UNCOMPUTED
      for (uint32_t i = 0; i < SKIP_SAMPLING_Y_PER_REGION; ++i)
      {
        skipYArray[i] = SKIP_SAMPLING_Y_UNCOMPUTED;
      }
    }

    int32_t GpuRegionCache2DPool::getChunkSkipSamplingY(uint32_t slot, int32_t localX, int32_t localZ) const
    {
      if (!m_initialized || slot >= m_capacity || !m_mappedData)
      {
        return SKIP_SAMPLING_Y_UNCOMPUTED;
      }

      if (localX < 0 || localX >= REGION_SIZE || localZ < 0 || localZ >= REGION_SIZE)
      {
        return SKIP_SAMPLING_Y_UNCOMPUTED;
      }

      const char *slotBase = static_cast<const char *>(m_mappedData) + slot * m_slotSize;
      const int32_t *skipYArray = reinterpret_cast<const int32_t *>(slotBase + calcSkipSamplingYOffset(m_customNoiseCount));
      uint32_t chunkIdx = localZ * REGION_SIZE + localX;

      return skipYArray[chunkIdx];
    }

    void GpuRegionCache2DPool::setChunkSkipSamplingY(uint32_t slot, int32_t localX, int32_t localZ, int32_t value)
    {
      if (!m_initialized || slot >= m_capacity || !m_mappedData)
      {
        return;
      }

      if (localX < 0 || localX >= REGION_SIZE || localZ < 0 || localZ >= REGION_SIZE)
      {
        return;
      }

      char *slotBase = static_cast<char *>(m_mappedData) + slot * m_slotSize;
      int32_t *skipYArray = reinterpret_cast<int32_t *>(slotBase + calcSkipSamplingYOffset(m_customNoiseCount));
      uint32_t chunkIdx = localZ * REGION_SIZE + localX;

      skipYArray[chunkIdx] = value;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN