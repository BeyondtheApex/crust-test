/**
 * Entity API 实现
 * 
 * 使用统一的 UnifiedComplexData 系统
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionEntityData.h"
#include <algorithm>

using namespace crust;

// 获取 Section 的 Entity 数据，如果不存在则创建
static SectionEntityData* getOrCreateEntityData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getOrCreateEntityData();
}

// 获取 Section 的 Entity 数据（只读，不创建）
static SectionEntityData* getEntityData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getEntityData();
}

// ============================================================================
// C API 实现
// ============================================================================

extern "C" {

CRUST_API uint32_t crust_getOrCreateEntityData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return INVALID_COMPLEX_ID;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return INVALID_COMPLEX_ID;
    
    section->getOrCreateEntityData();
    return section->getUnifiedComplexId();
}

CRUST_API int crust_getEntityCount(int worldId, int sx, int sy, int sz) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    return data->getCount();
}

CRUST_API int crust_addEntity(int worldId, int sx, int sy, int sz,
                              uint64_t uuidHigh, uint8_t typeId,
                              const void* nbtData, int nbtSize) {
    auto* data = getOrCreateEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->addEntity(uuidHigh, typeId, nbtData, 
                           static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API int crust_updateEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh,
                                  const void* nbtData, int nbtSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->updateEntity(uuidHigh, nbtData, 
                               static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API int crust_removeEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeEntity(uuidHigh) ? 1 : 0;
}

CRUST_API int crust_hasEntity(int worldId, int sx, int sy, int sz,
                              uint64_t uuidHigh) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->hasEntity(uuidHigh) ? 1 : 0;
}

CRUST_API const void* crust_getEntityNbt(int worldId, int sx, int sy, int sz,
                                          uint64_t uuidHigh, int* outSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* nbt = data->getEntityNbt(uuidHigh, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return nbt;
}

CRUST_API int crust_enumerateEntities(int worldId, int sx, int sy, int sz,
                                       CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    std::vector<EntityIndex> indices(maxCount);
    int count = data->enumerateEntities(indices.data(), maxCount);
    
    for (int i = 0; i < count; ++i) {
        outEntries[i].uuidHigh = indices[i].uuid_high;
        outEntries[i].typeId = indices[i].type_id;
        outEntries[i].flags = indices[i].flags;
        outEntries[i].reserved = 0;
        
        // 获取 NBT 数据指针
        uint32_t nbtSize = 0;
        const void* nbtData = data->getEntityNbtAt(i, &nbtSize);
        outEntries[i].nbtSize = static_cast<int32_t>(nbtSize);
        outEntries[i].nbtData = nbtData;
    }
    
    return count;
}

CRUST_API int crust_enumerateEntitiesByType(int worldId, int sx, int sy, int sz,
                                             uint8_t typeId,
                                             CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    std::vector<EntityIndex> indices(maxCount);
    int count = data->enumerateEntitiesByType(typeId, indices.data(), maxCount);
    
    for (int i = 0; i < count; ++i) {
        outEntries[i].uuidHigh = indices[i].uuid_high;
        outEntries[i].typeId = indices[i].type_id;
        outEntries[i].flags = indices[i].flags;
        outEntries[i].reserved = 0;
        outEntries[i].nbtSize = indices[i].nbt_size;
        outEntries[i].nbtData = nullptr;  // 需要单独获取
    }
    
    return count;
}

CRUST_API void* crust_allocEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
    auto* data = getOrCreateEntityData(worldId, sx, sy, sz);
    if (!data) return nullptr;
    
    return data->allocateScratchpad(static_cast<uint32_t>(size));
}

CRUST_API int crust_commitEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh, uint8_t typeId, int actualSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->commitScratchpad(uuidHigh, typeId, 
                                   static_cast<uint32_t>(actualSize)) ? 1 : 0;
}

CRUST_API void crust_discardEntityScratchpad(int worldId, int sx, int sy, int sz) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (data) {
        data->discardScratchpad();
    }
}

CRUST_API void crust_clearEntities(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return;
    
    // 清除统一复杂数据中的 Entity 部分
    UnifiedComplexData* complex = section->getComplexData();
    if (complex) {
        complex->clearEntityData();
    }
}

// ============================================================================
// Chunk 级别聚合 API
// ============================================================================

CRUST_API int crust_getChunkEntityCount(int worldId, int cx, int cz) {
    int total = 0;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section) {
            SectionEntityData* data = section->getEntityData();
            if (data) {
                total += data->getCount();
            }
        }
    }
    
    return total;
}

CRUST_API int crust_enumerateChunkEntities(int worldId, int cx, int cz,
                                            CrustEntityInfo* outEntries, int maxCount) {
    if (!outEntries || maxCount <= 0) return 0;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    int total = 0;
    std::vector<EntityIndex> indices(64);
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y && total < maxCount; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        
        SectionEntityData* data = section->getEntityData();
        if (!data) continue;
        
        int remaining = maxCount - total;
        int count = data->enumerateEntities(indices.data(), std::min(remaining, 64));
        
        for (int i = 0; i < count && total < maxCount; ++i) {
            outEntries[total].uuidHigh = indices[i].uuid_high;
            outEntries[total].typeId = indices[i].type_id;
            outEntries[total].flags = indices[i].flags;
            outEntries[total].reserved = 0;
            
            uint32_t nbtSize = 0;
            const void* nbtData = data->getEntityNbtAt(i, &nbtSize);
            outEntries[total].nbtSize = static_cast<int32_t>(nbtSize);
            outEntries[total].nbtData = nbtData;
            total++;
        }
    }
    
    return total;
}

} // extern "C"