/**
 * @file FlatTaskBuilder.cpp
 * @brief Phase 1 重構 - 扁平化任務構建器實現
 */

#include "gpu/FlatTaskBuilder.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/SectionBatchQueue.h" // for BLOCKS_PER_SECTION
#include <cmath>

namespace crust
{
  namespace gpu
  {

    /// Perlin 噪聲的坐標環繞常量 (與 Java PerlinNoise.ROUND_OFF 一致)
    constexpr double PERLIN_ROUND_OFF = 33554432.0;

    // 注: popcount32 已在 SectionBatchQueue.h 中定義

    FlatTaskBuilder::FlatTaskBuilder(const FlatTaskBuilderConfig &config)
        : m_config(config)
    {
    }

    void FlatTaskBuilder::computeYRange(uint32_t sectionMask,
                                        uint32_t &outMinCellY,
                                        uint32_t &outActiveCellCountY) const
    {
      if (sectionMask == 0)
      {
        outMinCellY = 0;
        outActiveCellCountY = 0;
        return;
      }

      // 找到最低和最高的 set bit
      uint32_t minSection = 0, maxSection = 0;
      for (uint32_t i = 0; i < 32; i++)
      {
        if (sectionMask & (1u << i))
        {
          minSection = i;
          break;
        }
      }
      for (int32_t i = 31; i >= 0; i--)
      {
        if (sectionMask & (1u << i))
        {
          maxSection = static_cast<uint32_t>(i);
          break;
        }
      }

      // Section Y 邊界 -> Cell Y 邊界
      // minCellY = minSection * 16 / cellHeight
      // maxCellY = (maxSection + 1) * 16 / cellHeight (不包含)
      outMinCellY = (minSection * 16) / m_config.cellHeight;
      uint32_t maxCellY = ((maxSection + 1) * 16) / m_config.cellHeight;
      outActiveCellCountY = maxCellY - outMinCellY;
    }

    void FlatTaskBuilder::splitCoordinate(double coord, int32_t &outInt, float &outFrac) const
    {
      // 匹配 Java: value - floor(value / ROUND_OFF + 0.5) * ROUND_OFF
      double wrapped = coord - std::floor(coord / PERLIN_ROUND_OFF + 0.5) * PERLIN_ROUND_OFF;

      // 進一步分割：整數部分用於 permutation 索引，小數部分用於插值
      int32_t intPart = static_cast<int32_t>(std::floor(wrapped));
      double fracPart = wrapped - intPart;

      outInt = intPart;
      outFrac = static_cast<float>(fracPart);
    }

