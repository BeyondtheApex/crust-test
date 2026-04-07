/**
 * ChunkColumn - 区块柱管理器
 *
 * 管理一个 16x16 方块柱下的所有 Section (最多 256 个)
 * Y 范围: -128 ~ +127 Section = -2048 ~ +2047 方块
 *
 * 与原版 Minecraft 的对应关系：
 * - 原版 DimensionType: MIN_Y = -2032, MAX_Y = 2031 (block coordinates)
 * - 原版 Section Y 范围: -127 ~ +126
 * - 我们使用略大的范围 (-128 ~ +127) 便于计算，实际由 DimensionType 限制
 *
 * 核心设计：
 * 1. 两级分页数组 (Multi-level Paged Array)
 *    - L1 Directory: 4 个指针 (每个覆盖 64 Section = 1024 方块高度)
 *    - L2 Page: 64 个指针 (按需分配)
 * 2. 双 Bitmask 系统
 *    - existsMask: 标记 Section 是否存在
 *    - nonEmptyMask: 标记 Section 是否有非空气方块
 * 3. SIMD 加速高度图查询
 *    - 使用 BSR/CLZ 指令在纳秒级时间内定位最高方块
 *
 * 内存占用：
 * - 空柱: ~100 字节 (Bitmasks + L1 Directory)
 * - 10 个 Section: ~100 + 512 = 612 字节 (1 page allocated)
 */

#ifndef CRUST_CHUNK_COLUMN_H
#define CRUST_CHUNK_COLUMN_H

#include "crust_core.h"
#include "memory/SectionPool.h"
#include "section/Section.h"          // For GenerationStatus
#include "gpu/VerticalExistenceMap.h" // For LightweightVEResult
#include <cstdint>
#include <cstring>
#include <array>
#include <atomic>

// Windows/MSVC intrinsics
#ifdef _MSC_VER
#include <intrin.h>
#pragma intrinsic(_BitScanReverse64)
#endif

namespace crust
{

  // 前向声明
  class Section;
  class World;

  /**
   * 高度图类型 (对应原版 Minecraft Heightmap.Types)
   */
  enum class HeightmapType : uint8_t
  {
    WORLD_SURFACE = 0,             // 世界表面 (所有非空气方块) - NOT_AIR
    MOTION_BLOCKING = 1,           // 阻挡移动 (实心方块 + 流体) - blocksMotion() || !fluidState.isEmpty()
    OCEAN_FLOOR = 2,               // 海底 (实心方块) - blocksMotion()
    MOTION_BLOCKING_NO_LEAVES = 3, // 阻挡移动且非树叶 - (blocksMotion() || !fluidState.isEmpty()) && !isLeaf
    COUNT = 4                      // 类型总数
  };

  /**
   * 获取高度图类型名称 (用于调试)
   */
  inline const char *getHeightmapTypeName(HeightmapType type)
  {
    switch (type)
    {
    case HeightmapType::WORLD_SURFACE:
      return "WORLD_SURFACE";
    case HeightmapType::MOTION_BLOCKING:
      return "MOTION_BLOCKING";
    case HeightmapType::OCEAN_FLOOR:
      return "OCEAN_FLOOR";
    default:
      return "UNKNOWN";
    }
  }

  /**
   * ChunkColumn - 区块柱管理器
   *
   * 内存对齐: 整个对象64字节对齐，确保Bitmask和高度图数组都在缓存行边界上
   */
  class alignas(64) ChunkColumn
  {
  public:
    // ========================================================================
    // 常量定义 (与原版 Minecraft 一致)
    // ========================================================================

    // 原版 Minecraft Y 范围计算:
    // PACKED_Y_LENGTH = 12 bits
    // Y_SIZE = (1 << 12) - 32 = 4064
    // MAX_Y = 4064/2 - 1 = 2031 (block)
    // MIN_Y = 2031 - 4064 + 1 = -2032 (block)
    // 转换为 Section: MIN_SECTION = -127, MAX_SECTION = 126
    // 我们使用 -128 ~ +127 便于 256 对齐

    static constexpr int MIN_SECTION_Y = -128; // 最小 Section Y
    static constexpr int MAX_SECTION_Y = 127;  // 最大 Section Y
    static constexpr int SECTION_COUNT = 256;  // 总 Section 数
    static constexpr int SECTION_SIZE = 16;    // Section 边长

