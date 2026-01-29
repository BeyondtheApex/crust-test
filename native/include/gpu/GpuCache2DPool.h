/**
 * @file GpuCache2DPool.h
 * @brief GPU 2D 噪声缓存池
 *
 * =============================================================================
 * 设计原理
 * =============================================================================
 *
 * 管理 VE 阶段预计算的 2D 噪声在 GPU 端的存储:
 *
 * 1. **Ring Buffer 模式**:
 *    - 固定容量的 GPU Buffer (例如 4096 槽位 = 3.2 MB)
 *    - 每个槽位存储一个 ChunkColumn 的 Cache2DGrid (800 bytes)
 *    - LRU 策略淘汰旧数据
 *
 * 2. **CPU 端追踪**:
 *    - CPU 维护 ChunkPos → Slot 的映射
 *    - ChunkColumn 存储 gpuCacheSlot_ 用于快速查找
 *    - 淘汰时通过回调通知 ChunkColumn
 *
 * 3. **数据流**:
 *    - VE(GPU) → Cache2DGrid(CPU) → GpuCache2DPool → Section Shader
 *    - 同一列的多个 Section 共享同一个 Slot
 *
 * =============================================================================
 */

#ifndef CRUST_GPU_CACHE2D_POOL_H
#define CRUST_GPU_CACHE2D_POOL_H

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceMap.h"
#include <unordered_map>
#include <list>
#include <functional>

namespace crust
{

  // 前向声明
  class ChunkColumn;

  namespace gpu
  {

    // ============================================================================
    // 配置常量
    // ============================================================================

    /// 默认槽位容量 (4096 槽位)
    constexpr uint32_t CACHE2D_POOL_DEFAULT_CAPACITY = 4096;

    /// 标准 2D 噪声数量 (7 个固定噪声: 0-6)
    constexpr uint32_t CACHE2D_STANDARD_NOISE_COUNT = 7;

    /// 每个噪声的采样点数量 (5×5 网格)
    constexpr uint32_t CACHE2D_POINTS_PER_NOISE = 25;

    /// 标准槽位大小 (仅 7 个噪声,用于回读到 CPU)
    constexpr size_t CACHE2D_STANDARD_SLOT_SIZE = CACHE2D_STANDARD_NOISE_COUNT * CACHE2D_POINTS_PER_NOISE * sizeof(float);

    /// 无效槽位索引
    constexpr uint32_t CACHE2D_INVALID_SLOT = 0xFFFFFFFF;

    /// 计算 GPU 槽位大小 (7 + customNoiseCount) × 25 × 4 bytes
    inline constexpr size_t calculateCache2DSlotSize(uint32_t customNoiseCount)
    {
      return (CACHE2D_STANDARD_NOISE_COUNT + customNoiseCount) * CACHE2D_POINTS_PER_NOISE * sizeof(float);
    }

    // ============================================================================
    // ChunkPos 哈希
    // ============================================================================

    struct ChunkPos
    {
      int32_t x;
      int32_t z;

      bool operator==(const ChunkPos &other) const
      {
        return x == other.x && z == other.z;
      }
    };

    struct ChunkPosHash
    {
      size_t operator()(const ChunkPos &pos) const
      {
        // 使用 FNV-1a 哈希变体
        size_t hash = 14695981039346656037ULL;
        hash ^= static_cast<size_t>(pos.x);
        hash *= 1099511628211ULL;
        hash ^= static_cast<size_t>(pos.z);
        hash *= 1099511628211ULL;
        return hash;
      }
    };

    // ============================================================================
    // GPU 2D 缓存池
    // ============================================================================

    /**
     * @class GpuCache2DPool
     * @brief GPU 端 2D 噪声缓存池
     *
     * 管理固定容量的 GPU Buffer,用于存储 VE 预计算的 2D 噪声。
     * 使用 LRU 策略淘汰旧数据。
     */
    class GpuCache2DPool
    {
    public:
      /// 淘汰回调类型 (通知 ChunkColumn 其 GPU 缓存已失效)
      using EvictionCallback = std::function<void(ChunkColumn *)>;

      GpuCache2DPool() = default;
      ~GpuCache2DPool();

      // 禁止拷贝
      GpuCache2DPool(const GpuCache2DPool &) = delete;
      GpuCache2DPool &operator=(const GpuCache2DPool &) = delete;

      /**
       * 初始化缓存池
       * @param capacity 槽位容量
       * @param customNoiseCount 自定义 2D 噪声数量 (除标准 8 个之外)
       * @return 成功返回 true
       */
      bool initialize(uint32_t capacity = CACHE2D_POOL_DEFAULT_CAPACITY,
                      uint32_t customNoiseCount = 0);

