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
 * Aquifer 邻居依赖
 * =============================================================================
 * 
 * 对于 Chunk (cx, cz), Aquifer 需要访问:
 *   dx ∈ [-3, +1], dz ∈ [-1, +1]
 * 
 * 这跨越最多 4 个 Region (2×2 Region 网格):
 * - 如果 Chunk 在 Region 的 localX=0: 需要左边 Region
 * - 如果 Chunk 在 Region 的 localZ=0 或 2: 需要上/下 Region
 * 
 * 保守估计: Section 生成前确保 [regionX-1, regionX] × [regionZ-1, regionZ]
 * 共 4 个 Region 已就绪
 * 
 * =============================================================================
 */

#ifndef CRUST_SECTION_SCHEDULING_HELPER_H
#define CRUST_SECTION_SCHEDULING_HELPER_H

#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include <array>
#include <vector>

namespace crust {
namespace gpu {

// ============================================================================
// 常量
// ============================================================================

/// Section 生成最多需要的 Region 数量 (2×2 = 4)
constexpr uint32_t MAX_REGIONS_PER_SECTION = 4;

// ============================================================================
// 辅助结构
// ============================================================================

/**
 * @struct SectionRegionDependency
 * @brief Section 生成所需的 Region 依赖信息
 */
struct SectionRegionDependency {
    /// Section 所属 Chunk 坐标
    int32_t chunkX;
    int32_t chunkZ;
    int32_t sectionY;
    
    /// 所需的 Region 列表 (最多 4 个)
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
class SectionSchedulingHelper {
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
        const GpuRegionCache2DPool* pool
    );
    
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
        const int32_t* sections, size_t sectionCount,
        const GpuRegionCache2DPool* pool,
        std::vector<RegionPos>& outMissingRegions,
        std::vector<SectionRegionDependency>& outDependencies
    );
    
    /**
     * 构建 VE 请求以计算缺失的 Region
     * 
     * @param missingRegions 缺失的 Region 列表
     * @param pool Region Pool (用于分配 Slot)
     * @param outRequests 输出: VE 请求数组
     * @return 分配成功返回 true
     */
    static bool buildVERequests(
        const std::vector<RegionPos>& missingRegions,
        GpuRegionCache2DPool* pool,
        std::vector<VerticalExistenceRequest>& outRequests
    );
    
    /**
     * 检查所有依赖是否已就绪，并填充 Region Slot
     * 
     * @param dependencies 依赖数组
     * @param pool Region Pool
     * @return 所有依赖都已就绪返回 true
     */
    static bool checkAndFillSlots(
        std::vector<SectionRegionDependency>& dependencies,
        const GpuRegionCache2DPool* pool
    );
    
private:
    /**
     * 计算 Chunk 需要的 Region 列表
     * 
     * 对于 Aquifer dx∈[-3,+1], dz∈[-1,+1]:
     * - 需要覆盖 Chunk [cx-3, cx+1] × [cz-1, cz+1]
     * - 转换为 Region: [regionX-1, regionX] × [regionZ-1, regionZ]
     *   (保守估计，实际某些 Chunk 可能只需 1-2 个 Region)
     */
    static void computeRequiredRegions(
        int32_t chunkX, int32_t chunkZ,
        RegionPos* outRegions, uint32_t& outCount
    );
};

// ============================================================================
// Section Params Builder
// ============================================================================

/**
 * @struct SectionRegionParams
 * @brief 传递给 Section Shader 的 Region 信息
 * 
 * 与 region_cache2d_glsl.h 中的 SectionRegionParams 对应
 */
struct SectionRegionParams {
    int32_t currentChunkX;  ///< 当前 Section 所属 Chunk X
    int32_t currentChunkZ;  ///< 当前 Section 所属 Chunk Z
    
    /// 4 个 Region Slot 索引 (REGION_INVALID_SLOT = 不需要)
    /// 布局: [regionX-1,regionZ-1], [regionX,regionZ-1], [regionX-1,regionZ], [regionX,regionZ]
    std::array<int32_t, 4> regionSlots;
    
    /// 4 个 Region 基准 Chunk 坐标 (方便 Shader 计算)
    std::array<int32_t, 4> regionBaseChunkX;
    std::array<int32_t, 4> regionBaseChunkZ;
};

/**
 * @brief 从依赖信息构建 Section Region Params
 */
inline SectionRegionParams buildSectionRegionParams(
    const SectionRegionDependency& dep
) {
    SectionRegionParams params;
    params.currentChunkX = dep.chunkX;
    params.currentChunkZ = dep.chunkZ;
    
    // 初始化为无效
    for (int i = 0; i < 4; i++) {
        params.regionSlots[i] = -1;
        params.regionBaseChunkX[i] = 0;
        params.regionBaseChunkZ[i] = 0;
    }
    
    // 当前 Chunk 的 Region
    RegionPos currentRegion = RegionPos::fromChunk(dep.chunkX, dep.chunkZ);
    
    // 填充 4 个 Region 槽位
    // 布局: [rX-1,rZ-1], [rX,rZ-1], [rX-1,rZ], [rX,rZ]
    for (uint32_t i = 0; i < dep.regionCount; i++) {
        const RegionPos& rp = dep.requiredRegions[i];
        int32_t slot = static_cast<int32_t>(dep.regionSlots[i]);
        
        // 确定这个 Region 在 2×2 网格中的位置
        int dx = rp.x - (currentRegion.x - 1);  // 0 或 1
        int dz = rp.z - (currentRegion.z - 1);  // 0 或 1
        
        if (dx >= 0 && dx <= 1 && dz >= 0 && dz <= 1) {
            int idx = dz * 2 + dx;
            params.regionSlots[idx] = slot;
            params.regionBaseChunkX[idx] = rp.baseChunkX();
            params.regionBaseChunkZ[idx] = rp.baseChunkZ();
        }
    }
    
    return params;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_SCHEDULING_HELPER_H