    FlatTaskBuildResult FlatTaskBuilder::build(
        const ChunkColumnTaskGroup *columns,
        size_t columnCount,
        GpuRegionCache2DPool *regionCache2dPool)
    {
      FlatTaskBuildResult result;

      if (columns == nullptr || columnCount == 0)
      {
        result.success = true;
        return result;
      }

      // Region 常量
      constexpr int REGION_SIZE = 4; // 4x4 chunks per region

      // 計算派生參數
      const uint32_t cellCountXZ = m_config.cellCountXZ();
      const uint32_t totalSlices = cellCountXZ + 1;

      // 預分配空間
      result.interpTasks.reserve(columnCount);
      result.interpPrefixSum.reserve(columnCount + 1);
      result.columnInfos.reserve(columnCount);
      result.interpPrefixSum.push_back(0); // prefixSum[0] = 0

      uint32_t currentSpatialPointOffset = 0; // 空間點累加，用於 prefixSum（GPU 任務查找）
      uint32_t currentFloatOffset = 0;        // float 累加，用於 cornerOutputOffset（輸出地址）
      uint32_t totalSectionCount = 0;

      // ========================================================================
      // Phase 1: 構建 ColumnInterpTask
      // ========================================================================
      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        uint32_t sectionMask = col.getReadySectionMask();

        if (sectionMask == 0)
        {
          // 空任務，但仍需佔位以保持索引一致
          ColumnInterpTask task;
          task.columnIdx = static_cast<uint32_t>(i);
          task.cornerOutputOffset = currentFloatOffset; // 使用 float 偏移
          task.pointCount = 0;
          result.interpTasks.push_back(task);
          result.interpPrefixSum.push_back(currentSpatialPointOffset); // 使用空間點偏移
          continue;
        }

        // 計算 Y 區間
        uint32_t minCellY, activeCellCountY;
        computeYRange(sectionMask, minCellY, activeCellCountY);

        // 計算 slice 和空間點數 (Point-First 佈局)
        // pointCount = 空間點數 (不乘 interpNodeCount)
        // 實際輸出大小 = pointCount × interpNodeCount
        uint32_t sliceSize = (cellCountXZ + 1) * (activeCellCountY + 1);
        uint32_t pointCount = sliceSize * totalSlices;
        // 用於 dispatch 的是空間點數，每個線程計算一個位置的所有 node

        // 計算世界坐標
        double worldX = static_cast<double>(col.chunkX) * 16.0;
        double worldY = static_cast<double>(m_config.minWorldY);
        double worldZ = static_cast<double>(col.chunkZ) * 16.0;

        // 高精度坐標分割
        int32_t absIntX, absIntY, absIntZ;
        float absFracX, absFracY, absFracZ;
        splitCoordinate(worldX, absIntX, absFracX);
        splitCoordinate(worldY, absIntY, absFracY);
        splitCoordinate(worldZ, absIntZ, absFracZ);

        // 構建任務
        ColumnInterpTask task;
        task.columnIdx = static_cast<uint32_t>(i);
        task.sectionMask = sectionMask;

        task.minCellY = minCellY;
        task.activeCellCountY = activeCellCountY;
        task.sliceSize = sliceSize;
        task.totalSlices = totalSlices;

        task.cornerOutputOffset = currentFloatOffset; // 使用 float 偏移
        task.pointCount = pointCount;                 // 空間點數 (不含 interpNodeCount)
        task.interpNodeCount = m_config.interpNodeCount;

        task.absIntX = absIntX;
        task.absIntY = absIntY;
        task.absIntZ = absIntZ;

        // 注意: RegionSlotParams 現在通過 columnIdx 從 ColumnInfo SSBO 讀取
        // 不再在 task 中重複存儲

        result.interpTasks.push_back(task);

        // 更新前綴和 - 空間點數用於 GPU 任務查找，float 數用於輸出偏移
        currentSpatialPointOffset += pointCount;                     // 空間點前綴和
        currentFloatOffset += pointCount * m_config.interpNodeCount; // float 偏移（實際輸出大小）
        result.interpPrefixSum.push_back(currentSpatialPointOffset);

        // 統計 Section 數量
        totalSectionCount += popcount32(sectionMask);
      }

      result.totalSpatialPoints = currentSpatialPointOffset; // 總空間點數 (用於 dispatch)
      result.totalCorners = currentFloatOffset;              // 總輸出 float 數量
      result.columnCount = static_cast<uint32_t>(columnCount);

      // 計算 Indirect Dispatch 參數 - 按空間點數 dispatch，每個線程處理一個位置的所有 node
      result.interpDispatch.computeFromTotalItems(result.totalSpatialPoints, PHASE1_INTERP_LOCAL_SIZE);

      // ========================================================================
      // Phase 1.5: 構建 BiomeSectionTask (每 Section 64 quarts)
      // 注意: 與 Phase 2 採樣網格獨立，固定 4×4×4 quart 採樣
      // ========================================================================
      result.biomeTasks.reserve(totalSectionCount);
      result.biomePrefixSum.reserve(totalSectionCount + 1);
      result.biomePrefixSum.push_back(0);

      uint32_t currentBiomeOffset = 0;
      constexpr uint32_t QUARTS_PER_SECTION = 64; // 4×4×4

      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        uint32_t sectionMask = col.getReadySectionMask();