    // 世界方块 Y 坐标范围
    static constexpr int MIN_WORLD_Y = MIN_SECTION_Y * SECTION_SIZE;      // -2048
    static constexpr int MAX_WORLD_Y = MAX_SECTION_Y * SECTION_SIZE + 15; // 2047
    static constexpr int Y_OFFSET = 128;                                  // 将 [-128, 127] 映射到 [0, 255]

    // Bitmask 参数
    static constexpr int BITMASK_LONGS = SECTION_COUNT / 64; // 4 uint64_t

    // ========================================================================
    // 构造与析构
    // ========================================================================

    /**
     * 构造 ChunkColumn
     * @param world 所属的 World (用于获取 SectionPool 等资源)
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     */
    ChunkColumn(World *world, int chunkX, int chunkZ);

    /**
     * 析构 - 释放分配的页
     * 注意：Section* 本身由 World 或 Pool 管理，这里不负责释放
     */
    ~ChunkColumn();

    // 禁止拷贝
    ChunkColumn(const ChunkColumn &) = delete;
    ChunkColumn &operator=(const ChunkColumn &) = delete;

    // 注意：ChunkColumn 由 World::getOrCreateColumn 通过 Per-World 池分配
    // 使用 pool.allocateWithHandle() + placement new 构造
    // 不再需要 operator new/delete 重载

    // ========================================================================
    // 所属 World
    // ========================================================================

    /**
     * 获取所属 World
     * @return World 指针
     */
    World *getWorld() const { return world_; }

    // ========================================================================
    // 坐标信息
    // ========================================================================

    int getChunkX() const { return chunkX_; }
    int getChunkZ() const { return chunkZ_; }

    // ========================================================================
    // Section 访问
    // ========================================================================

    /**
     * 获取 Section (O(1) 访问)
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return Section 指针，不存在返回 nullptr
     */
    Section *getSection(int sectionY) const;

    /**
     * 获取或创建 Section
     *
     * 如果 Section 不存在，通过 World 分配新的 Section。
     *
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return Section 指针
     */
    Section *getOrCreateSection(int sectionY);

    /**
     * 通过句柄设置 Section
     * @param sectionY Section Y 坐标
     * @param section Section 指针
     * @param handle 对应的 32 位句柄 (从池分配时获得)
     *
     * 调用方应该使用池的 allocateWithHandle() 获取 section 和 handle，
     * 然后调用此方法设置到 Column 中。
     */
    void setSectionByHandle(int sectionY, Section *section, uint32_t handle);

    /**
     * 移除 Section
     * @param sectionY Section Y 坐标
     */
    void removeSection(int sectionY);

    /**
     * 检查 Section 是否存在
     * @param sectionY Section Y 坐标
     * @return true = 存在，false = 不存在
     */
    bool hasSection(int sectionY) const;

    // ========================================================================
    // 方块访问便捷方法 (自动使用 World 的 SectionDataPool)
    // ========================================================================

    /**
     * 获取方块状态 ID
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param x 局部 X 坐标 [0, 15]
     * @param y 局部 Y 坐标 [0, 15]
     * @param z 局部 Z 坐标 [0, 15]
     * @return 方块状态 ID，Section 不存在返回 0
     */
    uint16_t getBlock(int sectionY, int x, int y, int z) const;

    /**
     * 设置方块状态 ID
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param x 局部 X 坐标 [0, 15]
     * @param y 局部 Y 坐标 [0, 15]
     * @param z 局部 Z 坐标 [0, 15]
     * @param blockId 方块状态 ID
     * @return true = 成功，false = Section 不存在
     */
    bool setBlock(int sectionY, int x, int y, int z, uint16_t blockId);

    /**
     * 用指定 ID 填充指定 Section
     * @param sectionY Section Y 坐标
     * @param blockId 方块状态 ID
     * @return true = 成功，false = Section 不存在
     */
    bool fillSection(int sectionY, uint16_t blockId);

    /**
     * 获取 Section 的 SectionData 指针
     * @param sectionY Section Y 坐标
     * @return SectionData 指针，Section 不存在或未膨胀返回 nullptr
     */
    SectionData *getSectionData(int sectionY);
    const SectionData *getSectionData(int sectionY) const;

    /**
     * 确保 Section 已膨胀并返回 SectionData 指针
     * @param sectionY Section Y 坐标
     * @return SectionData 指针，Section 不存在返回 nullptr
     */
    SectionData *ensureSectionInflated(int sectionY);

    /**
     * 重新计算 Section 的 LOD
     * @param sectionY Section Y 坐标
     * @return true = 成功，false = Section 不存在
     */
    bool recomputeSectionLOD(int sectionY);

    // ========================================================================
    // 非空状态管理
    // ========================================================================

