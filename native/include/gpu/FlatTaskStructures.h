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
#include <vector>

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

    /// ColumnInterpTask 結構大小 (64 bytes) - 優化後移除 RegionSlotParams
    constexpr size_t COLUMN_INTERP_TASK_SIZE = 64;

    /// ColumnInfo 結構大小 (144 bytes) = 32 bytes interp info + 112 bytes RegionSlotParams
    constexpr size_t COLUMN_INFO_SIZE = 144;

    /// SectionDensityTask 結構大小 (32 bytes)
    constexpr size_t SECTION_DENSITY_TASK_SIZE = 32;

    // ============================================================================
    // 統一 Region Slot 參數結構 (所有 Phase 共用，6 Slot 版本)
    // ============================================================================

    /**
     * @struct RegionSlotParams
     * @brief 統一的 Region Slot 訪問參數 (96 bytes, std430 對齊)
     *
     * 這個結構包含訪問 Region Cache2D Pool 所需的所有參數：
     * - currentChunkX/Z: 當前 Chunk 坐標
     * - zOffsetBase: Z 方向偏移基準 (-1 或 0)
     * - regionSlots: 6 個 Region Slot 索引 (-1 表示無效) + 2 padding
     * - regionBaseChunks: 6 個 Region 的基準 Chunk 坐標 + 4 padding
     *
     * 3×2 Region 布局 (動態選擇，以當前 Region (rX, rZ) 為基準):
     *
     * 當 localZ < 2 (zOffsetBase = -1):
     *   [0] [1] [2]    (rX-1,rZ-1) (rX,rZ-1) (rX+1,rZ-1)
     *   [3] [4] [5]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
     *
     * 當 localZ >= 2 (zOffsetBase = 0):
     *   [0] [1] [2]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
     *   [3] [4] [5]    (rX-1,rZ+1) (rX,rZ+1) (rX+1,rZ+1)
     *
     * Phase 1/2/3 需要 (rX, rZ), (rX+1, rZ), (rX, rZ+1), (rX+1, rZ+1)
     * 這些始終在 6 個 Slot 覆蓋範圍內
     *
     * Phase 2.5 (Aquifer Grid) 的 13 個採樣點經分析最多需要 3×2=6 個 Region
     */
    struct alignas(16) RegionSlotParams
    {
      // ========================================================================
      // 當前 Chunk 坐標 + Z 偏移基準 (16 bytes)
      // ========================================================================
      int32_t currentChunkX; ///< 當前 Chunk X 坐標
      int32_t currentChunkZ; ///< 當前 Chunk Z 坐標
      int32_t zOffsetBase;   ///< Z 方向偏移基準: -1 (localZ < 2) 或 0 (localZ >= 2)
      int32_t _pad0;         ///< padding for ivec4 alignment

      // ========================================================================
      // Region Slot 索引 (32 bytes) - 2 × ivec4 (只用前 6 個)
      // ========================================================================
      int32_t regionSlots[8]; ///< 6 個 Region Slot 索引 + 2 padding, -1 表示無效
                              ///< [0-2] = row 0: (rX-1,rZ+zBase), (rX,rZ+zBase), (rX+1,rZ+zBase)
                              ///< [3-5] = row 1: (rX-1,rZ+zBase+1), (rX,rZ+zBase+1), (rX+1,rZ+zBase+1)
                              ///< [6-7] = padding

      // ========================================================================
      // Region 基準 Chunk 坐標 (48 bytes) - 6 × (X, Z) + 4 padding = 16 ints
      // ========================================================================
      int32_t regionBaseChunks[16]; ///< 6 個 Region 的基準 Chunk 坐標 + padding
                                    ///< [i*2]=Ri.X, [i*2+1]=Ri.Z for i in [0,5]
                                    ///< [12-15] = padding

      RegionSlotParams()
      {
        std::memset(this, 0, sizeof(*this));
        for (int i = 0; i < 8; ++i)
        {
          regionSlots[i] = -1;
        }
      }
    };

    // 結構大小計算:
    // - currentChunk group: 16 bytes (4 × int32)
    // - regionSlots[8]: 32 bytes (8 × int32)
    // - regionBaseChunks[16]: 64 bytes (16 × int32)
    // 總計: 16 + 32 + 64 = 112 bytes, 對齊到 128 bytes? 不對，應該是 96 bytes
    // 實際: 16 + 32 + 48 = 96 bytes (regionBaseChunks 只用 16 ints = 64 bytes，但需要 48)
    // 修正: regionBaseChunks[16] = 64 bytes → 總計 16 + 32 + 64 = 112 bytes
    // 為了 16 byte 對齊，padding 到 112 bytes (已滿足，112 % 16 = 0)
    static_assert(sizeof(RegionSlotParams) == 112, "RegionSlotParams must be 112 bytes");
    static_assert(alignof(RegionSlotParams) == 16, "RegionSlotParams must be 16-byte aligned");

    // ============================================================================
    // Phase 1 Interp 任務結構
    // ============================================================================

    /**
     * @struct ColumnInterpTask
     * @brief Column Interpolated 角點計算任務 (64 bytes, std430 對齊)
     *
     * 用於描述一個 Column 的 Interpolated 角點計算任務。
     * 結構按 16 bytes 對齊以滿足 GPU SSBO 要求。
     *
     * 優化: RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取，
     * 避免重複存儲 64 bytes 的 Region 參數。
     *
     * 布局: 64 bytes (4 × 16B groups)
     */
    struct alignas(16) ColumnInterpTask
    {
      // ========================================================================
      // Group 1: 身份和 Y 區間 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;        ///< Column 索引 (用於訪問 ColumnInfo.regionParams)
      uint32_t sectionMask;      ///< 需要生成的 Section 位圖
      uint32_t minCellY;         ///< 最小 cell Y 索引 (由 sectionMask 計算)
      uint32_t activeCellCountY; ///< Y 區間的 cell 數量

      // ========================================================================
      // Group 2: Slice 參數 (16 bytes)
      // ========================================================================
      uint32_t sliceSize;          ///< 單 slice 角點數 = (cellCountXZ+1) × (activeCellCountY+1)
      uint32_t totalSlices;        ///< X 方向 slice 數 = cellCountXZ + 1
      uint32_t cornerOutputOffset; ///< 在 Interp SSBO 的起始偏移 (floats)
      uint32_t pointCount;         ///< 該 Column 的空間點數 = sliceSize × totalSlices

      // ========================================================================
      // Group 3: 節點信息 (16 bytes)
      // ========================================================================
      uint32_t interpNodeCount; ///< Interpolated 節點數量
      uint32_t _reserved0;      ///< padding
      uint32_t _reserved1;      ///< padding
      uint32_t _reserved2;      ///< padding
      // 注意: 實際輸出大小 = pointCount × interpNodeCount
      // 記憶體佈局 (Point-First): [point0_node0, point0_node1, ..., point1_node0, ...]

      // ========================================================================
      // Group 4: 高精度坐標 (16 bytes) - 整數部分 (ivec4)
      // ========================================================================
      int32_t absIntX; ///< 高精度坐標 - 整數部分 X
      int32_t absIntY; ///< 高精度坐標 - 整數部分 Y
      int32_t absIntZ; ///< 高精度坐標 - 整數部分 Z
      int32_t _padInt; ///< ivec4 padding

      ColumnInterpTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(ColumnInterpTask) == 64, "ColumnInterpTask must be 64 bytes");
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
     * @brief Column Interp 佈局信息 (144 bytes)
     *
     * 所有 Phase 共用的 Column 信息結構。
     * 使用動態 RegionSlotParams (6 Slot) 支持 Phase 2.5 的大範圍訪問。
     * 基於 localZ 動態選擇 Z 方向的兩行 Region。
     *
     * 布局: 32 bytes (Interp info) + 112 bytes (RegionSlotParams) = 144 bytes
     */
    struct alignas(16) ColumnInfo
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
      // Region Slot 訪問參數 (112 bytes) - 動態 3×2 Slot 結構
      // ========================================================================
      RegionSlotParams regionParams; ///< 統一的 Region Slot 參數 (6 個 Slot)
                                     ///< 基於 zOffsetBase 動態選擇 Z 方向兩行

      ColumnInfo()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    // 結構大小計算:
    // - Interp 佈局信息: 32 bytes (8 × uint32)
    // - RegionSlotParams: 112 bytes
    // 總計: 32 + 112 = 144 bytes
    static_assert(sizeof(ColumnInfo) == 144, "ColumnInfo must be 144 bytes");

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

    /// SectionBlockTask 結構大小 (64 bytes) - 優化後移除 RegionSlotParams
    constexpr size_t SECTION_BLOCK_TASK_SIZE = 64;

    /**
     * @struct SectionBlockTask
     * @brief Section 方塊生成任務 (64 bytes, std430 對齊)
     *
     * 用於 Phase 3 Block Generation 的扁平化任務調度。
     * 從 Phase 2.5 Aquifer Grid 讀取預計算的 FluidStatus。
     *
     * 優化: RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取，
     * 避免重複存儲 64 bytes 的 Region 參數。
     *
     * 布局: 64 bytes (4 × 16B groups)
     */
    struct alignas(16) SectionBlockTask
    {
      // ========================================================================
      // Group 1: 基本任務信息 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;           ///< Column 索引 (用於訪問 ColumnInfo.regionParams)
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
      // Group 4: Aquifer Grid 訪問參數 (16 bytes)
      // ========================================================================
      uint32_t aquiferGridBaseOffset; ///< 此 Column 在 Aquifer Grid SSBO 的起始偏移
      int32_t aquiferGridMinY;        ///< 此 Column 的最小 Grid Y 索引
      int32_t aquiferGridMaxY;        ///< 此 Column 的最大 Grid Y 索引
      uint32_t aquiferGridSizeY;      ///< Y 方向的網格點數量

      SectionBlockTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(SectionBlockTask) == 64, "SectionBlockTask must be 64 bytes");
    static_assert(alignof(SectionBlockTask) == 16, "SectionBlockTask must be 16-byte aligned");

    // ============================================================================
    // Phase 2.5 Aquifer Grid 常量和結構
    // ============================================================================

    /// Phase 2.5 Aquifer Grid 固定工作組大小
    constexpr uint32_t PHASE25_AQUIFER_GRID_LOCAL_SIZE = 64;

    /// Aquifer 網格間距常量 (與 Minecraft Aquifer.java 一致)
    constexpr int32_t AQUIFER_X_SPACING = 16;
    constexpr int32_t AQUIFER_Y_SPACING = 12;
    constexpr int32_t AQUIFER_Z_SPACING = 16;

    /// AquiferGridTask 結構大小 (64 bytes) - 優化後移除 RegionSlotParams
    constexpr size_t AQUIFER_GRID_TASK_SIZE = 64;

    /**
     * @struct AquiferGridTask
     * @brief Aquifer 網格計算任務 (64 bytes, std430 對齊)
     *
     * 用於 Phase 2.5 Aquifer Grid 計算。
     * 在水體中心座標計算 FluidStatus，供 Phase 3 使用。
     *
     * 優化: RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取，
     * 避免重複存儲 64 bytes 的 Region 參數。
     *
     * Aquifer 網格間距: 16×12×16 blocks (X_SPACING, Y_SPACING, Z_SPACING)
     *
     * 布局: 64 bytes (4 × 16B groups)
     */
    struct alignas(16) AquiferGridTask
    {
      // ========================================================================
      // Group 1: 基本任務信息 (16 bytes)
      // ========================================================================
      uint32_t columnIdx;        ///< Column 索引 (用於訪問 ColumnInfo.regionParams)
      uint32_t gridPointCount;   ///< 該任務的網格點數
      uint32_t sectionMask;      ///< 需要生成的 Section 位圖 (用於計算 Y 區間)
      uint32_t gridOutputOffset; ///< FluidStatus 輸出 SSBO 偏移

      // ========================================================================
      // Group 2: Y 區間信息 (16 bytes)
      // ========================================================================
      int32_t minGridY;    ///< 最小網格 Y 索引 (floorDiv((minBlockY+1), 12) - 1)
      int32_t maxGridY;    ///< 最大網格 Y 索引 (floorDiv((maxBlockY+1), 12) + 1)
      uint32_t _reserved0; ///< padding
      uint32_t _reserved1; ///< padding

      // ========================================================================
      // Group 3: 高精度坐標 - 整數部分 (16 bytes, ivec4)
      // ========================================================================
      int32_t absIntX; ///< 高精度坐標 - 整數部分 X
      int32_t absIntY; ///< 高精度坐標 - 整數部分 Y
      int32_t absIntZ; ///< 高精度坐標 - 整數部分 Z
      int32_t _padInt; ///< ivec4 padding

      // ========================================================================
      // Group 4: 高精度坐標 - 小數部分 (16 bytes, vec4)
      // ========================================================================
      float absFracX; ///< 高精度坐標 - 小數部分 X
      float absFracY; ///< 高精度坐標 - 小數部分 Y
      float absFracZ; ///< 高精度坐標 - 小數部分 Z
      float _padFrac; ///< vec4 padding

      AquiferGridTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(AquiferGridTask) == 64, "AquiferGridTask must be 64 bytes");
    static_assert(alignof(AquiferGridTask) == 16, "AquiferGridTask must be 16-byte aligned");

    /**
     * @struct AquiferGridPoint
     * @brief Aquifer 網格點輸出 (32 bytes, std430 對齊)
     *
     * 在水體中心座標存儲計算好的 FluidStatus。
     * Phase 3 從這裡讀取，避免重複計算 computeFluid。
     */
    struct alignas(4) AquiferGridPoint
    {
      int32_t centerX;    ///< 隨機偏移後的中心 X 座標
      int32_t centerY;    ///< 隨機偏移後的中心 Y 座標
      int32_t centerZ;    ///< 隨機偏移後的中心 Z 座標
      int32_t fluidLevel; ///< 水位高度 (computeFluid 結果)
      uint32_t fluidType; ///< 流體類型: 0=WATER, 1=LAVA, 2=AIR, 3=NONE
      int32_t gridX;      ///< 網格 X 索引 (floorDiv(blockX-5, 16)) - 可為負數
      int32_t gridY;      ///< 網格 Y 索引 (floorDiv(blockY+1, 12)) - 可為負數
      int32_t gridZ;      ///< 網格 Z 索引 (floorDiv(blockZ-5, 16)) - 可為負數
    };

    static_assert(sizeof(AquiferGridPoint) == 32, "AquiferGridPoint must be 32 bytes");

    // ============================================================================
    // Phase 1.5 Biome GPU Executor 結構
    // ============================================================================

    /// Phase 1.5 Workgroup Size: 每個 Section 64 個 quarts
    constexpr uint32_t PHASE15_BIOME_LOCAL_SIZE = 64;

    /// BiomeSectionTask 結構大小 (32 bytes)
    constexpr uint32_t BIOME_SECTION_TASK_SIZE = 32;

    /**
     * @struct BiomeSectionTask
     * @brief Phase 1.5 Biome 計算任務 (32 bytes, std430 對齊)
     *
     * 每個任務對應一個 Section，計算 64 個 quart (4×4×4) 的 Biome ID。
     *
     * 功能:
     * - 從 RegionCache2DPool 讀取 5 個 2D Climate 參數
     * - 計算 Depth (3D) 參數
     * - BVH 搜索找到對應的 Biome ID
     * - 輸出 64 個 biome ID
     */
    struct alignas(16) BiomeSectionTask
    {
      uint32_t columnIdx;         ///< 所屬 Column 在 ColumnInfoBuffer 中的索引
      uint32_t sectionY;          ///< Section Y 層級索引 (0-23)
      uint32_t biomeOutputOffset; ///< 在 BiomeOutput SSBO 中的起始偏移 (64 quarts 為單位)
      uint32_t _reserved;         ///< 保留對齊
      int32_t sectionWorldX;      ///< Section 左下角世界 X 座標
      int32_t sectionWorldY;      ///< Section 左下角世界 Y 座標
      int32_t sectionWorldZ;      ///< Section 左下角世界 Z 座標
      uint32_t _pad;              ///< 填充對齊到 32 bytes

      BiomeSectionTask()
      {
        std::memset(this, 0, sizeof(*this));
      }
    };

    static_assert(sizeof(BiomeSectionTask) == 32, "BiomeSectionTask must be 32 bytes");
    static_assert(alignof(BiomeSectionTask) == 16, "BiomeSectionTask must be 16-byte aligned");

    /**
     * @struct BiomeTaskBuildResult
     * @brief Phase 1.5 任務構建結果 (已棄用 - 使用 FlatTaskBuildResult 中的 biome 欄位)
     * @deprecated 保留供向後兼容，新代碼應使用 FlatTaskBuildResult
     */
    struct BiomeTaskBuildResult
    {
      std::vector<BiomeSectionTask> tasks; ///< 任務列表
      std::vector<uint32_t> prefixSum;     ///< 前綴和 (用於 indirect dispatch)
      uint32_t totalQuarts = 0;            ///< 總 quart 數量
      IndirectDispatchCommand dispatch;    ///< 間接調度參數
      bool success = false;                ///< 構建是否成功
    };

  } // namespace gpu
} // namespace crust
