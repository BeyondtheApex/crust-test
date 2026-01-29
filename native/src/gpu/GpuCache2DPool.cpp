/**
 * @file GpuCache2DPool.cpp
 * @brief GPU 2D 噪声缓存池实现
 */

#ifdef CRUST_USE_VULKAN

#include "gpu/GpuCache2DPool.h"
#include "gpu/VulkanCore.h"
#include "world/ChunkColumn.h"
#include "gpu/GpuCommon.h"
#include <cstring>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 生命周期
    // ============================================================================

    GpuCache2DPool::~GpuCache2DPool()
    {
      shutdown();
    }

    bool GpuCache2DPool::initialize(uint32_t capacity, uint32_t customNoiseCount)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[Cache2DPool] Already initialized");
        return true;
      }

      m_capacity = capacity;
      m_customNoiseCount = customNoiseCount;
      m_slotSize = calculateCache2DSlotSize(customNoiseCount);

      // 分配槽位信息数组
      m_slots.resize(capacity);

      // 初始化空闲槽位栈 (倒序填充,这样分配时从 0 开始)
      m_freeSlots.reserve(capacity);
      for (uint32_t i = capacity; i > 0; --i)
      {
        m_freeSlots.push_back(i - 1);
      }

      // 创建 GPU Buffer (Host Visible,持久映射)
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
        GPU_LOG_ERROR("[Cache2DPool] Failed to create buffer: {}", static_cast<int>(result));
        return false;
      }

      // 获取持久映射指针
      m_mappedData = resultInfo.pMappedData;
      if (!m_mappedData)
      {
        GPU_LOG_ERROR("[Cache2DPool] Failed to get mapped pointer");
        shutdown();
        return false;
      }

      // 清零 buffer
      std::memset(m_mappedData, 0, bufferSize);

      m_initialized = true;
      GPU_LOG_INFO("[Cache2DPool] Initialized: {} slots × {} bytes (8+{} noises), total {:.2f} MB",
                   capacity, m_slotSize, m_customNoiseCount, bufferSize / (1024.0 * 1024.0));

      return true;
    }

    void GpuCache2DPool::shutdown()
    {
      if (!m_initialized)
        return;

      // 销毁 GPU 资源
      if (m_buffer != VK_NULL_HANDLE)
      {
        vmaDestroyBuffer(VulkanCore::instance().getVmaAllocator(), m_buffer, m_allocation);
        m_buffer = VK_NULL_HANDLE;
        m_allocation = VK_NULL_HANDLE;
        m_mappedData = nullptr;
      }

      // 清理数据结构
      m_slotMap.clear();
      m_slots.clear();
      m_lruQueue.clear();
      m_freeSlots.clear();

      m_initialized = false;
      GPU_LOG_INFO("[Cache2DPool] Shutdown complete");
    }

    // ============================================================================
    // 槽位管理
    // ============================================================================

    uint32_t GpuCache2DPool::allocateSlot(ChunkColumn *column)
    {
      if (!m_initialized || !column)
      {
        return CACHE2D_INVALID_SLOT;
      }

      ChunkPos pos = {column->getChunkX(), column->getChunkZ()};

      // 检查是否已存在
      auto it = m_slotMap.find(pos);
      if (it != m_slotMap.end())
      {
        // 已存在,更新 LRU 并返回
        touchSlot(it->second);
        return it->second;
      }

      // 需要分配新槽位
      uint32_t slot;

      if (!m_freeSlots.empty())
      {
        // 从空闲栈分配
        slot = m_freeSlots.back();
        m_freeSlots.pop_back();
      }
      else
      {
        // 需要淘汰
        slot = evictLRU();
      }

      // 设置槽位信息
      SlotInfo &info = m_slots[slot];
      info.pos = pos;
      info.column = column;

      // 添加到 LRU 队列 (front = 最近使用)
      m_lruQueue.push_front(slot);
      info.lruIt = m_lruQueue.begin();

      // 添加到映射
      m_slotMap[pos] = slot;

      // 更新 ChunkColumn
      column->setGpuCacheSlot(static_cast<int32_t>(slot));

      return slot;
    }

    bool GpuCache2DPool::hasSlot(const ChunkPos &pos) const
    {
      return m_slotMap.find(pos) != m_slotMap.end();
    }

    uint32_t GpuCache2DPool::getSlot(const ChunkPos &pos) const
    {
      auto it = m_slotMap.find(pos);
      if (it != m_slotMap.end())
      {
        return it->second;
      }
      return CACHE2D_INVALID_SLOT;
    }

    void GpuCache2DPool::touchSlot(uint32_t slot)
    {
      if (slot >= m_capacity)
        return;

      SlotInfo &info = m_slots[slot];

      // 移动到 LRU 队列前端
      m_lruQueue.erase(info.lruIt);
      m_lruQueue.push_front(slot);
      info.lruIt = m_lruQueue.begin();
    }

    uint32_t GpuCache2DPool::evictLRU()
    {
      if (m_lruQueue.empty())
      {
        GPU_LOG_ERROR("[Cache2DPool] Cannot evict: queue is empty");
        return CACHE2D_INVALID_SLOT;
      }

      // 获取最久未使用的槽位 (back)
      uint32_t slot = m_lruQueue.back();
      m_lruQueue.pop_back();

      SlotInfo &info = m_slots[slot];

      // 从映射中移除
      m_slotMap.erase(info.pos);

      // 通知 ChunkColumn 缓存失效
      if (info.column)
      {
        info.column->invalidateGpuCache();

        // 触发回调
        if (m_evictionCallback)
        {
          m_evictionCallback(info.column);
        }
      }

      // 清理槽位信息
      info.column = nullptr;

      return slot;
    }

    // ============================================================================
    // 数据上传
    // ============================================================================

    void GpuCache2DPool::uploadCache(uint32_t slot, const Cache2DGrid &data)
    {
      if (!m_initialized || slot >= m_capacity || !m_mappedData)
      {
        GPU_LOG_ERROR("[Cache2DPool] uploadCache failed: invalid state");
        return;
      }

      // 计算偏移并写入 (只写入标准 7 个噪声的数据,槽位可能更大)
      char *dst = static_cast<char *>(m_mappedData) + slot * m_slotSize;
      std::memcpy(dst, &data, sizeof(Cache2DGrid));

      // VMA 自动处理内存同步,无需显式 flush
      // (因为我们使用了 VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT)
    }

    void GpuCache2DPool::uploadCacheBatch(const uint32_t *slots,
                                          const Cache2DGrid *data,
                                          size_t count)
    {
      if (!m_initialized || !m_mappedData || !slots || !data)
      {
        return;
      }

      for (size_t i = 0; i < count; ++i)
      {
        uint32_t slot = slots[i];
        if (slot < m_capacity)
        {
          char *dst = static_cast<char *>(m_mappedData) + slot * m_slotSize;
          std::memcpy(dst, &data[i], sizeof(Cache2DGrid));
        }
      }
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