    /**
     * 更新 Section 非空状态
     * 当 Section 内容变化时调用，更新 nonEmptyMask 和缓存
     *
     * @param sectionY Section Y 坐标
     * @param isNonEmpty 是否包含非空气方块
     */
    void updateNonEmptyStatus(int sectionY, bool isNonEmpty);

    /**
     * 检查 Section 是否有非空气方块 (O(1) 查询)
     * @param sectionY Section Y 坐标
     * @return true = 有方块，false = 全空气
     */
    bool isSectionNonEmpty(int sectionY) const;

    // ========================================================================
    // VE 预计算数据管理 (GPU Section 生成系统)
    // ========================================================================

    /**
     * 检查 VE 数据是否已计算
     */
    bool isVEComputed() const { return veResult_.isValid(); }

    /**
     * 标记 VE 数据已计算 (通过设置 valid 标志)
     */
    void markVEComputed() { veResult_.setValid(true); }

    /**
     * 获取轻量化 VE 结果 (只读)
     * @return LightweightVEResult 引用
     */
    const gpu::LightweightVEResult &getVEResult() const { return veResult_; }

    /**
     * 获取轻量化 VE 结果 (可写)
     * @return LightweightVEResult 引用
     */
    gpu::LightweightVEResult &getVEResult() { return veResult_; }

    /**
     * 设置 VE 结果 (自动标记为有效)
     * @param result VE 计算结果
     */
    void setVEResult(const gpu::LightweightVEResult &result)
    {
      veResult_ = result;
      veResult_.setValid(true);
    }

    /**
     * 获取 VE 预计算的表面 Y 坐标 (方块级)
     * @return 表面 Y 坐标，未计算返回 0
     */
    int16_t getVESurfaceY() const
    {
      return veResult_.isValid() ? veResult_.surfaceY : 0;
    }

    /**
     * 获取 VE 预计算的 erosion 值（Chunk 中心点）
     * @return erosion 值
     */
    float getVEErosion() const
    {
      // 从 cache2dGrid_ 读取 (1,1) 对应 block (4,4) 的 EROSION 噪声
      // 4×4 网格中这是最接近中心的点
      return cache2dGrid_.get(gpu::Cache2DGrid::EROSION, 1, 1);
    }

    /**
     * 获取 VE 预计算的 depth 值（Chunk 中心点）
     *
     * 注意: depth 是 3D 函数 (包含 yClampedGradient)，无法在 2D VE 阶段正确计算。
     * 此函数保留以保持 API 兼容性，但始终返回 0.0f。
     * Deep Dark 检测应依赖 isDeepDarkRegion() 或在 Section 生成时进行。
     *
     * @return 始终返回 0.0f (已弃用)
     */
    float getVEDepth() const
    {
      // depth 是 3D 函数，无法在 2D VE 阶段缓存
      return 0.0f;
    }

    /**
     * 检查是否为 Deep Dark 区域 (VE 预计算)
     * @return true = Deep Dark 区域
     */
    bool isDeepDarkRegion() const
    {
      return veResult_.isValid() && veResult_.isDeepDark();
    }

    // ========================================================================
    // 2D 噪声缓存 (Cache2DGrid) 管理
    // ========================================================================

    /**
     * 获取 2D 噪声缓存 (只读)
     */
    const gpu::Cache2DGrid &getCache2DGrid() const { return cache2dGrid_; }

    /**
     * 获取 2D 噪声缓存 (可写)
     */
    gpu::Cache2DGrid &getCache2DGrid() { return cache2dGrid_; }

    /**
     * 设置 2D 噪声缓存
     */
    void setCache2DGrid(const gpu::Cache2DGrid &grid) { cache2dGrid_ = grid; }

    /**
     * 获取 GPU 缓存槽位
     * @return 槽位索引,或 -1 表示未分配
     */
    int32_t getGpuCacheSlot() const { return gpuCacheSlot_; }

    /**
     * 设置 GPU 缓存槽位
     */
    void setGpuCacheSlot(int32_t slot) { gpuCacheSlot_ = slot; }

    /**
     * 检查是否有 GPU 缓存
     */
    bool hasGpuCache() const { return gpuCacheSlot_ >= 0; }

    /**
     * 使 GPU 缓存失效 (被 LRU 淘汰时调用)
     */
    void invalidateGpuCache() { gpuCacheSlot_ = -1; }

    // ========================================================================
    // Section 生成状态管理 (Section 粒度地形生成系统)
    // ========================================================================

