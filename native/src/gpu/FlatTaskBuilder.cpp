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

        // 計算 Region 信息
        uint32_t regionSlotIndex = 0;
        uint32_t chunkLocalIdx = 0;

        if (regionCache2dPool && regionCache2dPool->isInitialized())
        {
          regionSlotIndex = regionCache2dPool->getSlotFromChunk(col.chunkX, col.chunkZ);

          int regionX = (col.chunkX >= 0) ? col.chunkX / REGION_SIZE
                                          : (col.chunkX - REGION_SIZE + 1) / REGION_SIZE;
          int regionZ = (col.chunkZ >= 0) ? col.chunkZ / REGION_SIZE
                                          : (col.chunkZ - REGION_SIZE + 1) / REGION_SIZE;
          int localX = col.chunkX - regionX * REGION_SIZE;
          int localZ = col.chunkZ - regionZ * REGION_SIZE;
          chunkLocalIdx = static_cast<uint32_t>(localZ * REGION_SIZE + localX);
        }

        // 構建任務
        ColumnInterpTask task;
        task.columnIdx = static_cast<uint32_t>(i);
        task.regionSlotIndex = regionSlotIndex;
        task.chunkLocalIdx = chunkLocalIdx;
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

        task.absFracX = absFracX;
        task.absFracY = absFracY;
        task.absFracZ = absFracZ;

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
        // Cache2D Pool 索引 (從 interpTask 複製)
        info.regionSlotIndex = interpTask.regionSlotIndex;
        info.chunkLocalIdx = interpTask.chunkLocalIdx;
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
        uint32_t sectionMask = col.getReadySectionMask();

        // 計算 Region 信息 (與 Phase 2 相同)
        int32_t regionSlots[4] = {-1, -1, -1, -1};
        int32_t regionBaseChunks[8] = {0};

        if (regionCache2dPool && regionCache2dPool->isInitialized())
        {
          // 獲取當前 Chunk 所在 Region 及其周圍 Regions 的 slot
          // Aquifer 需要 dx∈[-3,+1], dz∈[-1,+1] 範圍的 Chunks
          // 這意味著需要訪問最多 4 個 Regions

          // 計算當前 Chunk 所在的 Region
          int regionX = (col.chunkX >= 0) ? col.chunkX / REGION_SIZE
                                          : (col.chunkX - REGION_SIZE + 1) / REGION_SIZE;
          int regionZ = (col.chunkZ >= 0) ? col.chunkZ / REGION_SIZE
                                          : (col.chunkZ - REGION_SIZE + 1) / REGION_SIZE;

          // Region 偏移: 當前 Region 和相鄰 Regions
          // [0] = 當前 Region (dx=0, dz=0)
          // [1] = 左側 Region (dx=-1, dz=0) - 用於 dx∈[-3,-1] 的 Chunks
          // [2] = 上方 Region (dx=0, dz=-1) - 用於 dz=-1 的 Chunks
          // [3] = 左上 Region (dx=-1, dz=-1)
          const int regionOffsets[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};

          for (int r = 0; r < 4; r++)
          {
            int rx = regionX + regionOffsets[r][0];
            int rz = regionZ + regionOffsets[r][1];
            // 使用 RegionPos::fromRegion 構造 RegionPos
            RegionPos rp(rx, rz);
            regionSlots[r] = static_cast<int32_t>(regionCache2dPool->getSlot(rp));
            regionBaseChunks[r * 2] = rp.baseChunkX();
            regionBaseChunks[r * 2 + 1] = rp.baseChunkZ();
          }
        }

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

          // Chunk 坐標和索引
          bTask.currentChunkX = col.chunkX;
          bTask.currentChunkZ = col.chunkZ;
          bTask.sectionIndex = phase3TaskIdx;
          bTask.columnSlotIdx = static_cast<uint32_t>(i);

          // Region 信息
          std::memcpy(bTask.regionSlots, regionSlots, sizeof(regionSlots));
          std::memcpy(bTask.regionBaseChunks, regionBaseChunks, sizeof(regionBaseChunks));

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
