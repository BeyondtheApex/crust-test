/**
 * @file FlatTaskBuilder.h
 * @brief Phase 1 重構 - 扁平化任務構建器
 *
 * 負責將 ChunkColumnTaskGroup 數組轉換為扁平化的任務流:
 * 1. 為每個 Column 計算 Y 區間和角點數
 * 2. 構建 PrefixSum 數組用於 GPU 查找
 * 3. 計算 Indirect Dispatch 參數
 */

#pragma once

#include "gpu/FlatTaskStructures.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/WorldgenBufferLayout.h"
#include <vector>
#include <cstdint>

namespace crust
{
  namespace gpu
  {

    /**
     * @struct FlatTaskBuilderConfig
     * @brief 扁平化任務構建器配置
     *
     * 注意: 世界参数必须由 WorldgenPipelineSpec / WorldgenBufferLayout 派生后显式设置
     */
    struct FlatTaskBuilderConfig
    {
      /// 世界最小 Y (方塊) - 必須設置
      int32_t minWorldY;

      /// 世界最大 Y (方塊) - 必須設置
      int32_t maxWorldY;

      /// 世界高度 (方塊) - 必須設置
      int32_t worldHeight;

      /// Cell 寬度 (noiseSize * 4: 4, 8, 12, 16) - 必須設置
      uint32_t cellWidth;

      /// Cell 高度 (noiseSize * 4: 4, 8, 12, 16) - 必須設置
      uint32_t cellHeight;

      /// Interpolated 節點數量
      uint32_t interpNodeCount = 0;

      /// CacheAllInCell 節點數量
      uint32_t cacheAllNodeCount = 0;

      /// 海平面高度 - 必須設置
      int32_t seaLevel;

      WorldgenBufferLayout layout;

      // 派生數據
      uint32_t cellCountXZ() const { return 16 / cellWidth; }
      uint32_t totalCellCountY() const { return worldHeight / cellHeight; }
    };

    /**
     * @struct FlatTaskBuildResult
     * @brief 扁平化任務構建結果
     */
    struct FlatTaskBuildResult
    {
      // Phase 1 Interp 任務 (Point-First 佈局優化)
      // 每個線程處理一個空間位置的所有 interpNodeCount 個噪聲值
      std::vector<ColumnInterpTask> interpTasks; ///< Column 角點任務數組
      std::vector<uint32_t> interpPrefixSum;     ///< 空間點前綴和 (用於任務查找)
      uint32_t totalSpatialPoints = 0;           ///< 總空間點數 (用於 dispatch)
      uint32_t totalCorners = 0;                 ///< 總輸出 float 數 = totalSpatialPoints × interpNodeCount
      IndirectDispatchCommand interpDispatch;    ///< Indirect Dispatch 參數 (基於 totalSpatialPoints)

      // Phase 1.5 Biome 任務
      std::vector<BiomeSectionTask> biomeTasks; ///< Biome Section 任務數組
      std::vector<uint32_t> biomePrefixSum;     ///< Biome 前綴和
      uint32_t totalBiomeQuarts = 0;            ///< 總 quart 數 (每 Section 64)
      IndirectDispatchCommand biomeDispatch;    ///< Indirect Dispatch 參數

      // Phase 2 Density 任務
      std::vector<SectionDensityTask> densityTasks; ///< Section 密度任務數組
      std::vector<ColumnInfo> columnInfos;          ///< Column 信息數組 (Phase 2 查找用)
      std::vector<uint32_t> densityPrefixSum;       ///< 採樣點前綴和
      uint32_t totalBlocks = 0;                     ///< 總採樣點數 (實際是 totalSamplingPoints)
      IndirectDispatchCommand densityDispatch;      ///< Indirect Dispatch 參數

      // Phase 3 Block Generation 任務
      std::vector<SectionBlockTask> blockGenTasks; ///< Section Block 任務數組
      std::vector<uint32_t> blockGenPrefixSum;     ///< Block 前綴和 (每 Section 4096)
      uint32_t totalBlockGenBlocks = 0;            ///< 總方塊數 = sectionCount * 4096
      IndirectDispatchCommand blockGenDispatch;    ///< Indirect Dispatch 參數

      // 統計信息
      uint32_t columnCount = 0;  ///< Column 數量
      uint32_t sectionCount = 0; ///< Section 數量

      bool success = false;
      const char *errorMessage = nullptr;
    };

    /**
     * @class FlatTaskBuilder
     * @brief 扁平化任務構建器
     *
     * 將 ChunkColumnTaskGroup 數組轉換為扁平化任務流。
     */
    class FlatTaskBuilder
    {
    public:
      FlatTaskBuilder() = default;
      explicit FlatTaskBuilder(const FlatTaskBuilderConfig &config);

      /**
       * @brief 設置配置
       */
      void setConfig(const FlatTaskBuilderConfig &config) { m_config = config; }
      const FlatTaskBuilderConfig &getConfig() const { return m_config; }

      /**
       * @brief 構建扁平化任務
       *
       * @param columns ChunkColumnTaskGroup 數組
       * @param columnCount Column 數量
       * @param regionCache2dPool Region Cache2D Pool (用於獲取 slot 索引, 可為 nullptr)
       * @return 構建結果
       */
      FlatTaskBuildResult build(
          const ChunkColumnTaskGroup *columns,
          size_t columnCount,
          class GpuRegionCache2DPool *regionCache2dPool = nullptr);

    private:
      FlatTaskBuilderConfig m_config;

      /**
       * @brief 計算 Column 的 Y 區間參數
       *
       * @param sectionMask Section 位圖
       * @param outMinCellY 輸出: 最小 cell Y
       * @param outActiveCellCountY 輸出: 有效 Y cell 數量
       */
      void computeYRange(uint32_t sectionMask,
                         uint32_t &outMinCellY,
                         uint32_t &outActiveCellCountY) const;

      /**
       * @brief 分割世界坐標為高精度部分
       */
      void splitCoordinate(double coord, int32_t &outInt, float &outFrac) const;
    };

  } // namespace gpu
} // namespace crust