    /**
     * 获取指定 Section 的生成状态
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return 生成状态，Section 不存在返回 EMPTY
     */
    GenerationStatus getSectionGenerationStatus(int sectionY) const;

    /**
     * 设置指定 Section 的生成状态
     * @param sectionY Section Y 坐标
     * @param status 新的生成状态
     * @return true = 成功，false = Section 不存在
     */
    bool setSectionGenerationStatus(int sectionY, GenerationStatus status);

    /**
     * 检查 Section 是否已达到指定状态
     * @param sectionY Section Y 坐标
     * @param status 目标状态
     * @return true = 已达到或超过，false = 未达到或 Section 不存在
     */
    bool hasSectionReachedStatus(int sectionY, GenerationStatus status) const;

    /**
     * 检查 Y 范围内所有 Section 是否已达到指定状态
     * @param minSectionY 最小 Section Y (包含)
     * @param maxSectionY 最大 Section Y (包含)
     * @param status 目标状态
     * @return true = 范围内所有存在的 Section 都达到了该状态
     */
    bool haveAllSectionsReachedStatus(int minSectionY, int maxSectionY, GenerationStatus status) const;

    /**
     * 获取此 ChunkColumn 的最低生成状态
     * @return 所有存在 Section 中的最低状态，无 Section 返回 FULL
     */
    GenerationStatus getMinGenerationStatus() const;

    /**
     * 计算达到指定状态的 Section 数量
     * @param status 目标状态
     * @return 达到或超过该状态的 Section 数量
     */
    int countSectionsReachedStatus(GenerationStatus status) const;

    /**
     * 获取 Section 状态缓存数组指针 (调度器专用，零 JNI 开销)
     *
     * Java 调度器可通过 FFM 直接读取此连续数组，避免指针追逐。
     * 每个字节对应一个 Section 的 GenerationStatus (索引 = sectionY + 128)
     *
     * @return 指向 sectionStatus_[256] 的指针
     */
    const uint8_t *getSectionStatusArray() const { return sectionStatus_; }
    uint8_t *getSectionStatusArray() { return sectionStatus_; }

    /**
     * 直接读取缓存的 Section 状态 (快速路径)
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return 生成状态值
     */
    GenerationStatus getCachedSectionStatus(int sectionY) const
    {
      return static_cast<GenerationStatus>(sectionStatus_[toIndex(sectionY)]);
    }

    /**
     * 更新缓存的 Section 状态
     * 当 Section 的 generation_status 改变时调用此方法同步缓存
     * @param sectionY Section Y 坐标
     * @param status 新状态
     */
    void updateCachedSectionStatus(int sectionY, GenerationStatus status)
    {
      sectionStatus_[toIndex(sectionY)] = static_cast<uint8_t>(status);
    }

    // ========================================================================
    // Phase A 元数据管理 (Section 粒度地形生成系统)
    // ========================================================================

    /**
     * 检查 Phase A 元数据是否已计算
     * (Phase A 通过 VE 阶段完成，使用 veResult_ 判断)
     */
    bool isPhaseAComputed() const { return veResult_.isValid(); }

    /**
     * 设置表面 Section Y (Phase A 预计算)
     * @param localX 局部 X [0-15]
     * @param localZ 局部 Z [0-15]
     * @param sectionY 表面所在的 Section Y [-128, 127]
     */
    void setSurfaceSectionY(int localX, int localZ, int8_t sectionY);

    /**
     * 获取表面 Section Y
     * @param localX 局部 X [0-15]
     * @param localZ 局部 Z [0-15]
     * @return 表面所在的 Section Y
     */
    int8_t getSurfaceSectionY(int localX, int localZ) const;

    /**
     * 获取表面 Section Y 数组指针 (用于批量操作)
     */
    const int8_t *getSurfaceSectionYArray() const { return &surfaceSectionY_[0][0]; }
    int8_t *getSurfaceSectionYArray() { return &surfaceSectionY_[0][0]; }

    /**
     * 设置 Section 是否需要生成
     * @param sectionY Section Y 坐标
     * @param needsGeneration 是否需要生成
     */
    void setNeedsGeneration(int sectionY, bool needsGeneration);

    /**
     * 检查 Section 是否需要生成
     * @param sectionY Section Y 坐标
     * @return true = 需要生成（在表面附近）
     */
    bool needsGeneration(int sectionY) const;

    /**
     * 获取 needsGenerationMask 数组指针 (用于 SIMD 操作)
     */
    const uint64_t *getNeedsGenerationMask() const { return needsGenerationMask_; }

