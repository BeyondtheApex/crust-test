/**
 * @file GpuRegionCache2DPool.h
 * @brief GPU Region-based 2D 噪声缓存池
 *
 * =============================================================================
 * 设计原理
 * =============================================================================
 *
 * 使用 Region (4×4 Chunk) 为单位管理 2D 噪声和表面高度数据:
 *
 * 1. **Region 定义**:
 *    - 1 Region = 4×4 = 16 Chunks (对齐到世界网格)
 *    - regionX = floorDiv(chunkX, 4)
 *    - regionZ = floorDiv(chunkZ, 4)
 *
 * 2. **Slot 内容** (每 Region):
 *    - 16 Chunks × (7+N) 噪声 × 16 采样点 = 7,168+ bytes (4×4 网格)
 *    - 16 Chunks × 16 表面高度 (4×4 QuartPos) = 512 bytes (int16)
 *
 * 3. **优势**:
 *    - Aquifer dx∈[-3,+1] 访问范围只需最多 2×2=4 个 Region Slot
 *    - 邻居数据查找是简单数组索引
 *    - VE 一次处理 16 Chunks，高效批处理
 *
 * =============================================================================
 * GPU 内存布局
 * =============================================================================
 *
 * RegionSlot (SSBO):
 * ┌─────────────────────────────────────────────────────────────────────┐
 * │ Chunk[0,0] Cache2D │ Chunk[1,0] │ ... │ Chunk[3,3] │ SurfaceHeights │
 * │   (7+N)×16 floats  │            │     │            │  16×16 int16   │
 * └─────────────────────────────────────────────────────────────────────┘
 *
 * =============================================================================
 */

#ifndef CRUST_GPU_REGION_CACHE2D_POOL_H
#define CRUST_GPU_REGION_CACHE2D_POOL_H

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceMap.h"
#include <unordered_map>
#include <list>
#include <functional>
#include <array>
#include <cstring>

namespace crust
{

  // 前向声明
  class ChunkColumn;

  namespace gpu
  {

    // ============================================================================
    // Region 常量
    // ============================================================================

    /// Region 边长 (4 Chunks)
    /// 改为 4 以支持 Aquifer dx∈[-3,+1] 的访问范围，最多只需 2×2=4 个 regions
    constexpr int32_t REGION_SIZE = 4;

    /// Region 内 Chunk 数量 (4×4 = 16)
    constexpr uint32_t CHUNKS_PER_REGION = REGION_SIZE * REGION_SIZE;

    /// 每 Chunk 的表面高度采样点 (4×4 QuartPos)
    constexpr uint32_t SURFACE_HEIGHTS_PER_CHUNK = 16;

    /// Region 内总表面高度数 (16 × 16 = 256)
    constexpr uint32_t SURFACE_HEIGHTS_PER_REGION = CHUNKS_PER_REGION * SURFACE_HEIGHTS_PER_CHUNK;

    /// 默认 Region 池容量 (512 Regions = 8192 Chunks)
    constexpr uint32_t REGION_POOL_DEFAULT_CAPACITY = 512;

    /// 标准 2D 噪声数量 (7: temperature, humidity, continentalness, erosion, ridges, shift_x, shift_z)
    constexpr uint32_t REGION_CACHE2D_STANDARD_NOISE_COUNT = 7;

    /// Large Biomes 2D 噪声数量 (4: temperature_large, humidity_large, continentalness_large, erosion_large)
    constexpr uint32_t REGION_CACHE2D_LARGE_NOISE_COUNT = 4;

    /// 内置 2D 噪声总数 (11 = 7 标准 + 4 Large Biomes)
    constexpr uint32_t REGION_CACHE2D_BUILTIN_NOISE_COUNT = REGION_CACHE2D_STANDARD_NOISE_COUNT + REGION_CACHE2D_LARGE_NOISE_COUNT;

    /// 每噪声采样点数 (4×4 = 16)
    constexpr uint32_t REGION_CACHE2D_POINTS_PER_NOISE = 16;

    /// 无效 Region Slot
    constexpr uint32_t REGION_INVALID_SLOT = 0xFFFFFFFF;

