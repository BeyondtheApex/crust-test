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

      // 初始化 pin 引用计数 (全部为 0)
      m_pinCount.resize(capacity, 0);

      // 创建 GPU Buffer
      VkDeviceSize bufferSize = static_cast<VkDeviceSize>(capacity) * m_slotSize;

      VkBufferCreateInfo bufferInfo = {};
      bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
      bufferInfo.size = bufferSize;
      bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

      VmaAllocationCreateInfo allocInfo = {};

#if CRUST_GPU_DEBUG_READBACK
      // Debug 模式: Host Visible + 持久映射，便於 CPU 讀回調試
      allocInfo.usage = VMA_MEMORY_USAGE_AUTO;
      allocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                        VMA_ALLOCATION_CREATE_MAPPED_BIT;
#else
      // Production 模式: GPU Only，性能最優
      // 注意: CPU 端的 slot 初始化需要使用 vkCmdUpdateBuffer
      allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
      allocInfo.flags = 0;
#endif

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

#if CRUST_GPU_DEBUG_READBACK
      m_mappedData = resultInfo.pMappedData;
      if (!m_mappedData)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to get mapped pointer (debug mode)");
        shutdown();
        return false;
      }
      std::memset(m_mappedData, 0, bufferSize);
#else
      // Production 模式: 使用 GPU 命令初始化 buffer
      m_mappedData = nullptr;
      if (!initializeBufferGpu(bufferSize))
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to initialize buffer via GPU");
        shutdown();
        return false;
      }
#endif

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
      m_pinCount.clear();

      m_initialized = false;
      GPU_LOG_INFO("[RegionCache2DPool] Shutdown complete");
    }

#if !CRUST_GPU_DEBUG_READBACK
    bool GpuRegionCache2DPool::initializeBufferGpu(VkDeviceSize bufferSize)
    {
      // 創建臨時 Command Pool
      VkCommandPool cmdPool = VK_NULL_HANDLE;
      auto poolResult = VulkanCore::instance().createComputeCommandPool(
          VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, &cmdPool);
      if (poolResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to create command pool for initialization");
        return false;
      }

      // 分配 Command Buffer
      VkCommandBufferAllocateInfo cmdAllocInfo = {};
      cmdAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      cmdAllocInfo.commandPool = cmdPool;
      cmdAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      cmdAllocInfo.commandBufferCount = 1;

      VkCommandBuffer cmdBuffer = VK_NULL_HANDLE;
      VkResult result = vkAllocateCommandBuffers(
          VulkanCore::instance().getDevice(), &cmdAllocInfo, &cmdBuffer);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to allocate command buffer");
        VulkanCore::instance().destroyCommandPool(cmdPool);
        return false;
      }

      // 開始錄製命令
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(cmdBuffer, &beginInfo);

      // 使用 vkCmdFillBuffer 將整個 buffer 填充為 SKIP_SAMPLING_Y_UNCOMPUTED
      // 對於 Cache2D 區域：Phase 1 Interp 會覆蓋這些值，所以初始值無關緊要
      // 對於 SurfaceHeight 區域：Phase 1 Interp 會計算並寫入
      // 對於 SkipSamplingY 區域：UNCOMPUTED 是正確的初始值，Phase 3 懶惰計算
      vkCmdFillBuffer(cmdBuffer, m_buffer, 0, bufferSize,
                      static_cast<uint32_t>(SKIP_SAMPLING_Y_UNCOMPUTED));

      // 結束錄製
      vkEndCommandBuffer(cmdBuffer);

      // 創建 Fence 用於同步
      VkFence fence = VK_NULL_HANDLE;
      auto fenceResult = VulkanCore::instance().createFence(false, &fence);
      if (fenceResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to create fence");
        VulkanCore::instance().destroyCommandPool(cmdPool);
        return false;
      }

      // 提交命令
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &cmdBuffer;

      result = vkQueueSubmit(VulkanCore::instance().getComputeQueue(), 1, &submitInfo, fence);
      if (result != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[RegionCache2DPool] Failed to submit initialization commands");
        vkDestroyFence(VulkanCore::instance().getDevice(), fence, nullptr);
        VulkanCore::instance().destroyCommandPool(cmdPool);
        return false;
      }

      // 等待完成
      VulkanCore::instance().waitForFence(fence);

      // 清理臨時資源
      vkDestroyFence(VulkanCore::instance().getDevice(), fence, nullptr);
      VulkanCore::instance().destroyCommandPool(cmdPool);

      GPU_LOG_INFO("[RegionCache2DPool] GPU buffer initialization complete ({:.2f} MB)",
                   bufferSize / (1024.0 * 1024.0));
      return true;
    }
