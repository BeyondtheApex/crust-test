/**
 * SectionDependency - Section 粒度地形生成依赖系统实现
 */

#include "generation/SectionDependency.h"
#include "world/World.h"
#include "world/ChunkColumn.h"

namespace crust {

// ============================================================================
// 依赖规则表定义
// ============================================================================

/**
 * 预定义的 Section 依赖规则
 * 
 * 格式: { targetStatus, requiredStatus, hRadius, vUp, vDown, selfOnly }
 */
const std::array<SectionDependencyRule, SectionDependencyTable::STATUS_COUNT> 
    SectionDependencyTable::rules_ = {{
    // EMPTY (0) - 初始状态，无依赖
    { GenerationStatus::EMPTY, GenerationStatus::EMPTY, 0, 0, 0, true },
    
    // STRUCTURE_STARTS (1) - 结构起点生成，无邻居依赖
    { GenerationStatus::STRUCTURE_STARTS, GenerationStatus::EMPTY, 0, 0, 0, true },
    
    // STRUCTURE_REFERENCES (2) - 引用周围结构，需要水平邻居的 STRUCTURE_STARTS
    { GenerationStatus::STRUCTURE_REFERENCES, GenerationStatus::STRUCTURE_STARTS, 1, 0, 0, false },
    
    // BIOMES (3) - 生物群系分配，无邻居依赖
    { GenerationStatus::BIOMES, GenerationStatus::STRUCTURE_STARTS, 0, 0, 0, true },
    
    // NOISE (4) - 噪声地形，需要 3D 邻居的 BIOMES
    { GenerationStatus::NOISE, GenerationStatus::BIOMES, 1, 1, 1, false },
    
    // SURFACE (5) - 表面生成，使用 Phase A 元数据，无邻居依赖
    { GenerationStatus::SURFACE, GenerationStatus::NOISE, 0, 0, 0, true },
    
    // CARVERS (6) - 洞穴雕刻，需要较大的 Y 范围
    { GenerationStatus::CARVERS, GenerationStatus::NOISE, 1, 2, 2, false },
    
    // FEATURES (7) - 特征生成，需要 3D 邻居的 SURFACE
    { GenerationStatus::FEATURES, GenerationStatus::SURFACE, 1, 1, 1, false },
    
    // INITIALIZE_LIGHT (8) - 光照初始化，无邻居依赖
    { GenerationStatus::INITIALIZE_LIGHT, GenerationStatus::FEATURES, 0, 0, 0, true },
    
    // LIGHT (9) - 光照传播，需要 3D 邻居的 INITIALIZE_LIGHT
    { GenerationStatus::LIGHT, GenerationStatus::INITIALIZE_LIGHT, 1, 1, 1, false },
    
    // SPAWN (10) - 生物生成，无邻居依赖
    { GenerationStatus::SPAWN, GenerationStatus::LIGHT, 0, 0, 0, true },
    
    // FULL (11) - 完成，无邻居依赖
    { GenerationStatus::FULL, GenerationStatus::SPAWN, 0, 0, 0, true }
}};

const SectionDependencyRule& SectionDependencyTable::getRule(GenerationStatus status) {
    int index = static_cast<int>(status);
    if (index < 0 || index >= STATUS_COUNT) {
        return rules_[0];  // 返回 EMPTY 规则作为默认
    }
    return rules_[index];
}

const std::array<SectionDependencyRule, SectionDependencyTable::STATUS_COUNT>& 
    SectionDependencyTable::getRules() {
    return rules_;
}

// ============================================================================
// 依赖检查器实现 (带列缓存优化)
// ============================================================================

/**
 * 列缓存结构 - 避免重复的 HashMap 查找
 * 
 * 对于 horizontalRadius = 1 的情况，缓存 3x3 = 9 个 ChunkColumn
 * 对于 horizontalRadius = 2 的情况 (CARVERS)，缓存 5x5 = 25 个 ChunkColumn
 */
static constexpr int MAX_CACHE_DIM = 5;  // 最大缓存维度 (支持 radius=2)

struct ColumnCache {
    ChunkColumn* columns[MAX_CACHE_DIM][MAX_CACHE_DIM];  // [dz+2][dx+2]
    int centerX, centerZ;
    int radius;
    
    void init(World* world, int cx, int cz, int hRadius) {
        centerX = cx;
        centerZ = cz;
        radius = hRadius;
        
        // 清零
        std::memset(columns, 0, sizeof(columns));
        
        // 预取所有需要的列
        for (int dz = -hRadius; dz <= hRadius; ++dz) {
            for (int dx = -hRadius; dx <= hRadius; ++dx) {
                int idx_x = dx + 2;  // 偏移到 [0, 4] 范围
                int idx_z = dz + 2;
                columns[idx_z][idx_x] = world->getColumn(cx + dx, cz + dz);
            }
        }
    }
    
