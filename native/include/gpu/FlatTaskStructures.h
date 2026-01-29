/**
 * @file FlatTaskStructures.h
 * @brief Phase 1 重構 - 扁平化任務結構定義
 *
 * 設計目標：
 * 1. Column 級別獨立完成 - 每個 Column 可獨立計算和返回結果
 * 2. 動態 Y 區間 - 每個 Column 按 sectionMask 計算最小需要的高度範圍
 * 3. 負載均衡 - 無空閒線程，資源利用最大化
 * 4. 緊密內存佈局 - 按需分配，無預留浪費
 * 5. Indirect Dispatch - 動態任務數量，GPU 驅動調度
 *
 * 核心思想：扁平化 + Group-Level Search
 * 將二維的 Column × Section 結構扁平化為一維的角點任務流
 */

#pragma once

#include <cstdint>
#include <cstring>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 常量定義
    // ============================================================================

    /// Phase 1 Interp 固定工作組大小
    constexpr uint32_t PHASE1_INTERP_LOCAL_SIZE = 64;

    /// Phase 2 Density 固定工作組大小
    constexpr uint32_t PHASE2_DENSITY_LOCAL_SIZE = 64;

    /// ColumnInterpTask 結構大小 (80 bytes)
    constexpr size_t COLUMN_INTERP_TASK_SIZE = 80;

    /// ColumnInfo 結構大小 (48 bytes)
    constexpr size_t COLUMN_INFO_SIZE = 48;

    /// SectionDensityTask 結構大小 (32 bytes)
    constexpr size_t SECTION_DENSITY_TASK_SIZE = 32;

    // ============================================================================
    // Phase 1 Interp 任務結構
    // ============================================================================

    /**
     * @struct ColumnInterpTask
     * @brief Column Interpolated 角點計算任務 (80 bytes, std430 對齊)
     *
     * 用於描述一個 Column 的 Interpolated 角點計算任務。
     * 結構按 16 bytes 對齊以滿足 GPU SSBO 要求。
     *
     * 布局: 5 × 16 bytes = 80 bytes
     */
    struct alignas(16) ColumnInterpTask
    {
      // ========================================================================
      // Group 1: 身份信息 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;       ///< 在輸出結果中的索引 (0 到 columnCount-1)
      uint32_t regionSlotIndex; ///< Cache2D Pool 槽位索引
      uint32_t chunkLocalIdx;   ///< Region 內 Chunk 索引 (0-15)
      uint32_t sectionMask;     ///< 需要生成的 Section 位圖

      // ========================================================================
      // Group 2: Y 區間參數 (16 bytes)
      // ========================================================================
      uint32_t minCellY;         ///< 最小 cell Y 索引 (由 sectionMask 計算)
      uint32_t activeCellCountY; ///< Y 區間的 cell 數量
      uint32_t sliceSize;        ///< 單 slice 角點數 = (cellCountXZ+1) × (activeCellCountY+1)
      uint32_t totalSlices;      ///< X 方向 slice 數 = cellCountXZ + 1

      // ========================================================================
      // Group 3: 輸出配置 (16 bytes)
      // ========================================================================
      uint32_t cornerOutputOffset; ///< 在 Interp SSBO 的起始偏移 (floats)
      uint32_t pointCount;         ///< 該 Column 的空間點數 = sliceSize × totalSlices (不含 interpNodeCount)
      uint32_t interpNodeCount;    ///< Interpolated 節點數量
      uint32_t _reserved0;         ///< padding
      // 注意: 實際輸出大小 = pointCount × interpNodeCount
      // 記憶體佈局 (Point-First): [point0_node0, point0_node1, ..., point1_node0, ...]

      // ========================================================================
      // Group 4: 高精度坐標 - 整數部分 (16 bytes, ivec4)
      // ========================================================================
      int32_t absIntX; ///< 高精度坐標 - 整數部分 X
      int32_t absIntY; ///< 高精度坐標 - 整數部分 Y
      int32_t absIntZ; ///< 高精度坐標 - 整數部分 Z
      int32_t _padInt; ///< ivec4 padding

      // ========================================================================
      // Group 5: 高精度坐標 - 小數部分 (16 bytes, vec4)
      // ========================================================================
      float absFracX; ///< 高精度坐標 - 小數部分 X
      float absFracY; ///< 高精度坐標 - 小數部分 Y
      float absFracZ; ///< 高精度坐標 - 小數部分 Z
      float _padFrac; ///< vec4 padding

      ColumnInterpTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(ColumnInterpTask) == 80, "ColumnInterpTask must be 80 bytes");
    static_assert(alignof(ColumnInterpTask) == 16, "ColumnInterpTask must be 16-byte aligned");

    // ============================================================================
    // Phase 2 Density 任務結構
    // ============================================================================

    /**
     * @struct SectionDensityTask
     * @brief Section 密度計算任務 (32 bytes)
     *
     * 用於描述一個 Section 的密度計算任務。
     */
    struct alignas(8) SectionDensityTask
    {
      // ========================================================================
      // 基本信息 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;           ///< 對應的 Column 索引 (用於查找 ColumnInfo)
      uint32_t sectionY;            ///< Section Y 索引 (0-23, 相對於世界)
      uint32_t densityOutputOffset; ///< 在 Density SSBO 的偏移 (floats)
      uint32_t blockCount;          ///< 該 Section 的 block 數 (通常 4096)

      // ========================================================================
      // 世界坐標 (16 bytes)
      // ========================================================================
      int32_t sectionWorldX; ///< Section 世界坐標 X
      int32_t sectionWorldY; ///< Section 世界坐標 Y
      int32_t sectionWorldZ; ///< Section 世界坐標 Z
      uint32_t _reserved;    ///< 保留

      SectionDensityTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(SectionDensityTask) == 32, "SectionDensityTask must be 32 bytes");

    // ============================================================================
    // Phase 2 Column Info (用於查找 Interp 緩存)
    // ============================================================================

    /**
     * @struct ColumnInfo
     * @brief Column Interp 佈局信息 (48 bytes)
     *
     * Phase 2 需要知道每個 Column 的 Interp 緩存佈局，用於三線性插值讀取。
     * 還包含 Cache2D Pool 索引信息，用於讀取 Y-Invariant 緩存。
     */
    struct alignas(8) ColumnInfo
    {
      // ========================================================================
      // Interp 佈局信息 (32 bytes)
      // ========================================================================
      uint32_t cornerOutputOffset; ///< Interp SSBO 中的偏移 (floats)
      uint32_t minCellY;           ///< 最小 cell Y
      uint32_t activeCellCountY;   ///< Y 區間 cell 數
      uint32_t sliceSize;          ///< 單 slice 角點數

      uint32_t totalSlices;     ///< X 方向 slice 數
      uint32_t interpNodeCount; ///< Interpolated 節點數量
      uint32_t cellWidth;       ///< cell 寬度
      uint32_t cellHeight;      ///< cell 高度

      // ========================================================================
      // Cache2D Pool 索引 (16 bytes)
      // ========================================================================
      uint32_t regionSlotIndex; ///< Cache2D Pool 槽位索引
      uint32_t chunkLocalIdx;   ///< Region 內 Chunk 索引 (0-15)
      uint32_t _reserved0;      ///< 保留
      uint32_t _reserved1;      ///< 保留

      ColumnInfo()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(ColumnInfo) == 48, "ColumnInfo must be 48 bytes");

    // ============================================================================
    // PrefixSum Buffer 結構
    // ============================================================================

    /**
     * @struct PrefixSumHeader
     * @brief 前綴和緩衝區頭部 (8 bytes)
     *
     * 用於快速定位 globalID 屬於哪個任務。
     */
    struct PrefixSumHeader
    {
      uint32_t taskCount;  ///< 任務總數
      uint32_t totalItems; ///< 總工作項數 (corners 或 blocks)

      // 後接: uint32_t prefixSum[taskCount + 1]
      // prefixSum[0] = 0
      // prefixSum[i] = prefixSum[i-1] + tasks[i-1].itemCount
      // prefixSum[taskCount] = totalItems (哨兵)
    };

    static_assert(sizeof(PrefixSumHeader) == 8, "PrefixSumHeader must be 8 bytes");

    // ============================================================================
    // Indirect Dispatch Buffer 結構
    // ============================================================================

    /**
     * @struct IndirectDispatchCommand
     * @brief 標準 Vulkan VkDispatchIndirectCommand 結構 (12 bytes)
     */
    struct IndirectDispatchCommand
    {
      uint32_t groupCountX; ///< X 方向工作組數
      uint32_t groupCountY; ///< Y 方向工作組數 (通常為 1)
      uint32_t groupCountZ; ///< Z 方向工作組數 (通常為 1)

      IndirectDispatchCommand() : groupCountX(0), groupCountY(1), groupCountZ(1) {}

      /// 從總工作項數和工作組大小計算
      void computeFromTotalItems(uint32_t totalItems, uint32_t localSize)
      {
        groupCountX = (totalItems + localSize - 1) / localSize;
        groupCountY = 1;
        groupCountZ = 1;
      }
    };

    static_assert(sizeof(IndirectDispatchCommand) == 12, "IndirectDispatchCommand must be 12 bytes");

    // ============================================================================
    // Phase 3 Block Generation 常量和結構
    // ============================================================================

    /// Phase 3 Block Generation 固定工作組大小
    constexpr uint32_t PHASE3_BLOCK_GEN_LOCAL_SIZE = 64;

    // 注: BLOCKS_PER_SECTION 已在 SectionBatchQueue.h 中定義

    /// SectionBlockTask 結構大小 (128 bytes)
    constexpr size_t SECTION_BLOCK_TASK_SIZE = 128;

    /**
     * @struct SectionBlockTask
     * @brief Section 方塊生成任務 (128 bytes, std430 對齊)
     *
     * 用於 Phase 3 Block Generation 的扁平化任務調度。
     * 包含 Aquifer、OreVein 等計算所需的 Region 信息。
     *
     * 布局: 8 × 16 bytes = 128 bytes
     */
    struct alignas(16) SectionBlockTask
    {
      // ========================================================================
      // Group 1: 基本任務信息 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;           ///< 對應的 Column 索引 (用於查找 ColumnInfo)
      uint32_t sectionY;            ///< Section Y 索引 (0-23)
      uint32_t densitySampleOffset; ///< Phase 2 採樣密度輸出偏移 (floats)
      uint32_t blockOutputOffset;   ///< Block 輸出 SSBO 偏移 (packed uint32)

      // ========================================================================
      // Group 2: Section 世界坐標 (16 bytes)
      // ========================================================================
      int32_t sectionWorldX; ///< Section 世界坐標 X (方塊)
      int32_t sectionWorldY; ///< Section 世界坐標 Y (方塊)
      int32_t sectionWorldZ; ///< Section 世界坐標 Z (方塊)
      int32_t taskType;      ///< SectionTaskType 枚舉值 (保留)

      // ========================================================================
      // Group 3: 世界參數 (16 bytes)
      // ========================================================================
      int32_t seaLevel;       ///< 海平面高度
      int32_t minWorldY;      ///< 世界最小 Y
      int32_t maxWorldY;      ///< 世界最大 Y
      int32_t coarseSurfaceY; ///< 粗粒度表面 Y (從 VE 獲取)

      // ========================================================================
      // Group 4: Chunk 坐標和索引 (16 bytes)
      // ========================================================================
      int32_t currentChunkX;  ///< 當前 Chunk X 坐標
      int32_t currentChunkZ;  ///< 當前 Chunk Z 坐標
      uint32_t sectionIndex;  ///< 批處理中的 Section 索引 (用於 Block 輸出)
      uint32_t columnSlotIdx; ///< Column 在批次中的槽位索引 (用於 Interp Cache)

      // ========================================================================
      // Group 5-6: Region Pool 訪問參數 (48 bytes)
      // ========================================================================
      int32_t regionSlots[4];      ///< 4 個 Region Slot 索引, -1 表示無效 (16 bytes)
      int32_t regionBaseChunks[8]; ///< 4 個 Region 的基準 Chunk 坐標 [i*2]=X, [i*2+1]=Z (32 bytes)

      // ========================================================================
      // Group 7: 保留空間 (16 bytes)
      // ========================================================================
      uint32_t _reserved[4]; ///< 預留擴展

      SectionBlockTask()
      {
        std::memset(this, 0, sizeof(*this));
        for (int i = 0; i < 4; ++i)
        {
          regionSlots[i] = -1; // 初始化為無效
        }
      }
    };

    static_assert(sizeof(SectionBlockTask) == 128, "SectionBlockTask must be 128 bytes");
    static_assert(alignof(SectionBlockTask) == 16, "SectionBlockTask must be 16-byte aligned");

  } // namespace gpu
} // namespace crust