        for (uint32_t sectionIdx = 0; sectionIdx < 24; sectionIdx++)
        {
          if (!(sectionMask & (1u << sectionIdx)))
            continue;

          BiomeSectionTask bTask;
          bTask.columnIdx = static_cast<uint32_t>(i);
          bTask.sectionY = sectionIdx;
          bTask.biomeOutputOffset = currentBiomeOffset;
          bTask._reserved = 0;
          bTask.sectionWorldX = col.chunkX * 16;
          bTask.sectionWorldY = m_config.minWorldY + static_cast<int32_t>(sectionIdx * 16);
          bTask.sectionWorldZ = col.chunkZ * 16;
          bTask._pad = 0;

          result.biomeTasks.push_back(bTask);
          currentBiomeOffset += QUARTS_PER_SECTION;
          result.biomePrefixSum.push_back(currentBiomeOffset);
        }
      }

      result.totalBiomeQuarts = currentBiomeOffset;
      result.biomeDispatch.computeFromTotalItems(result.totalBiomeQuarts, PHASE15_BIOME_LOCAL_SIZE);

      // ========================================================================
      // Phase 2: 構建 ColumnInfo 和 SectionDensityTask
      // 注意: Phase 2 輸出是採樣網格密度 (totalPoints per Section)，不是每個方塊
      // Phase 3 會對採樣網格進行三線性插值得到每個方塊的密度
      // ========================================================================
      result.densityTasks.reserve(totalSectionCount);
      result.densityPrefixSum.reserve(totalSectionCount + 1);
      result.densityPrefixSum.push_back(0);

      // 計算每個 Section 的採樣點數
      // pointsX = (16 / cellWidth) + 1, pointsY = (16 / cellHeight) + 1, pointsZ = pointsX
      uint32_t pointsX = (16 / m_config.cellWidth) + 1;
      uint32_t pointsY = (16 / m_config.cellHeight) + 1;
      uint32_t pointsZ = pointsX;
      uint32_t totalPointsPerSection = pointsX * pointsY * pointsZ;

      uint32_t currentDensityOffset = 0;

      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        const auto &interpTask = result.interpTasks[i];
        uint32_t sectionMask = col.getReadySectionMask();

        // 構建 ColumnInfo
        ColumnInfo info;
        info.cornerOutputOffset = interpTask.cornerOutputOffset;
        info.minCellY = interpTask.minCellY;
        info.activeCellCountY = interpTask.activeCellCountY;
        info.sliceSize = interpTask.sliceSize;
        info.totalSlices = interpTask.totalSlices;
        info.interpNodeCount = interpTask.interpNodeCount;
        info.cellWidth = m_config.cellWidth;
        info.cellHeight = m_config.cellHeight;

        // 設置 Chunk 坐標到 RegionSlotParams
        info.regionParams.currentChunkX = col.chunkX;
        info.regionParams.currentChunkZ = col.chunkZ;

        // 計算 4 個 Region Slots (當前、+X、+Z、+X+Z 方向)
        // 對於 Cache2D 4×4 網格，當 gridX/Z = 4 時需要讀取相鄰 Chunk
        if (regionCache2dPool && regionCache2dPool->isInitialized())
        {
          // 計算最多需要的 4 個 Region（2×2 Chunk 區域）
          // 順序: [0]=當前, [1]=+X, [2]=+Z, [3]=+X+Z
          const int32_t chunkOffsets[4][2] = {
              {0, 0}, // 當前 Chunk
              {1, 0}, // +X 方向
              {0, 1}, // +Z 方向
              {1, 1}  // +X+Z 方向
          };

          for (int r = 0; r < 4; r++)
          {
            int32_t targetChunkX = col.chunkX + chunkOffsets[r][0];
            int32_t targetChunkZ = col.chunkZ + chunkOffsets[r][1];
            RegionPos region = RegionPos::fromChunk(targetChunkX, targetChunkZ);

            uint32_t slot = regionCache2dPool->getSlot(region);
            info.regionParams.regionSlots[r] = (slot != REGION_INVALID_SLOT) ? static_cast<int32_t>(slot) : -1;
            info.regionParams.regionBaseChunks[r * 2] = region.baseChunkX();
            info.regionParams.regionBaseChunks[r * 2 + 1] = region.baseChunkZ();
          }
        }
        else
        {
          // 沒有 Region Pool 時，所有 Slots 都設為無效
          for (int r = 0; r < 4; r++)
          {
            info.regionParams.regionSlots[r] = -1;
            info.regionParams.regionBaseChunks[r * 2] = 0;
            info.regionParams.regionBaseChunks[r * 2 + 1] = 0;
          }
        }