#endif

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

      // 从 LRU 尾部 (最久未使用) 开始遍历, 跳过 pinned slot
      for (auto it = m_lruQueue.rbegin(); it != m_lruQueue.rend(); ++it)
      {
        uint32_t slot = *it;
        if (!m_pinCount.empty() && m_pinCount[slot] > 0)
          continue; // 被 in-flight 帧使用, 跳过

        // 找到可驱逐的 slot
        auto fwdIt = std::prev(it.base()); // reverse_iterator → forward iterator
        m_lruQueue.erase(fwdIt);

        SlotInfo &info = m_slots[slot];
        m_slotMap.erase(info.pos);

        if (m_evictionCallback)
          m_evictionCallback(info.pos);

        GPU_LOG_DEBUG("[RegionCache2DPool] Evicted slot %u (region %d, %d)",
                      slot, info.pos.x, info.pos.z);
        return slot;
      }

      GPU_LOG_ERROR("[RegionCache2DPool] Cannot evict: all %zu slots are pinned",
                    m_lruQueue.size());
      return REGION_INVALID_SLOT;
    }

    // ============================================================================
    // In-flight slot 保护
    // ============================================================================

    void GpuRegionCache2DPool::pinSlot(uint32_t slot)
    {
      if (slot < m_capacity && !m_pinCount.empty())
        m_pinCount[slot]++;
    }

    void GpuRegionCache2DPool::unpinSlot(uint32_t slot)
    {
      if (slot < m_capacity && !m_pinCount.empty() && m_pinCount[slot] > 0)
        m_pinCount[slot]--;
    }

    void GpuRegionCache2DPool::pinSlots(const uint32_t *slots, size_t count)
    {
      for (size_t i = 0; i < count; i++)
        pinSlot(slots[i]);
    }

    void GpuRegionCache2DPool::unpinSlots(const uint32_t *slots, size_t count)
    {
      for (size_t i = 0; i < count; i++)
        unpinSlot(slots[i]);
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
      if (!m_initialized || slot >= m_capacity)
      {
        return;
      }

#if CRUST_GPU_DEBUG_READBACK
      // Debug 模式: CPU 端直接初始化
      if (!m_mappedData)
      {
        return;
      }
      char *slotBase = static_cast<char *>(m_mappedData) + slot * m_slotSize;
      int32_t *skipYArray = reinterpret_cast<int32_t *>(slotBase + getSkipSamplingYOffset());
      for (uint32_t i = 0; i < SKIP_SAMPLING_Y_PER_REGION; ++i)
      {
        skipYArray[i] = SKIP_SAMPLING_Y_UNCOMPUTED;
      }
#else
      // Production 模式: 添加到待初始化列表，稍後批量 GPU 初始化
      m_pendingInitSlots.push_back(slot);
#endif
    }

#if !CRUST_GPU_DEBUG_READBACK
    void GpuRegionCache2DPool::flushPendingSkipSamplingYInit(VkCommandBuffer cmdBuffer)
    {
      if (m_pendingInitSlots.empty())
      {
        return;
      }

      // 對每個待初始化的 slot，使用 vkCmdFillBuffer 填充 SkipSamplingY 區域
      const size_t skipYOffset = getSkipSamplingYOffset();
      const VkDeviceSize skipYSize = SKIP_SAMPLING_Y_PER_REGION * sizeof(int32_t); // 16 * 4 = 64 bytes

      for (uint32_t slot : m_pendingInitSlots)
      {
        VkDeviceSize slotBaseOffset = static_cast<VkDeviceSize>(slot) * m_slotSize;
        VkDeviceSize fillOffset = slotBaseOffset + skipYOffset;

        vkCmdFillBuffer(cmdBuffer, m_buffer, fillOffset, skipYSize,
                        static_cast<uint32_t>(SKIP_SAMPLING_Y_UNCOMPUTED));
      }

      // 添加 memory barrier 確保後續 shader 讀取到初始化後的值
      VkMemoryBarrier barrier = {};
      barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

      vkCmdPipelineBarrier(cmdBuffer,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           0, 1, &barrier, 0, nullptr, 0, nullptr);

      GPU_LOG_DEBUG("[RegionCache2DPool] Flushed {} pending SkipSamplingY inits",
                    m_pendingInitSlots.size());
      m_pendingInitSlots.clear();
    }
#endif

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