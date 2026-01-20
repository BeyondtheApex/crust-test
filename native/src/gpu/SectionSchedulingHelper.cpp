/**
 * @file SectionSchedulingHelper.cpp
 * @brief Section 生成调度辅助实现
 */

#include "gpu/SectionSchedulingHelper.h"
#include "gpu/GpuCommon.h"
#include <unordered_set>
#include <algorithm>

namespace crust {
namespace gpu {

// ============================================================================
// 依赖计算
// ============================================================================

void SectionSchedulingHelper::computeRequiredRegions(
    int32_t chunkX, int32_t chunkZ,
    RegionPos* outRegions, uint32_t& outCount
) {
    // 当前 Chunk 的 Region
    RegionPos currentRegion = RegionPos::fromChunk(chunkX, chunkZ);
    
    // Aquifer 需要 dx∈[-3,+1], dz∈[-1,+1]
    // 这意味着需要访问 Chunk [cx-3, cx+1] × [cz-1, cz+1]
    
    // 计算 localX, localZ (0-2)
    int32_t localX = floorMod(chunkX, REGION_SIZE);  // 0, 1, 2
    int32_t localZ = floorMod(chunkZ, REGION_SIZE);  // 0, 1, 2
    
    // 确定需要哪些 Region
    // 使用 set 去重
    std::unordered_set<uint64_t> regionSet;
    auto hashRegion = [](int32_t rx, int32_t rz) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(rx)) << 32) | 
               static_cast<uint64_t>(static_cast<uint32_t>(rz));
    };
    
    // 遍历 Aquifer 需要访问的所有 Chunk
    for (int32_t dz = -1; dz <= 1; dz++) {
        for (int32_t dx = -3; dx <= 1; dx++) {
            int32_t targetChunkX = chunkX + dx;
            int32_t targetChunkZ = chunkZ + dz;
            RegionPos targetRegion = RegionPos::fromChunk(targetChunkX, targetChunkZ);
            regionSet.insert(hashRegion(targetRegion.x, targetRegion.z));
        }
    }
    
    // 转换为数组
    outCount = 0;
    for (uint64_t hash : regionSet) {
        if (outCount >= MAX_REGIONS_PER_SECTION) break;
        
        int32_t rx = static_cast<int32_t>(hash >> 32);
        int32_t rz = static_cast<int32_t>(hash & 0xFFFFFFFF);
        outRegions[outCount++] = {rx, rz};
    }
}

SectionRegionDependency SectionSchedulingHelper::computeDependency(
    int32_t chunkX, int32_t chunkZ, int32_t sectionY,
    const GpuRegionCache2DPool* pool
) {
    SectionRegionDependency dep;
    dep.chunkX = chunkX;
    dep.chunkZ = chunkZ;
    dep.sectionY = sectionY;
    dep.regionCount = 0;
    dep.allReady = true;
    
    // 初始化槽位为无效
    for (uint32_t i = 0; i < MAX_REGIONS_PER_SECTION; i++) {
        dep.regionSlots[i] = REGION_INVALID_SLOT;
    }
    
    // 计算所需 Region
    computeRequiredRegions(chunkX, chunkZ, dep.requiredRegions.data(), dep.regionCount);
    
    // 检查每个 Region 是否已缓存
    if (pool) {
        for (uint32_t i = 0; i < dep.regionCount; i++) {
            uint32_t slot = pool->getSlot(dep.requiredRegions[i]);
            dep.regionSlots[i] = slot;
            if (slot == REGION_INVALID_SLOT) {
                dep.allReady = false;
            }
        }
    } else {
        dep.allReady = false;
    }
    
    return dep;
}

void SectionSchedulingHelper::computeBatchDependencies(
    const int32_t* sections, size_t sectionCount,
    const GpuRegionCache2DPool* pool,
    std::vector<RegionPos>& outMissingRegions,
    std::vector<SectionRegionDependency>& outDependencies
) {
    outDependencies.clear();
    outDependencies.reserve(sectionCount);
    
    // 收集所有缺失的 Region (去重)
    std::unordered_set<uint64_t> missingSet;
    auto hashRegion = [](const RegionPos& rp) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(rp.x)) << 32) | 
               static_cast<uint64_t>(static_cast<uint32_t>(rp.z));
    };
    
    for (size_t i = 0; i < sectionCount; i++) {
        int32_t chunkX = sections[i * 3];
        int32_t sectionY = sections[i * 3 + 1];
        int32_t chunkZ = sections[i * 3 + 2];
        
        SectionRegionDependency dep = computeDependency(chunkX, chunkZ, sectionY, pool);
        outDependencies.push_back(dep);
        
        // 收集缺失的 Region
        for (uint32_t j = 0; j < dep.regionCount; j++) {
            if (dep.regionSlots[j] == REGION_INVALID_SLOT) {
                missingSet.insert(hashRegion(dep.requiredRegions[j]));
            }
        }
    }
    
    // 转换为 vector
    outMissingRegions.clear();
    outMissingRegions.reserve(missingSet.size());
    for (uint64_t hash : missingSet) {
        RegionPos rp;
        rp.x = static_cast<int32_t>(hash >> 32);
        rp.z = static_cast<int32_t>(hash & 0xFFFFFFFF);
        outMissingRegions.push_back(rp);
    }
}

bool SectionSchedulingHelper::buildVERequests(
    const std::vector<RegionPos>& missingRegions,
    GpuRegionCache2DPool* pool,
    std::vector<VerticalExistenceRequest>& outRequests
) {
    if (!pool) return false;
    
    outRequests.clear();
    outRequests.reserve(missingRegions.size());
    
    for (const RegionPos& rp : missingRegions) {
        // 分配 Slot
        uint32_t slot = pool->allocateSlot(rp);
        if (slot == REGION_INVALID_SLOT) {
            GPU_LOG_WARN("[SectionSchedulingHelper] Failed to allocate slot for region (%d, %d)",
                         rp.x, rp.z);
            continue;  // 继续尝试其他 Region
        }
        
        // 构建 VE 请求
        VerticalExistenceRequest req;
        req.regionX = rp.x;
        req.regionZ = rp.z;
        req.regionSlot = static_cast<int32_t>(slot);
        
        // 初始化输出指针为 nullptr (调用者可以设置)
        for (int i = 0; i < VE_CHUNKS_PER_REGION; i++) {
            req.outputs[i] = nullptr;
        }
        
        outRequests.push_back(req);
    }
    
    return true;
}

bool SectionSchedulingHelper::checkAndFillSlots(
    std::vector<SectionRegionDependency>& dependencies,
    const GpuRegionCache2DPool* pool
) {
    if (!pool) return false;
    
    bool allReady = true;
    
    for (SectionRegionDependency& dep : dependencies) {
        dep.allReady = true;
        
        for (uint32_t i = 0; i < dep.regionCount; i++) {
            uint32_t slot = pool->getSlot(dep.requiredRegions[i]);
            dep.regionSlots[i] = slot;
            
            if (slot == REGION_INVALID_SLOT) {
                dep.allReady = false;
                allReady = false;
            }
        }
    }
    
    return allReady;
}

} // namespace gpu
} // namespace crust