    /**
     * 标记 Section 生成完成 (达到 FULL 状态)
     * @param sectionY Section Y 坐标
     */
    void markSectionCompleted(int sectionY);

    /**
     * 检查 Section 是否已完成生成
     * @param sectionY Section Y 坐标
     */
    bool isSectionCompleted(int sectionY) const;

    /**
     * 检查整列是否所有需要生成的 Section 都已完成
     */
    bool isColumnFullyGenerated() const;

    /**
     * 标记 Phase A 元数据计算完成
     * @param minSurfaceY 最低表面 Section Y (用于快速访问)
     * @param maxSurfaceY 最高表面 Section Y
     */
    void setPhaseAComputed(int8_t minSurfaceY, int8_t maxSurfaceY);

    /**
     * 重置所有生成状态 (用于重新生成)
     */
    void resetGenerationState();

    // ========================================================================
    // 高度图系统 (Heightmap System) - 完全重写版
    // ========================================================================

    /**
     * 获取最高非空 Section Y (SIMD 加速)
     * 使用缓存机制，第一次调用后 O(1) 返回
     *
     * @return 最高非空 Section Y，全空返回 MIN_SECTION_Y - 1
     */
    int getHighestNonEmptySectionY();

    /**
     * 获取最低非空 Section Y
     * @return 最低非空 Section Y，全空返回 MAX_SECTION_Y + 1
     */
    int getLowestNonEmptySectionY();

    /**
     * 获取指定列的高度 (O(1) 缓存读取)
     * @param localX 局部 X 坐标 [0-15]
     * @param localZ 局部 Z 坐标 [0-15]
     * @param type 高度图类型 (默认WORLD_SURFACE)
     * @return 第一个不透明方块上方的 Y 坐标 (世界坐标)
     */
    int16_t getHeight(int localX, int localZ, HeightmapType type = HeightmapType::WORLD_SURFACE) const
    {
      const int16_t *heightmap = getHeightmapArray(type);
      return heightmap[(localZ << 4) | localX];
    }

    /**
     * 获取指定类型的高度图数组指针 (固定内存布局)
     */
    inline const int16_t *getHeightmapArray(HeightmapType type) const
    {
      return &heightmapData_[static_cast<int>(type) * 256];
    }

    /**
     * 获取指定类型的高度图数组指针 (可修改，固定内存布局)
     */
    inline int16_t *getHeightmapArray(HeightmapType type)
    {
      return &heightmapData_[static_cast<int>(type) * 256];
    }

    /**
     * 获取高度图数据起始指针 (用于IO序列化)
     */
    inline const int16_t *getHeightmapDataPtr() const
    {
      return heightmapData_;
    }

    inline int16_t *getHeightmapDataPtr()
    {
      return heightmapData_;
    }

    /**
     * 高度图数据总大小 (字节)
     */
    static constexpr size_t HEIGHTMAP_DATA_SIZE = static_cast<int>(HeightmapType::COUNT) * 256 * sizeof(int16_t); // 2048 bytes

    /**
     * 增量更新高度图 (跳跃式扫描算法)
     * 当 setBlock 发生时调用
     *
     * @param localX 局部 X 坐标 [0-15]
     * @param localZ 局部 Z 坐标 [0-15]
     * @param worldY 方块世界 Y 坐标
     * @param blockId 方块ID (0=空气)
     */
    void updateHeight(int localX, int localZ, int worldY, uint16_t blockId);

    /**
     * 重新计算整个高度图 (用于初始化)
     * 遍历所有列，使用跳跃式扫描找到每列的最高不透明方块
     */
    void recalculateHeightmap();

    // ========================================================================
    // 统计
    // ========================================================================

    /**
     * 获取加载的 Section 数量
     */
    int getSectionCount() const { return sectionCount_; }

    /**
     * 获取非空 Section 数量
     */
    int getNonEmptySectionCount() const;

    /**
     * 标记高度缓存为脏
     * 当有 Section 被移除时需要调用
     */
    void invalidateHeightCache();

    // ========================================================================
    // GPU 延遲釋放機制 (防止 use-after-free)
    // ========================================================================
    //
    // 當 GPU 流水線正在處理某個 ChunkColumn 時，即使 Java 側卸載了
    // 對應的 chunk，該 column 的內存也不會被歸還到池中。
    //
    // 時序：
    //   Java writeRequest() → gpuAcquire()
    //   PrepThread → GPU → ReadbackThread → gpuRelease()
    //   如果期間 unloadChunk() 被呼叫 → markDeferredRelease()
    //   gpuRelease() 返回 true → 呼叫者負責釋放
    //

