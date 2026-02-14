/**
 * @file SectionSchedulingHelper.h
 * @brief Section 生成调度辅助工具
 *
 * =============================================================================
 * 功能
 * =============================================================================
 *
 * 帮助调度层确保 Section 生成前所有依赖的 Region 数据已就绪:
 *
 * 1. **依赖计算**: 根据 Section 坐标计算需要的 Region Slot
 * 2. **VE 请求构建**: 生成 VE 批处理请求
 * 3. **就绪检查**: 检查所需 Region 是否已缓存
 *
 * =============================================================================
 * Aquifer 邻居依赖 (Phase 2.5)
 * =============================================================================
 *
 * 对于 Chunk (cx, cz), Aquifer 的 13 个采样点需要访问:
 *   dx ∈ [-3, +1], dz ∈ [-1, +1] (chunk 单位偏移)
 *
 * 经分析，这最多跨越 3×2 = 6 个 Region:
 * - X 方向: 始终需要 [rX-1, rX, rX+1] (3 个)
 * - Z 方向: 根据 localZ (= chunkZ mod 4) 动态选择:
 *   - localZ < 2: 需要 [rZ-1, rZ] (2 个)
 *   - localZ >= 2: 需要 [rZ, rZ+1] (2 个)
 *
 * =============================================================================
 */

#ifndef CRUST_SECTION_SCHEDULING_HELPER_H
#define CRUST_SECTION_SCHEDULING_HELPER_H

#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include <array>
#include <vector>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 常量
    // ============================================================================

    /// Section 生成最多需要的 Region 数量 (3×2 = 6)
    constexpr uint32_t MAX_REGIONS_PER_SECTION = 6;

    // ============================================================================
    // 辅助结构
    // ============================================================================

    /**
     * @struct SectionRegionDependency
     * @brief Section 生成所需的 Region 依赖信息
     *
     * 使用 3×2 Region 布局 (动态选择):
     *
     * 當 localZ < 2 (zOffsetBase = -1):
     *   [0] [1] [2]    (rX-1,rZ-1) (rX,rZ-1) (rX+1,rZ-1)
     *   [3] [4] [5]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
     *
     * 當 localZ >= 2 (zOffsetBase = 0):
     *   [0] [1] [2]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
     *   [3] [4] [5]    (rX-1,rZ+1) (rX,rZ+1) (rX+1,rZ+1)
     */
    struct SectionRegionDependency
    {
      /// Section 所属 Chunk 坐标
      int32_t chunkX;
      int32_t chunkZ;
      int32_t sectionY;

      /// Z 方向偏移基准 (-1 或 0)
      int32_t zOffsetBase;

      /// 所需的 Region 列表 (固定 6 个, 3×2 布局)
      std::array<RegionPos, MAX_REGIONS_PER_SECTION> requiredRegions;
      uint32_t regionCount;

      /// 对应的 Region Slot 索引 (REGION_INVALID_SLOT = 未分配)
      std::array<uint32_t, MAX_REGIONS_PER_SECTION> regionSlots;

      /// 是否所有 Region 都已就绪
      bool allReady;
    };

    // ============================================================================
    // 调度辅助类
    // ============================================================================

    /**
     * @class SectionSchedulingHelper
     * @brief Section 生成调度辅助
     */
    class SectionSchedulingHelper
    {
    public:
      /**
       * 计算 Section 生成所需的 Region 依赖
       *
       * @param chunkX Section 所属 Chunk X
       * @param chunkZ Section 所属 Chunk Z
       * @param sectionY Section Y
       * @param pool Region Pool (用于检查已缓存的 Region)
       * @return Region 依赖信息
       */
      static SectionRegionDependency computeDependency(
          int32_t chunkX, int32_t chunkZ, int32_t sectionY,
          const GpuRegionCache2DPool *pool);

      /**
       * 批量计算 Section 依赖并去重 Region
       *
       * @param sections Section 坐标数组 (x, y, z 交替)
       * @param sectionCount Section 数量
       * @param pool Region Pool
       * @param outMissingRegions 输出: 缺失的 Region 列表
       * @param outDependencies 输出: 每个 Section 的依赖信息
       */
      static void computeBatchDependencies(
          const int32_t *sections, size_t sectionCount,
          const GpuRegionCache2DPool *pool,
          std::vector<RegionPos> &outMissingRegions,
          std::vector<SectionRegionDependency> &outDependencies);

      /**
       * 构建 VE 请求以计算缺失的 Region
       *
       * @param missingRegions 缺失的 Region 列表
       * @param pool Region Pool (用于分配 Slot)
       * @param outRequests 输出: VE 请求数组
       * @return 分配成功返回 true
       */
      static bool buildVERequests(
          const std::vector<RegionPos> &missingRegions,
          GpuRegionCache2DPool *pool,
          std::vector<VerticalExistenceRequest> &outRequests);

      /**
       * 检查所有依赖是否已就绪，并填充 Region Slot
       *
       * @param dependencies 依赖数组
       * @param pool Region Pool
       * @return 所有依赖都已就绪返回 true
       */
      static bool checkAndFillSlots(
          std::vector<SectionRegionDependency> &dependencies,
          const GpuRegionCache2DPool *pool);

    private:
      /**
       * 计算 Chunk 需要的 Region 列表 (3×2 动态布局)
       *
       * 3×2 Region 动态布局基于 localZ 选择 Z 方向的两行。
       * 覆盖足以支持 Phase 2.5 (Aquifer Grid) 的 dx ∈ [-3, +1], dz ∈ [-1, +1] 需求。
       *
       * 当 localZ < 2 (zOffsetBase = -1):
       *   [0] [1] [2]    (rX-1,rZ-1) (rX,rZ-1) (rX+1,rZ-1)
       *   [3] [4] [5]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
       *
       * 当 localZ >= 2 (zOffsetBase = 0):
       *   [0] [1] [2]    (rX-1,rZ)   (rX,rZ)   (rX+1,rZ)
       *   [3] [4] [5]    (rX-1,rZ+1) (rX,rZ+1) (rX+1,rZ+1)
       *
       * @param chunkX 当前 Chunk X 坐标
       * @param chunkZ 当前 Chunk Z 坐标
       * @param outRegions 输出: Region 列表 (固定 6 个)
       * @param outCount 输出: Region 数量 (固定 6)
       */
      static void computeRequiredRegions(
          int32_t chunkX, int32_t chunkZ,
          RegionPos *outRegions, uint32_t &outCount);
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_SCHEDULING_HELPER_H