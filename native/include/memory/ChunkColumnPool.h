/**
 * ChunkColumnPool - ChunkColumn 对象池分配器 (Per-World)
 *
 * 基于 FixedObjectPool 模板的类型别名，提供：
 * - 16 分片锁减少竞争
 * - 32位句柄节省内存
 * - TLS Cache 实现 95%+ 无锁分配
 * - Java 安全句柄 API
 * - 跨进程共享内存支持 (所有数据使用偏移量/句柄，无指针)
 *
 * 每个 World 拥有独立的 ChunkColumnPool，通过 WorldContext.getChunkColumnPool() 获取
 *
 * ChunkColumn 内存布局 (x64, 编译时计算):
 * ┌─────────────────────────────────────────────────────────────┐
 * │ world_                :    8 bytes (World* 指针)            │
 * │ existsMask_[4]        :   32 bytes (4 × uint64_t)           │
 * │ nonEmptyMask_[4]      :   32 bytes (4 × uint64_t)           │
 * │ sectionHandles_[256]  : 1024 bytes (256 × uint32_t 句柄)    │
 * │ chunkX_, chunkZ_      :    8 bytes (2 × int)                │
 * │ sectionCount_         :    2 bytes (int16_t)                │
 * │ cachedTopY_           :    2 bytes (int16_t)                │
 * │ cachedBottomY_        :    2 bytes (int16_t)                │
 * │ flags_                :    2 bytes (uint16_t)               │
 * │ [padding]             :   40 bytes (对齐到 64B, heightmap)  │
 * ├─────────────────────────────────────────────────────────────┤
 * │ heightmapData_[1024]  : 2048 bytes (4类型 × 256 × int16_t)  │
 * │                         alignas(64), 从 offset 1152 开始    │
 * ├─────────────────────────────────────────────────────────────┤
 * │ surfaceSectionY_      :  256 bytes (alignas(16))            │
 * │ needsGenerationMask_  :   32 bytes                          │
 * │ completedMask_        :   32 bytes                          │
 * │ veResult_             :   16 bytes (LightweightVEResult)    │
 * │ [padding]             :   48 bytes (对齐到 64B)             │
 * ├─────────────────────────────────────────────────────────────┤
 * │ sectionStatus_[256]   :  256 bytes (调度器状态缓存)         │
 * │                         alignas(64), 从 offset 3584 开始    │
 * └─────────────────────────────────────────────────────────────┘
 * 总大小: 3840 bytes (64B 对齐)
 *
 * 注: FFM 偏移量见 crust_memory_layout.h，所有偏移量相对于对象起始地址
 *
 * 使用示例 (Per-World):
 *   auto& pool = world->getContext().getChunkColumnPool();
 *
 *   // 分配
 *   auto [column, handle] = pool.allocateWithHandle();
 *   new (column) ChunkColumn(world, cx, cz);
 *
 *   // 通过句柄访问
 *   ChunkColumn* ptr = pool.handleToTyped(handle);
 *
 *   // 释放
 *   column->~ChunkColumn();
 *   pool.deallocateHandle(handle);
 */

#ifndef CRUST_CHUNK_COLUMN_POOL_H
#define CRUST_CHUNK_COLUMN_POOL_H

#include "memory/FixedObjectPool.h"

namespace crust
{

  // 前向声明
  class ChunkColumn;

  // ============================================================================
  // ChunkColumn 大小计算 (编译时常量)
  // ============================================================================

  /**
   * ChunkColumn 编译时大小计算
   *
   * 注意: 这些值必须与 ChunkColumn.h 中的定义一致
   * 使用 static_assert 在编译时验证
   */
  namespace ChunkColumnLayout
  {
    // 常量定义 (对应 ChunkColumn.h)
    constexpr size_t BITMASK_LONGS = 4;        // SECTION_COUNT / 64
    constexpr size_t SECTION_COUNT = 256;      // 总 Section 数
    constexpr size_t HEIGHTMAP_TYPE_COUNT = 4; // HeightmapType::COUNT

