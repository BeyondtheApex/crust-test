/**
 * Crust API 实现 - Chunk/Column 管理
 * 
 * 保留 Chunk/Column 级别的 API（通过 worldId 获取 Column）
 * Section 级别的 API 已移至 api_column.cpp（通过 Column 指针访问）
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/GlobalStats.h"

using namespace crust;

// ============================================================================
// Chunk 生命周期管理
// ============================================================================

CRUST_API void crust_unloadChunk(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->unloadChunk(cx, cz);
}

// 外部声明（实现在 api_region_manager_v4.cpp）
extern "C" bool crust_saveChunk(int managerId, int worldId, int chunkX, int chunkZ);

/**
 * 保存并卸载区块
 */
CRUST_API void crust_saveAndUnloadChunk(int managerId, int worldId, int cx, int cz) {
    crust_saveChunk(managerId, worldId, cx, cz);
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->unloadChunk(cx, cz);
}

// ============================================================================
// ChunkColumn 直接内存访问 API (FFM 优化)
// ============================================================================

/**
 * 获取 ChunkColumn 对象的内存地址
 */
CRUST_API uint64_t crust_getChunkColumnAddress(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    return reinterpret_cast<uint64_t>(column);
}

/**
 * 获取或创建 ChunkColumn 对象的内存地址
 */
CRUST_API uint64_t crust_getOrCreateChunkColumnAddress(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getOrCreateColumn(chunkX, chunkZ);
    return reinterpret_cast<uint64_t>(column);
}

// ============================================================================
// Chunk 批量操作 API
// ============================================================================

/**
 * 确保 Column 存在，并返回所有 Section 指针
 */
CRUST_API int crust_ensureColumnAndGetSections(
    int worldId, int cx, int cz,
    int minSectionY, int sectionCount,
    void** outSectionPtrs) {
    
    if (!outSectionPtrs || sectionCount <= 0) return -1;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return -1;
    
    bool existedBefore = (world->getColumn(cx, cz) != nullptr);
    
    ChunkColumn* column = world->getOrCreateColumn(cx, cz);
    if (!column) return -1;
    
    for (int i = 0; i < sectionCount; i++) {
        int sy = minSectionY + i;
        Section* section = column->getSection(sy);
        
        if (!section) {
            auto [newSection, handle] = Section::createWithHandle(world->getContext().getSectionPool());
            column->setSectionByHandle(sy, newSection, handle);
            section = newSection;
        }
        
        outSectionPtrs[i] = section;
    }
    
    return existedBefore ? 1 : 0;
}

/**
 * 检查 Chunk 是否有任何 Section 需要保存
 */
CRUST_API int crust_chunkHasUnsavedSections(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section && section->isUnsaved()) {
            return 1;
        }
    }
    return 0;
}

/**
 * 清除 Chunk 所有 Section 的 unsaved 标志
 */
CRUST_API void crust_clearChunkUnsavedFlags(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section) {
            section->clearFlag(Section::FLAG_UNSAVED);
        }
    }
}

/**
 * 标记 Chunk 已修改（在最小 Section 上设置 FLAG_UNSAVED）
 */
CRUST_API void crust_markChunkUnsaved(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    Section* section = column->getSection(ChunkColumn::MIN_SECTION_Y);
    if (section) {
        section->setFlag(Section::FLAG_UNSAVED);
    }
}

// ============================================================================
// Phase A 元数据管理
// ============================================================================

CRUST_API int crust_isPhaseAComputed(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->isPhaseAComputed() ? 1 : 0;
}

CRUST_API void crust_setSurfaceSectionY(int worldId, int cx, int cz, 
                                         int localX, int localZ, int8_t sectionY) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->setSurfaceSectionY(localX, localZ, sectionY);
}

CRUST_API int8_t crust_getSurfaceSectionY(int worldId, int cx, int cz, 
                                           int localX, int localZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->getSurfaceSectionY(localX, localZ);
}

CRUST_API int8_t* crust_getSurfaceSectionYArray(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return nullptr;
    
    return column->getSurfaceSectionYArray();
}

CRUST_API void crust_setPhaseAComputed(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->setPhaseAComputed(0, 0);
}

CRUST_API void crust_resetGenerationState(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->resetGenerationState();
}

// ============================================================================
// Section 生成状态 API (通过 worldId)
// ============================================================================

CRUST_API void crust_setNeedsGeneration(int worldId, int sx, int sy, int sz, int needsGeneration) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return;
    
    column->setNeedsGeneration(sy, needsGeneration != 0);
}

CRUST_API int crust_needsGeneration(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return 0;
    
    return column->needsGeneration(sy) ? 1 : 0;
}

CRUST_API void crust_markSectionCompleted(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return;
    
    column->markSectionCompleted(sy);
}

CRUST_API int crust_isSectionCompleted(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return 0;
    
    return column->isSectionCompleted(sy) ? 1 : 0;
}

CRUST_API int crust_isColumnFullyGenerated(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->isColumnFullyGenerated() ? 1 : 0;
}

// ============================================================================
// nonEmptyMask 同步 API
// ============================================================================

CRUST_API void crust_syncNonEmptyMask(int worldId, int sx, int sy, int sz, int isNonEmpty) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return;
    
    column->updateNonEmptyStatus(sy, isNonEmpty != 0);
}

CRUST_API void crust_updateCountersAndMask(int worldId, int sx, int sy, int sz, 
                                            uint16_t oldId, uint16_t newId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return;
    
    uint16_t oldCount = section->getNonEmptyCount();
    section->updateCounters(oldId, newId);
    uint16_t newCount = section->getNonEmptyCount();
    
    bool wasNonEmpty = (oldCount > 0);
    bool isNonEmpty = (newCount > 0);
    
    if (wasNonEmpty != isNonEmpty) {
        ChunkColumn* column = world->getColumn(sx, sz);
        if (column) {
            column->updateNonEmptyStatus(sy, isNonEmpty);
        }
    }
}

// ============================================================================
// Section 指针直接访问 API (无需 worldId, 用于计数器)
// ============================================================================

CRUST_API uint16_t crust_getNonEmptyCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getNonEmptyCount();
}

CRUST_API uint16_t crust_getTickingCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getTickingCount();
}

CRUST_API uint16_t crust_getFluidCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getFluidCount();
}