    /**
     * 標記此 column 有一個新的 GPU 請求進入飛行狀態。
     * 必須在寫入 ring buffer 之前呼叫 (Java 側通過 C API)。
     */
    void gpuAcquire() { gpuInflightCount_.fetch_add(1, std::memory_order_acq_rel); }

    /**
     * GPU 請求完成，減少引用計數。
     * @return true = 這是最後一個 GPU 引用且已標記延遲釋放，呼叫者應釋放此 column
     */
    bool gpuRelease();

    /**
     * 是否有 GPU 請求正在飛行中
     */
    bool isGpuInFlight() const { return gpuInflightCount_.load(std::memory_order_acquire) > 0; }

    /**
     * 標記此 column 為延遲釋放（unloadChunk 時 GPU 仍在使用）。
     * @return true = 此時沒有 GPU 引用，可以立即釋放
     */
    bool markDeferredRelease();

    /**
     * 設置此 column 在池中的句柄 (創建時呼叫一次)
     */
    void setPoolHandle(uint32_t h) { poolHandle_ = h; }

    /**
     * 獲取此 column 在池中的句柄 (延遲釋放時需要)
     */
    uint32_t getPoolHandle() const { return poolHandle_; }

    // ========================================================================
    // Section 网络编解码
    // ========================================================================

    /**
     * 将指定 Section 编码为网络格式
     *
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param outputBuffer 输出缓冲区
     * @param bufferSize 缓冲区大小（建议 16KB）
     * @return 写入的字节数，失败返回 -1
     */
    int32_t encodeSection(int sectionY, uint8_t *outputBuffer, int32_t bufferSize);

    /**
     * 从网络格式解码到指定 Section
     *
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param inputBuffer 输入缓冲区
     * @param bufferSize 缓冲区大小
     * @return 读取的字节数，失败返回 -1
     */
    int32_t decodeSection(int sectionY, const uint8_t *inputBuffer, int32_t bufferSize);

    /**
     * 计算 Section 编码后的大小
     *
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return 编码后的字节数，失败返回 -1
     */
    int32_t calculateSectionEncodedSize(int sectionY);

  private:
    // ========================================================================
    // 数据成员 (~572 字节固定开销，不含 Section 句柄和高度图)
    // ========================================================================

    // 0. 所属 World (用于获取 SectionPool 等资源)
    World *world_;

    // 1. 存在性 Bitmask (32 字节)
    //    每 bit 表示对应 Section 是否存在
    uint64_t existsMask_[BITMASK_LONGS];

    // 2. 非空 Bitmask (32 字节)
    //    每 bit 表示对应 Section 是否有非空气方块
    uint64_t nonEmptyMask_[BITMASK_LONGS];

    // 3. Section 句柄数组 (1024 字节 = 256 × 4 字节)
    //    内联数组替代原来的两级分页，支持跨进程共享内存访问
    //    sectionHandles_[idx] = Section 句柄 (32位)
    //    idx = sectionY + 128 (将 [-128, 127] 映射到 [0, 255])
    //    句柄通过 SectionPool::handleToSection() 转换为指针
    uint32_t sectionHandles_[SECTION_COUNT];

    // 4. 坐标
    int chunkX_;
    int chunkZ_;

    // 5. 统计与缓存
    int16_t sectionCount_;  // 当前加载的 Section 数量
    int16_t cachedTopY_;    // 缓存的最高非空 Section Y
    int16_t cachedBottomY_; // 缓存的最低非空 Section Y
    uint16_t flags_;        // 标志位

    // 6. 高度图数组 (4种类型) - 固定内存布局
    //    内存: 256 * 2 * 4 = 2048 bytes (每种512字节)
    //    格式: int16_t 直接存储 Y 坐标 (不使用位压缩，追求访问速度)
    //    存储格式: 第一个不透明方块 **上方** 的 Y 坐标
    //    范围: -16384 到 16383 (int16_t 足够)
    //
    //    索引: heightmapData_[type * 256 + (localZ * 16 + localX)]
    //    - type 0: WORLD_SURFACE  (任何非空气方块)
    //    - type 1: MOTION_BLOCKING (实心方块+流体)
    //    - type 2: OCEAN_FLOOR     (仅实心方块)
    //    - type 3: MOTION_BLOCKING_NO_LEAVES (阻挡移动且非树叶)
    alignas(64) int16_t heightmapData_[static_cast<int>(HeightmapType::COUNT) * 256]; // 2048 bytes, 固定布局

    // ========================================================================
    // 7. Section 粒度地形生成元数据 (Phase A)
    // ========================================================================