    // 成员大小
    constexpr size_t WORLD_PTR_SIZE = sizeof(void *);                               // 8 (x64)
    constexpr size_t EXIST_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);            // 32
    constexpr size_t NONEMPTY_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);         // 32
    constexpr size_t SECTION_HANDLES_SIZE = SECTION_COUNT * sizeof(uint32_t);       // 1024 (内联数组替代指针)
    constexpr size_t COORDS_SIZE = 2 * sizeof(int);                                 // 8
    constexpr size_t STATS_SIZE = 3 * sizeof(int16_t) + sizeof(uint16_t);           // 8
    constexpr size_t HEIGHTMAP_SIZE = HEIGHTMAP_TYPE_COUNT * 256 * sizeof(int16_t); // 2048

    // Phase A 生成元数据 (Section 粒度地形生成系统)
    constexpr size_t SURFACE_SECTION_Y_SIZE = 16 * 16 * sizeof(int8_t);             // 256
    constexpr size_t NEEDS_GENERATION_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t); // 32
    constexpr size_t COMPLETED_MASK_SIZE = BITMASK_LONGS * sizeof(uint64_t);        // 32
    constexpr size_t VE_RESULT_SIZE = 16;                                           // 16 (LightweightVEResult)
    constexpr size_t CACHE2D_GRID_SIZE = 704;                                       // 704 (Cache2DGrid: 11 noises × 16 points × 4 bytes, alignas(16))
    constexpr size_t GPU_CACHE_SLOT_SIZE = 4;                                       // 4 (int32_t)
    // PHASE_A 布局: surfaceY(256) + needsGen(32) + completed(32) + veResult(16) + cache2d(704) + gpuSlot(4) + padding(28) = 1072
    // padding 是为了让 sectionStatus_ 对齐到 64 字节
    constexpr size_t PHASE_A_TOTAL_SIZE = SURFACE_SECTION_Y_SIZE + NEEDS_GENERATION_MASK_SIZE +
                                          COMPLETED_MASK_SIZE + VE_RESULT_SIZE +
                                          CACHE2D_GRID_SIZE + GPU_CACHE_SLOT_SIZE + 28; // 256 + 32 + 32 + 16 + 704 + 4 + 28 = 1072

    // Section 状态缓存 (调度器专用)
    constexpr size_t SECTION_STATUS_SIZE = 256 * sizeof(uint8_t); // 256

    // 对齐边界
    constexpr size_t ALIGNMENT = 64;

    // GPU 延遲釋放機制 (9 bytes raw → 佔用一整條 cache line 因為 struct alignas(64))
    constexpr size_t GPU_DEFERRED_TOTAL_SIZE = ALIGNMENT; // 4 + 4 + 1 + 55 padding = 64

    // 头部大小 (对齐前): world_ + bitmasks + sectionHandles + coords + stats
    constexpr size_t HEADER_SIZE_RAW = WORLD_PTR_SIZE + EXIST_MASK_SIZE + NONEMPTY_MASK_SIZE +
                                       SECTION_HANDLES_SIZE +
                                       COORDS_SIZE + STATS_SIZE; // 8 + 32 + 32 + 1024 + 8 + 8 = 1112

    // 头部对齐到 64B (heightmapData_ 需要 alignas(64))
    constexpr size_t HEADER_SIZE_ALIGNED = ((HEADER_SIZE_RAW + ALIGNMENT - 1) / ALIGNMENT) * ALIGNMENT; // 1152

    // 总大小 (包含 Phase A 元数据 + Section 状态缓存 + GPU 延遲釋放)
    constexpr size_t TOTAL_SIZE = HEADER_SIZE_ALIGNED + HEIGHTMAP_SIZE + PHASE_A_TOTAL_SIZE + SECTION_STATUS_SIZE + GPU_DEFERRED_TOTAL_SIZE;

    // 最终槽大小 (64B 对齐)
    constexpr size_t SLOT_SIZE = ((TOTAL_SIZE + ALIGNMENT - 1) / ALIGNMENT) * ALIGNMENT;
  }

  // ============================================================================
  // ChunkColumnPool 类型定义
  // ============================================================================

  /**
   * ChunkColumn 对象池内部实现类型
   *
   * 模板参数:
   * - T = ChunkColumn (前向声明)
   * - SlotSize = 编译时计算 (ChunkColumnLayout::SLOT_SIZE)
   * - ArenaSize = 8MB (~1619 slots per arena)
   * - TLSCacheSize = 64 (每线程缓存 64 个句柄)
   * - AutoConstruct = false (ChunkColumn 有自定义构造函数)
   * - EnableGeneration = true (启用 generation 验证，用于检测 slot 是否过期)
   */
  using ChunkColumnPoolImpl = FixedObjectPool<
      ChunkColumn,
      ChunkColumnLayout::SLOT_SIZE, // 5056 bytes per slot
      8 * 1024 * 1024,              // 8MB arena
      64,                           // TLS cache size
      false,                        // 不自动构造
      true                          // 启用 generation 验证
      >;

  // 前向声明
  namespace memory
  {
    class SharedMemoryArena;
  }

  /**
   * ChunkColumnPool - ChunkColumn 对象池
   *
   * ChunkColumnPool - ChunkColumn 对象池
   *
   * Per-World 模式: 每个 World 拥有独立的 ChunkColumnPool
   * 通过 WorldContext.getChunkColumnPool() 获取
   */
  class ChunkColumnPool
  {
  public:
    // ========================================================================
    // 常量
    // ========================================================================

    static constexpr size_t SLOT_SIZE = ChunkColumnLayout::SLOT_SIZE;
    static constexpr size_t ARENA_SIZE = 8 * 1024 * 1024; // 8MB
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;

    // ========================================================================
    // 构造函数 (Per-World 实例模式)
    // ========================================================================

    /**
     * 创建 Per-World ChunkColumnPool 实例
     * @param sharedMemory 可选的共享内存 Arena (nullptr 使用 mimalloc)
     * @param arenaSize 每个 Arena 的大小 (字节)
     */
    explicit ChunkColumnPool(memory::SharedMemoryArena *sharedMemory = nullptr,
                             size_t arenaSize = ARENA_SIZE);

    /**
     * 析构函数
     */
    ~ChunkColumnPool();

    // 禁止拷贝
    ChunkColumnPool(const ChunkColumnPool &) = delete;
    ChunkColumnPool &operator=(const ChunkColumnPool &) = delete;

    // ========================================================================
    // Handle-First API (委托到内部池)
    // ========================================================================

    std::pair<ChunkColumn *, uint32_t> allocateWithHandle()
    {
      return pool_.allocateWithHandle();
    }

    void deallocateHandle(uint32_t handle)
    {
      pool_.deallocateHandle(handle);
    }

    ChunkColumn *handleToTyped(uint32_t handle)
    {
      return pool_.handleToTyped(handle);
    }

    const ChunkColumn *handleToTyped(uint32_t handle) const
    {
      return const_cast<ChunkColumnPool *>(this)->pool_.handleToTyped(handle);
    }

    uint32_t ptrToHandle(const ChunkColumn *ptr)
    {
      return pool_.ptrToHandle(const_cast<void *>(static_cast<const void *>(ptr)));
    }

    void *allocate()
    {
      return pool_.allocate();
    }

    void deallocate(void *ptr)
    {
      pool_.deallocate(ptr);
    }

    // ========================================================================
    // 池管理
    // ========================================================================

    void setSharedMemory(memory::SharedMemoryArena *arena)
    {
      pool_.setSharedMemory(arena, memory::SharedPoolId::CHUNK_COLUMN_POOL);
    }

    void initialize()
    {
      pool_.initialize();
    }

    void cleanup()
    {
      pool_.cleanup();
    }

    size_t getAllocatedCount() const
    {
      return pool_.getAllocatedCount();
    }

    auto getStats() const
    {
      return pool_.getStats();
    }

  private:
    ChunkColumnPoolImpl pool_;
    memory::SharedMemoryArena *sharedMemory_;
    size_t arenaSize_;
  };

} // namespace crust

#endif // CRUST_CHUNK_COLUMN_POOL_H