    /// 每 Chunk 的 skipSamplingAboveY 数据大小 (1 int32_t)
    constexpr uint32_t SKIP_SAMPLING_Y_PER_CHUNK = 1;

    /// Region 内 skipSamplingAboveY 总数 (16 int32_t)
    constexpr uint32_t SKIP_SAMPLING_Y_PER_REGION = CHUNKS_PER_REGION * SKIP_SAMPLING_Y_PER_CHUNK;

    /// skipSamplingAboveY 未计算标志值 (INT32_MIN)
    constexpr int32_t SKIP_SAMPLING_Y_UNCOMPUTED = INT32_MIN;

    // ============================================================================
    // Region 坐标
    // ============================================================================

    /// 向下取整除法 (正确处理负数)
    inline constexpr int32_t floorDiv(int32_t a, int32_t b)
    {
      return (a >= 0) ? (a / b) : ((a - b + 1) / b);
    }

    /// 向下取整取模 (结果始终非负)
    inline constexpr int32_t floorMod(int32_t a, int32_t b)
    {
      return ((a % b) + b) % b;
    }

    /// Region 坐标
    struct RegionPos
    {
      int32_t x; ///< Region X = floorDiv(chunkX, 3)
      int32_t z; ///< Region Z = floorDiv(chunkZ, 3)

      bool operator==(const RegionPos &other) const
      {
        return x == other.x && z == other.z;
      }

      /// 从 Chunk 坐标计算 Region 坐标
      static RegionPos fromChunk(int32_t chunkX, int32_t chunkZ)
      {
        return {floorDiv(chunkX, REGION_SIZE), floorDiv(chunkZ, REGION_SIZE)};
      }

      /// 获取此 Region 的基准 Chunk 坐标 (左下角)
      int32_t baseChunkX() const { return x * REGION_SIZE; }
      int32_t baseChunkZ() const { return z * REGION_SIZE; }
    };

    struct RegionPosHash
    {
      size_t operator()(const RegionPos &pos) const
      {
        size_t hash = 14695981039346656037ULL;
        hash ^= static_cast<size_t>(pos.x);
        hash *= 1099511628211ULL;
        hash ^= static_cast<size_t>(pos.z);
        hash *= 1099511628211ULL;
        return hash;
      }
    };

    // ============================================================================
    // Slot 大小计算
    // ============================================================================

    /// 计算单个 Chunk 的 Cache2D 数据大小 (floats)
    /// 包含 11 个内置噪声 (7 标准 + 4 Large Biomes) + 自定义噪声
    inline constexpr uint32_t calcChunkCache2DFloats(uint32_t customNoiseCount)
    {
      return (REGION_CACHE2D_BUILTIN_NOISE_COUNT + customNoiseCount) * REGION_CACHE2D_POINTS_PER_NOISE;
    }

    /// 计算 Region Slot 大小 (bytes)
    /// = 16 Chunks × (11+N) × 16 floats × 4 + 256 × 2 bytes (表面高度) + 16 × 4 bytes (skipSamplingAboveY)
    inline constexpr size_t calcRegionSlotSize(uint32_t customNoiseCount)
    {
      size_t cache2dSize = CHUNKS_PER_REGION * calcChunkCache2DFloats(customNoiseCount) * sizeof(float);
      size_t surfaceHeightSize = SURFACE_HEIGHTS_PER_REGION * sizeof(int16_t);
      size_t skipSamplingYSize = SKIP_SAMPLING_Y_PER_REGION * sizeof(int32_t);
      // 对齐到 4 bytes
      return ((cache2dSize + surfaceHeightSize + skipSamplingYSize + 3) / 4) * 4;
    }

    /// 计算 skipSamplingAboveY 在 Slot 内的起始偏移 (bytes)
    inline constexpr size_t calcSkipSamplingYOffset(uint32_t customNoiseCount)
    {
      size_t cache2dSize = CHUNKS_PER_REGION * calcChunkCache2DFloats(customNoiseCount) * sizeof(float);
      size_t surfaceHeightSize = SURFACE_HEIGHTS_PER_REGION * sizeof(int16_t);
      // 对齐到 4 bytes (因为 skipSamplingAboveY 是 int32_t)
      return ((cache2dSize + surfaceHeightSize + 3) / 4) * 4;
    }