    // 7.1 表面 Section Y 坐标 (预计算，用于 SURFACE 阶段跳过优化)
    //     surfaceSectionY_[localZ][localX] = 该列表面所在的 Section Y
    //     使用 int8_t 足够 (-128 ~ +127 Section Y)
    alignas(16) int8_t surfaceSectionY_[16][16]; // 256 bytes

    // 7.2 需要生成的 Section Bitmask
    //     每 bit = 1 表示该 Section 需要生成（位于表面附近）
    //     用于快速跳过高空/深层 Section
    uint64_t needsGenerationMask_[BITMASK_LONGS]; // 32 bytes

    // 7.3 已完成 FULL 状态的 Section Bitmask
    //     用于快速检查整列是否生成完毕
    uint64_t completedMask_[BITMASK_LONGS]; // 32 bytes

    // 7.4 轻量化 VE 结果 (8 bytes)
    //     存储 GPU VE 阶段预计算的 2D 信息
    //     包含: surfaceY, surfaceSectionY, flags, cache2dSlot
    //     使用 veResult_.isValid() 判断是否已计算
    gpu::LightweightVEResult veResult_; // 8 bytes

    // 7.5 2D 噪声采样网格缓存 (704 bytes)
    //     存储 VE 阶段预计算的 11 个 2D 噪声的 4×4 采样网格
    //     包含 7 种标准噪声 + 4 种 Large Biomes 噪声
    //     同一列的所有 Section 共享此缓存
    //     用于 GPU Section 生成时避免重复计算 2D 噪声
    gpu::Cache2DGrid cache2dGrid_; // 704 bytes (alignas(16))

    // 7.6 GPU 缓存槽位 (-1 表示未分配)
    //     当 Section 生成时,如果 gpuCacheSlot_ != -1,直接使用
    //     否则需要上传 cache2dGrid_ 到 GPU
    int32_t gpuCacheSlot_ = -1; // 4 bytes

    // ========================================================================
    // 8. Section 生成状态缓存 (调度器专用)
    // ========================================================================
    //
    // 这是每个 Section 的 GenerationStatus 的"投影"，存储在 ChunkColumn 中
    // 用于 Java 调度器高效扫描：连续内存访问 vs 指针追逐
    //
    // 写入时机：C++ 生成器完成一个阶段时同步更新
    // 读取方：Java 调度器通过 FFM 直接读取
    //
    // 性能对比：
    // - 连续数组: L1 cache hit, CPU prefetcher 友好
    // - 指针追逐: 随机内存访问, cache miss 高
    alignas(64) uint8_t sectionStatus_[SECTION_COUNT]; // 256 bytes

    // ========================================================================
    // 9. GPU 延遲釋放機制
    // ========================================================================
    //
    // gpuInflightCount_: GPU 流水線中引用此 column 的請求數量
    // poolHandle_:       此 column 在 ChunkColumnPool 中的句柄 (延遲釋放時需要)
    // deferredRelease_:  true = unloadChunk 已被呼叫但因 GPU 使用中而延遲
    //
    std::atomic<uint32_t> gpuInflightCount_{0}; // 4 bytes
    uint32_t poolHandle_{0xFFFFFFFF};            // 4 bytes
    std::atomic<bool> deferredRelease_{false};   // 1 byte + padding

    // 标志位定义
    static constexpr uint16_t FLAG_TOP_DIRTY = 0x01;    // 顶部缓存脏
    static constexpr uint16_t FLAG_BOTTOM_DIRTY = 0x02; // 底部缓存脏

    // ========================================================================
    // 辅助方法
    // ========================================================================

    /**
     * 将 Section Y 转换为数组索引 [0, 2047]
     */
    static inline uint32_t toIndex(int sectionY)
    {
      return static_cast<uint32_t>(sectionY + Y_OFFSET);
    }

    /**
     * 检查索引是否有效
     */
    static inline bool isValidIndex(uint32_t idx)
    {
      return idx < SECTION_COUNT;
    }

    /**
     * 设置 bit
     */
    static inline void setBit(uint64_t *mask, uint32_t idx)
    {
      mask[idx >> 6] |= (1ULL << (idx & 63));
    }

    /**
     * 清除 bit
     */
    static inline void clearBit(uint64_t *mask, uint32_t idx)
    {
      mask[idx >> 6] &= ~(1ULL << (idx & 63));
    }

    /**
     * 检查 bit
     */
    static inline bool testBit(const uint64_t *mask, uint32_t idx)
    {
      return (mask[idx >> 6] & (1ULL << (idx & 63))) != 0;
    }