    ChunkColumn* get(int dx, int dz) const {
        int idx_x = dx + 2;
        int idx_z = dz + 2;
        if (idx_x < 0 || idx_x >= MAX_CACHE_DIM || idx_z < 0 || idx_z >= MAX_CACHE_DIM) {
            return nullptr;
        }
        return columns[idx_z][idx_x];
    }
};

bool SectionDependencyChecker::checkNeighborStatus(World* world, int sx, int sy, int sz,
                                                    GenerationStatus requiredStatus) {
    // 注意：此方法仅用于单次检查，批量检查应使用 ColumnCache
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) {
        return false;
    }
    return column->hasSectionReachedStatus(sy, requiredStatus);
}

bool SectionDependencyChecker::canAdvanceToStatus(World* world, int sx, int sy, int sz,
                                                   GenerationStatus targetStatus) {
    if (!world) return false;
    
    const SectionDependencyRule& rule = SectionDependencyTable::getRule(targetStatus);
    
    if (rule.selfOnly) {
        return true;
    }
    
    // 使用列缓存优化
    ColumnCache cache;
    cache.init(world, sx, sz, rule.horizontalRadius);
    
    // 遍历 3D 邻居范围
    for (int dx = -rule.horizontalRadius; dx <= rule.horizontalRadius; ++dx) {
        for (int dz = -rule.horizontalRadius; dz <= rule.horizontalRadius; ++dz) {
            // 从缓存获取 ChunkColumn
            ChunkColumn* column = cache.get(dx, dz);
            
            for (int dy = -rule.verticalRadiusDown; dy <= rule.verticalRadiusUp; ++dy) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                
                int ny = sy + dy;
                
                // 检查状态
                if (!column || !column->hasSectionReachedStatus(ny, rule.requiredStatus)) {
                    return false;
                }
            }
        }
    }
    
    return true;
}

int SectionDependencyChecker::getBlockingDependencies(World* world, int sx, int sy, int sz,
                                                       GenerationStatus targetStatus,
                                                       int32_t* outBlockers, int outMaxCount) {
    if (!world || !outBlockers || outMaxCount <= 0) return 0;
    
    const SectionDependencyRule& rule = SectionDependencyTable::getRule(targetStatus);
    
    if (rule.selfOnly) {
        return 0;
    }
    
    // 使用列缓存
    ColumnCache cache;
    cache.init(world, sx, sz, rule.horizontalRadius);
    
    int count = 0;
    
    for (int dx = -rule.horizontalRadius; dx <= rule.horizontalRadius && count < outMaxCount; ++dx) {
        for (int dz = -rule.horizontalRadius; dz <= rule.horizontalRadius && count < outMaxCount; ++dz) {
            ChunkColumn* column = cache.get(dx, dz);
            
            for (int dy = -rule.verticalRadiusDown; dy <= rule.verticalRadiusUp && count < outMaxCount; ++dy) {
                if (dx == 0 && dy == 0 && dz == 0) continue;
                
                int nx = sx + dx;
                int ny = sy + dy;
                int nz = sz + dz;
                
                if (!column || !column->hasSectionReachedStatus(ny, rule.requiredStatus)) {
                    outBlockers[count * 3] = nx;
                    outBlockers[count * 3 + 1] = ny;
                    outBlockers[count * 3 + 2] = nz;
                    ++count;
                }
            }
        }
    }
    
    return count;
}

void SectionDependencyChecker::getAdvanceableSections(World* world, int cx, int cz,
                                                        GenerationStatus targetStatus,
                                                        uint64_t* outMask) {
    if (!world || !outMask) return;
    
    for (int i = 0; i < 4; ++i) {
        outMask[i] = 0;
    }
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    const SectionDependencyRule& rule = SectionDependencyTable::getRule(targetStatus);
    
    // 预取周围列（整列检查共享缓存）
    ColumnCache cache;
    if (!rule.selfOnly) {
        cache.init(world, cx, cz, rule.horizontalRadius);
    }
    
    // 遍历所有 Section Y
    for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        if (!column->hasSection(sy)) continue;
        if (!column->needsGeneration(sy)) continue;
        
        GenerationStatus currentStatus = column->getSectionGenerationStatus(sy);
        if (currentStatus >= targetStatus) continue;
        
        // 使用缓存检查依赖
        bool canAdvance = true;
        
        if (!rule.selfOnly) {
            for (int dx = -rule.horizontalRadius; dx <= rule.horizontalRadius && canAdvance; ++dx) {
                for (int dz = -rule.horizontalRadius; dz <= rule.horizontalRadius && canAdvance; ++dz) {
                    ChunkColumn* neighborColumn = cache.get(dx, dz);
                    
                    for (int dy = -rule.verticalRadiusDown; dy <= rule.verticalRadiusUp && canAdvance; ++dy) {
                        if (dx == 0 && dy == 0 && dz == 0) continue;
                        
                        int ny = sy + dy;
                        
                        if (!neighborColumn || !neighborColumn->hasSectionReachedStatus(ny, rule.requiredStatus)) {
                            canAdvance = false;
                        }
                    }
                }
            }
        }
        
        if (canAdvance) {
            int idx = sy + ChunkColumn::Y_OFFSET;
            outMask[idx >> 6] |= (1ULL << (idx & 63));
        }
    }
}

} // namespace crust