      /**
       * 释放资源
       */
      void shutdown();

      /**
       * 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // ========================================================================
      // 槽位管理
      // ========================================================================

      /**
       * 分配或获取槽位
       * @param column ChunkColumn 指针 (用于淘汰回调)
       * @return 槽位索引
       */
      uint32_t allocateSlot(ChunkColumn *column);

      /**
       * 检查是否有槽位
       * @param pos Chunk 坐标
       * @return 有返回 true
       */
      bool hasSlot(const ChunkPos &pos) const;

      /**
       * 获取槽位 (不分配)
       * @param pos Chunk 坐标
       * @return 槽位索引,或 CACHE2D_INVALID_SLOT
       */
      uint32_t getSlot(const ChunkPos &pos) const;

      /**
       * 更新 LRU (标记最近使用)
       * @param slot 槽位索引
       */
      void touchSlot(uint32_t slot);

      // ========================================================================
      // 数据上传
      // ========================================================================

      /**
       * 上传标准缓存数据到指定槽位 (仅 8 个标准噪声)
       * @param slot 槽位索引
       * @param data 缓存数据 (Cache2DGrid = 800 bytes)
       */
      void uploadCache(uint32_t slot, const Cache2DGrid &data);

      /**
       * 批量上传多个槽位
       * @param slots 槽位索引数组
       * @param data 缓存数据数组
       * @param count 数量
       */
      void uploadCacheBatch(const uint32_t *slots, const Cache2DGrid *data, size_t count);

      // ========================================================================
      // Vulkan 资源访问
      // ========================================================================

#ifdef CRUST_USE_VULKAN
      /**
       * 获取 GPU Buffer
       */
      VkBuffer getBuffer() const { return m_buffer; }

      /**
       * 获取 Buffer 大小 (字节)
       */
      VkDeviceSize getBufferSize() const
      {
        return static_cast<VkDeviceSize>(m_capacity) * m_slotSize;
      }

      /**
       * 获取单个槽位大小 (字节)
       */
      size_t getSlotSize() const { return m_slotSize; }

      /**
       * 获取自定义噪声数量
       */
      uint32_t getCustomNoiseCount() const { return m_customNoiseCount; }

      /**
       * 获取总噪声数量 (8 + customNoiseCount)
       */
      uint32_t getTotalNoiseCount() const { return CACHE2D_STANDARD_NOISE_COUNT + m_customNoiseCount; }
#endif

      // ========================================================================
      // 统计信息
      // ========================================================================

      /**
       * 获取当前使用的槽位数
       */
      uint32_t getUsedSlots() const { return static_cast<uint32_t>(m_slotMap.size()); }

      /**
       * 获取总容量
       */
      uint32_t getCapacity() const { return m_capacity; }

      /**
       * 设置淘汰回调
       */
      void setEvictionCallback(EvictionCallback callback) { m_evictionCallback = callback; }

    private:
      // ========================================================================
      // 内部数据结构
      // ========================================================================

      /// 槽位信息
      struct SlotInfo
      {
        ChunkPos pos;                        ///< Chunk 坐标
        ChunkColumn *column = nullptr;       ///< ChunkColumn 指针 (用于淘汰回调)
        std::list<uint32_t>::iterator lruIt; ///< LRU 队列中的位置
      };

      // ========================================================================
      // 成员变量
      // ========================================================================

      bool m_initialized = false;
      uint32_t m_capacity = 0;
      uint32_t m_customNoiseCount = 0;                ///< 自定义 2D 噪声数量
      size_t m_slotSize = CACHE2D_STANDARD_SLOT_SIZE; ///< 单个槽位大小 (字节)

      // Chunk 坐标 → 槽位索引
      std::unordered_map<ChunkPos, uint32_t, ChunkPosHash> m_slotMap;

      // 槽位信息数组
      std::vector<SlotInfo> m_slots;

      // LRU 队列 (front = 最近使用, back = 最久未用)
      std::list<uint32_t> m_lruQueue;

      // 空闲槽位栈
      std::vector<uint32_t> m_freeSlots;

      // 淘汰回调
      EvictionCallback m_evictionCallback;

#ifdef CRUST_USE_VULKAN
      // GPU 资源
      VkBuffer m_buffer = VK_NULL_HANDLE;
      VmaAllocation m_allocation = VK_NULL_HANDLE;
      void *m_mappedData = nullptr; // 持久映射指针
#endif

      // ========================================================================
      // 内部方法
      // ========================================================================

      /**
       * 淘汰最久未使用的槽位
       * @return 被淘汰的槽位索引
       */
      uint32_t evictLRU();
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_GPU_CACHE2D_POOL_H