    // ============================================================================
    // Region Cache2D Pool
    // ============================================================================

    /**
     * @class GpuRegionCache2DPool
     * @brief Region-based GPU 2D 噪声缓存池
     *
     * 每个 Slot 存储 3×3 Chunk Region 的:
     * - Cache2D: 9 × (8+N) × 25 floats
     * - SurfaceHeights: 9 × 16 int16_t
     */
    class GpuRegionCache2DPool
    {
    public:
      /// 淘汰回调 (通知某 Region 的数据被淘汰)
      using EvictionCallback = std::function<void(const RegionPos &)>;

      GpuRegionCache2DPool() = default;
      ~GpuRegionCache2DPool();

      // 禁止拷贝
      GpuRegionCache2DPool(const GpuRegionCache2DPool &) = delete;
      GpuRegionCache2DPool &operator=(const GpuRegionCache2DPool &) = delete;

      // ========================================================================
      // 生命周期
      // ========================================================================

      /**
       * 初始化 Region 缓存池
       * @param capacity Region 槽位容量 (默认 512)
       * @param customNoiseCount 自定义 2D 噪声数量
       * @return 成功返回 true
       */
      bool initialize(uint32_t capacity = REGION_POOL_DEFAULT_CAPACITY,
                      uint32_t customNoiseCount = 0);

      void shutdown();
      bool isInitialized() const { return m_initialized; }

      // ========================================================================
      // 槽位管理
      // ========================================================================

      /**
       * 分配或获取 Region 槽位
       * @param regionPos Region 坐标
       * @return 槽位索引，或 REGION_INVALID_SLOT
       */
      uint32_t allocateSlot(const RegionPos &regionPos);

      /**
       * 检查 Region 是否有槽位
       */
      bool hasSlot(const RegionPos &regionPos) const;

      /**
       * 获取 Region 槽位 (不分配)
       * @return 槽位索引，或 REGION_INVALID_SLOT
       */
      uint32_t getSlot(const RegionPos &regionPos) const;

      /**
       * 从 Chunk 坐标获取 Region 槽位
       */
      uint32_t getSlotFromChunk(int32_t chunkX, int32_t chunkZ) const
      {
        return getSlot(RegionPos::fromChunk(chunkX, chunkZ));
      }

      /**
       * 更新 LRU
       */
      void touchSlot(uint32_t slot);

      // ========================================================================
      // GPU 数据访问
      // ========================================================================

#ifdef CRUST_USE_VULKAN
      VkBuffer getBuffer() const { return m_buffer; }
      VkDeviceSize getBufferSize() const;
      size_t getSlotSize() const { return m_slotSize; }
      uint32_t getCustomNoiseCount() const { return m_customNoiseCount; }

      /// 获取指定 Slot 的 CPU 映射指针
      void *getSlotMappedPtr(uint32_t slot);
#endif

      // ========================================================================
      // 统计
      // ========================================================================

      uint32_t getUsedSlots() const { return static_cast<uint32_t>(m_slotMap.size()); }
      uint32_t getCapacity() const { return m_capacity; }
      void setEvictionCallback(EvictionCallback cb) { m_evictionCallback = std::move(cb); }

      // ========================================================================
      // In-flight slot 保护 (防止 LRU 驱逐 GPU 正在读取的 slot)
      // ========================================================================

      /// Pin slot (增加引用计数,防止 LRU 驱逐)
      void pinSlot(uint32_t slot);

      /// Unpin slot (减少引用计数)
      void unpinSlot(uint32_t slot);

      /// 批量 pin
      void pinSlots(const uint32_t *slots, size_t count);

      /// 批量 unpin
      void unpinSlots(const uint32_t *slots, size_t count);

      // ========================================================================
      // 辅助：获取 Chunk 在 Slot 内的偏移
      // ========================================================================

      /// 获取 Chunk 在 Region Slot 内的 Cache2D 数据偏移 (floats)
      uint32_t getChunkCache2DOffset(int32_t localX, int32_t localZ) const
      {
        uint32_t chunkIdx = localZ * REGION_SIZE + localX;
        return chunkIdx * calcChunkCache2DFloats(m_customNoiseCount);
      }

