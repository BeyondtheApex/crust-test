/**
 * BlockEntity API 实现
 * 
 * 使用统一的 UnifiedComplexData 系统
 */

#include "crust_api.h"
#include "memory/SectionComplexData.h"
#include "section/Section.h"
#include "world/World.h"

using namespace crust;

// 获取 Section 的 BlockEntity 数据，如果不存在则创建
static SectionComplexData* getOrCreateBlockEntityData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getOrCreateBlockEntityData();
}

// 获取 Section 的 BlockEntity 数据（只读，不创建）
static SectionComplexData* getBlockEntityData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return nullptr;
    
    return section->getBlockEntityData();
}

extern "C" {

CRUST_API uint32_t crust_getOrCreateComplexData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return INVALID_COMPLEX_ID;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return INVALID_COMPLEX_ID;
    
    // 使用统一复杂数据系统
    section->getOrCreateComplexData();
    return section->getUnifiedComplexId();
}

CRUST_API int crust_getBlockEntityCount(int worldId, int sx, int sy, int sz) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->getCount();
}

CRUST_API void* crust_allocBlockEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
    SectionComplexData* complex = getOrCreateBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return nullptr;
    return complex->allocateScratchpad(static_cast<uint32_t>(size));
}

CRUST_API int crust_commitBlockEntity(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ,
                                       int actualSize) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->commitScratchpad(localX, localY, localZ, 
                                      static_cast<uint32_t>(actualSize)) ? 1 : 0;
}

CRUST_API int crust_setBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ,
                                       const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getOrCreateBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->setBlockEntity(localX, localY, localZ, 
                                    nbtData, static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API const void* crust_getBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                               int localX, int localY, int localZ,
                                               int* outSize) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* data = complex->getBlockEntity(localX, localY, localZ, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return data;
}

CRUST_API int crust_copyBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                        int localX, int localY, int localZ,
                                        void* outBuffer, int maxSize, int* outActualSize) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) {
        if (outActualSize) *outActualSize = 0;
        return 0;
    }
    
    uint32_t actualSize = 0;
    bool success = complex->copyBlockEntityNbt(localX, localY, localZ,
                                                static_cast<uint8_t*>(outBuffer),
                                                static_cast<uint32_t>(maxSize),
                                                &actualSize);
    if (outActualSize) *outActualSize = static_cast<int>(actualSize);
    return success ? 1 : 0;
}

CRUST_API int crust_removeBlockEntity(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->removeBlockEntity(localX, localY, localZ) ? 1 : 0;
}

CRUST_API int crust_hasBlockEntity(int worldId, int sx, int sy, int sz,
                                    int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->hasBlockEntity(localX, localY, localZ) ? 1 : 0;
}

CRUST_API int crust_enumerateBlockEntities(int worldId, int sx, int sy, int sz,
                                            CrustBlockEntityInfo* outEntries,
                                            int maxCount) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex || !outEntries || maxCount <= 0) return 0;
    
    int count = complex->getCount();
    if (count > maxCount) count = maxCount;
    
    for (int i = 0; i < count; ++i) {
        const BlockEntityEntry* entry = complex->getEntry(i);
        if (!entry) continue;
        
        outEntries[i].localX = entry->getLocalX();
        outEntries[i].localY = entry->getLocalY();
        outEntries[i].localZ = entry->getLocalZ();
        outEntries[i].flags = entry->getFlags();
        outEntries[i].nbtSize = entry->nbt_size;
        outEntries[i].nbtData = complex->getEntryNbtData(entry);
    }
    
    return count;
}

CRUST_API void crust_discardBlockEntityScratchpad(int worldId, int sx, int sy, int sz) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (complex) {
        complex->discardScratchpad();
    }
}

} // extern "C"