    /**
     * 查找 Bitmask 中最高的 1 位 (使用 SIMD 指令)
     * @param mask Bitmask 数组
     * @return 最高位索引，全 0 返回 -1
     */
    static int findHighestBit(const uint64_t *mask);

    /**
     * 查找 Bitmask 中最低的 1 位
     * @param mask Bitmask 数组
     * @return 最低位索引，全 0 返回 -1
     */
    static int findLowestBit(const uint64_t *mask);

    /**
     * 统计 Bitmask 中的 1 位数量
     * @param mask Bitmask 数组
     * @return 1 的数量
     */
    static int countBits(const uint64_t *mask);

    /**
     * 判断方块是否满足高度图类型的不透明条件
     * @param blockId 方块ID
     * @param type 高度图类型
     * @return true=不透明（记入高度图），false=透明（忽略）
     */
    static bool isOpaqueForHeightmap(uint16_t blockId, HeightmapType type);

    // ========================================================================
    // 编译时偏移量验证辅助
    // ========================================================================
    // 允许 ChunkColumnLayoutValidator 访问 private 成员进行偏移量验证
    friend struct ChunkColumnLayoutValidator;
  };

  // ============================================================================
  // 编译时偏移量验证 (确保 FFM 常量与实际布局一致)
  // ============================================================================
  // 验证 crust_memory_layout.h 中的偏移量定义是否与实际布局一致
  // 如果编译失败，说明 ChunkColumn 成员顺序或对齐发生了变化
  // 使用 friend struct 绕过 private 成员访问限制

#include "crust_memory_layout.h"

  struct ChunkColumnLayoutValidator
  {
    static_assert(offsetof(ChunkColumn, world_) == CRUST_COLUMN_OFFSET_WORLD,
                  "world_ offset mismatch! Expected 0");

    static_assert(offsetof(ChunkColumn, existsMask_) == CRUST_COLUMN_OFFSET_EXISTS_MASK,
                  "existsMask_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, nonEmptyMask_) == CRUST_COLUMN_OFFSET_NONEMPTY_MASK,
                  "nonEmptyMask_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, sectionHandles_) == CRUST_COLUMN_OFFSET_SECTION_HANDLES,
                  "sectionHandles_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, chunkX_) == CRUST_COLUMN_OFFSET_CHUNK_X,
                  "chunkX_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, chunkZ_) == CRUST_COLUMN_OFFSET_CHUNK_Z,
                  "chunkZ_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, sectionCount_) == CRUST_COLUMN_OFFSET_SECTION_COUNT,
                  "sectionCount_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, heightmapData_) == CRUST_COLUMN_OFFSET_HEIGHTMAP,
                  "heightmapData_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, surfaceSectionY_) == CRUST_COLUMN_OFFSET_SURFACE_SECTION_Y,
                  "surfaceSectionY_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, needsGenerationMask_) == CRUST_COLUMN_OFFSET_NEEDS_GEN_MASK,
                  "needsGenerationMask_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, completedMask_) == CRUST_COLUMN_OFFSET_COMPLETED_MASK,
                  "completedMask_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, veResult_) == CRUST_COLUMN_OFFSET_VE_RESULT,
                  "veResult_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, cache2dGrid_) == CRUST_COLUMN_OFFSET_CACHE2D_GRID,
                  "cache2dGrid_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, gpuCacheSlot_) == CRUST_COLUMN_OFFSET_GPU_CACHE_SLOT,
                  "gpuCacheSlot_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, sectionStatus_) == CRUST_COLUMN_OFFSET_SECTION_STATUS,
                  "sectionStatus_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, gpuInflightCount_) == CRUST_COLUMN_OFFSET_GPU_INFLIGHT_COUNT,
                  "gpuInflightCount_ offset mismatch! Update crust_memory_layout.h");

    static_assert(offsetof(ChunkColumn, poolHandle_) == CRUST_COLUMN_OFFSET_POOL_HANDLE,
                  "poolHandle_ offset mismatch! Update crust_memory_layout.h");

    // 验证 ChunkColumn 对齐和大小（ARM 架构兼容性）
    static_assert(alignof(ChunkColumn) == 64,
                  "ChunkColumn must be 64-byte aligned for cache-line optimization");
    static_assert(sizeof(ChunkColumn) == CRUST_COLUMN_SIZE,
                  "ChunkColumn size mismatch! Update crust_memory_layout.h");
  };

} // namespace crust

#endif // CRUST_CHUNK_COLUMN_H