        result.columnInfos.push_back(info);

        // 為每個需要生成的 Section 創建任務
        for (uint32_t sectionIdx = 0; sectionIdx < 24; sectionIdx++)
        {
          if (!(sectionMask & (1u << sectionIdx)))
            continue;

          SectionDensityTask dTask;
          dTask.columnIdx = static_cast<uint32_t>(i);
          dTask.sectionY = sectionIdx;
          dTask.densityOutputOffset = currentDensityOffset;
          dTask.blockCount = totalPointsPerSection; // 採樣點數，不是方塊數
          dTask.sectionWorldX = col.chunkX * 16;
          dTask.sectionWorldY = m_config.minWorldY + static_cast<int32_t>(sectionIdx * 16);
          dTask.sectionWorldZ = col.chunkZ * 16;

          result.densityTasks.push_back(dTask);

          currentDensityOffset += totalPointsPerSection;
          result.densityPrefixSum.push_back(currentDensityOffset);
        }
      }

      // 重命名: totalBlocks 改為 totalSamplingPoints
      result.totalBlocks = currentDensityOffset; // 注意: 這裡實際是 totalSamplingPoints
      result.sectionCount = static_cast<uint32_t>(result.densityTasks.size());

      // 計算 Density Dispatch 參數
      result.densityDispatch.computeFromTotalItems(result.totalBlocks, PHASE2_DENSITY_LOCAL_SIZE);

      // ========================================================================
      // Aquifer Grid 佈局預計算 (為 Phase 3 提供偏移量)
      // ========================================================================
      // 計算每個 Column 的 Aquifer Grid 參數，與 Phase 2.5 保持一致
      // 原版 gridY(y) = floorDiv(y + 1, 12) (SAMPLE_OFFSET_Y = 1)
      constexpr int SAMPLE_OFFSET_Y = 1;
      auto gridY = [](int y) -> int
      {
        int adjusted = y + SAMPLE_OFFSET_Y;
        return (adjusted >= 0) ? (adjusted / AQUIFER_Y_SPACING)
                               : ((adjusted - AQUIFER_Y_SPACING + 1) / AQUIFER_Y_SPACING);
      };

      // 存儲每個 Column 的 Aquifer Grid 信息
      struct ColumnAquiferInfo
      {
        uint32_t gridOutputOffset;
        int32_t minGridY;
        int32_t maxGridY;
        uint32_t gridSizeY;
      };
      std::vector<ColumnAquiferInfo> columnAquiferInfos(columnCount);

      uint32_t currentAquiferGridOffset = 0;
      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        uint32_t sectionMask = col.getReadySectionMask();

        if (sectionMask == 0)
        {
          columnAquiferInfos[i] = {0, 0, 0, 0};
          continue;
        }

        // 計算 Section Y 區間
        int minSectionY = -1, maxSectionY = -1;
        for (int s = 0; s < 24; s++)
        {
          if (sectionMask & (1u << s))
          {
            if (minSectionY < 0)
              minSectionY = s;
            maxSectionY = s;
          }
        }

        // 計算方塊 Y 區間
        int minBlockY = m_config.minWorldY + minSectionY * 16;
        int maxBlockY = m_config.minWorldY + (maxSectionY + 1) * 16;

        // 計算網格 Y 區間 (與 AquiferGridGpuExecutor::buildTasks 一致)
        int minGridY = gridY(minBlockY + 1) - 1;
        int maxGridY = gridY(maxBlockY + 1) + 1;
        int gridSizeY = maxGridY - minGridY + 1;

        // 網格 X/Z 範圍固定為 3×3
        constexpr int gridSizeX = 3;
        constexpr int gridSizeZ = 3;
        uint32_t gridPointCount = static_cast<uint32_t>(gridSizeX * gridSizeY * gridSizeZ);

        columnAquiferInfos[i] = {
            currentAquiferGridOffset,
            minGridY,
            maxGridY,
            static_cast<uint32_t>(gridSizeY)};
        currentAquiferGridOffset += gridPointCount;
      }

      // ========================================================================
      // Phase 3: 構建 SectionBlockTask
      // 每個 Section 生成 4096 個方塊
      // ========================================================================
      result.blockGenTasks.reserve(result.densityTasks.size());
      result.blockGenPrefixSum.reserve(result.densityTasks.size() + 1);
      result.blockGenPrefixSum.push_back(0);

      uint32_t currentBlockOffset = 0;
      uint32_t phase3TaskIdx = 0;

      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        const auto &interpTask = result.interpTasks[i];
        const auto &aquiferInfo = columnAquiferInfos[i];
        uint32_t sectionMask = col.getReadySectionMask();

        // 為每個需要生成的 Section 創建 Phase 3 任務
        for (uint32_t sectionIdx = 0; sectionIdx < 24; sectionIdx++)
        {
          if (!(sectionMask & (1u << sectionIdx)))
            continue;

          SectionBlockTask bTask;

          // 基本信息
          bTask.columnIdx = static_cast<uint32_t>(i);
          bTask.sectionY = sectionIdx;
          // densitySampleOffset: 對應 Phase 2 輸出的偏移
          // 需要從 densityTasks 中查找
          bTask.densitySampleOffset = 0;                    // 稍後計算
          bTask.blockOutputOffset = currentBlockOffset / 2; // packed 格式，每 2 blocks 一個 uint32

          // 世界坐標
          bTask.sectionWorldX = col.chunkX * 16;
          bTask.sectionWorldY = m_config.minWorldY + static_cast<int32_t>(sectionIdx * 16);
          bTask.sectionWorldZ = col.chunkZ * 16;
          bTask.taskType = 0;

          // 世界參數
          bTask.seaLevel = m_config.seaLevel;
          bTask.minWorldY = m_config.minWorldY;
          bTask.maxWorldY = m_config.maxWorldY;
          bTask.coarseSurfaceY = 64; // TODO: 從 VE 數據獲取

          // Aquifer Grid 訪問參數 (從預計算的佈局獲取)
          bTask.aquiferGridBaseOffset = aquiferInfo.gridOutputOffset;
          bTask.aquiferGridMinY = aquiferInfo.minGridY;
          bTask.aquiferGridMaxY = aquiferInfo.maxGridY;
          bTask.aquiferGridSizeY = aquiferInfo.gridSizeY;

          // 注意: RegionSlotParams 現在通過 columnIdx 從 ColumnInfo SSBO 讀取
          // 不再在 task 中重複存儲

          result.blockGenTasks.push_back(bTask);

          currentBlockOffset += BLOCKS_PER_SECTION;
          result.blockGenPrefixSum.push_back(currentBlockOffset);
          phase3TaskIdx++;
        }
      }

      // 回填 densitySampleOffset (需要與 Phase 2 任務對應)
      // Phase 2 和 Phase 3 的任務順序相同，可以直接使用索引對應
      for (size_t t = 0; t < result.blockGenTasks.size() && t < result.densityTasks.size(); t++)
      {
        result.blockGenTasks[t].densitySampleOffset = result.densityTasks[t].densityOutputOffset;
      }

      result.totalBlockGenBlocks = currentBlockOffset;

      // 計算 Block Generation Dispatch 參數
      result.blockGenDispatch.computeFromTotalItems(result.totalBlockGenBlocks, PHASE3_BLOCK_GEN_LOCAL_SIZE);

      result.success = true;
      return result;
    }

  } // namespace gpu
} // namespace crust