      /// 获取 Chunk 在 Region Slot 内的表面高度偏移 (int16_t 数量)
      uint32_t getChunkSurfaceHeightOffset(int32_t localX, int32_t localZ) const
      {
        uint32_t chunkIdx = localZ * REGION_SIZE + localX;
        // 表面高度在 Cache2D 数据之后
        return CHUNKS_PER_REGION * calcChunkCache2DFloats(m_customNoiseCount) * 2 // bytes→int16
               + chunkIdx * SURFACE_HEIGHTS_PER_CHUNK;
      }

      /// 获取 skipSamplingAboveY 在 Region Slot 内的偏移 (bytes)
      size_t getSkipSamplingYOffset() const
      {
        return calcSkipSamplingYOffset(m_customNoiseCount);
      }

      /// 获取特定 Chunk 的 skipSamplingAboveY 偏移 (bytes)
      size_t getChunkSkipSamplingYOffset(int32_t localX, int32_t localZ) const
      {
        uint32_t chunkIdx = localZ * REGION_SIZE + localX;
        return calcSkipSamplingYOffset(m_customNoiseCount) + chunkIdx * sizeof(int32_t);
      }

      /// 初始化 Slot 的 skipSamplingAboveY 数据 (设为 UNCOMPUTED)
      void initSlotSkipSamplingY(uint32_t slot);

      /// 获取指定 Chunk 的 skipSamplingAboveY 值 (CPU 端)
      int32_t getChunkSkipSamplingY(uint32_t slot, int32_t localX, int32_t localZ) const;

      /// 设置指定 Chunk 的 skipSamplingAboveY 值 (CPU 端，用于调试)
      void setChunkSkipSamplingY(uint32_t slot, int32_t localX, int32_t localZ, int32_t value);

#if defined(CRUST_USE_VULKAN) && !CRUST_GPU_DEBUG_READBACK
      /**
       * @brief 刷新待初始化的 SkipSamplingY slot 列表 (Production 模式)
       *
       * 在 dispatch 前調用，將待初始化的 slot 的 SkipSamplingY 區域重置為 UNCOMPUTED。
       * 使用 vkCmdFillBuffer 進行 GPU 端初始化。
       *
       * @param cmdBuffer 當前命令緩衝區
       */
      void flushPendingSkipSamplingYInit(VkCommandBuffer cmdBuffer);

      /**
       * @brief 檢查是否有待初始化的 slot
       */
      bool hasPendingSkipSamplingYInit() const { return !m_pendingInitSlots.empty(); }
#endif

    private:
      // 槽位信息
      struct SlotInfo
      {
        RegionPos pos;
        std::list<uint32_t>::iterator lruIt;
      };

      bool m_initialized = false;
      uint32_t m_capacity = 0;
      uint32_t m_customNoiseCount = 0;
      size_t m_slotSize = 0;

      // Region 坐标 → 槽位索引
      std::unordered_map<RegionPos, uint32_t, RegionPosHash> m_slotMap;

      // 槽位信息数组
      std::vector<SlotInfo> m_slots;

      // LRU 队列
      std::list<uint32_t> m_lruQueue;

      // 空闲槽位栈
      std::vector<uint32_t> m_freeSlots;

      // Per-slot pin 引用计数 (>0 表示被 in-flight 帧使用,不可驱逐)
      std::vector<uint8_t> m_pinCount;

      // 淘汰回调
      EvictionCallback m_evictionCallback;

#ifdef CRUST_USE_VULKAN
      VkBuffer m_buffer = VK_NULL_HANDLE;
      VmaAllocation m_allocation = VK_NULL_HANDLE;
      void *m_mappedData = nullptr;

#if !CRUST_GPU_DEBUG_READBACK
      /// GPU 初始化 buffer (Production 模式使用)
      bool initializeBufferGpu(VkDeviceSize bufferSize);

      /// 待初始化 SkipSamplingY 的 slot 列表
      std::vector<uint32_t> m_pendingInitSlots;
#endif
#endif

      uint32_t evictLRU();
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_GPU_REGION_CACHE2D_POOL_H
