/**
 * BlockEntity API 实现
 */

#include "crust_api.h"
#include "memory/SectionComplexData.h"
#include "world/World.h"

using namespace crust;

// 获取 Section 的 SectionComplexData，如果不存在则创建
static SectionComplexData* getOrCreateSectionComplexData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    SectionData* data = section->ensureInflated();
    if (!data) return nullptr;
    
    // 检查是否已有 complex_id
    uint32_t complexId = data->header.complex_id;
    if (complexId == INVALID_COMPLEX_ID) {
        // 分配新的
        complexId = SectionComplexDataPool::instance().allocate();
        data->header.complex_id = complexId;
        data->header.flags |= SectionFlags::HAS_BLOCK_ENTITIES;
    }
    
    return SectionComplexDataPool::instance().get(complexId);
}

// 获取 Section 的 SectionComplexData（只读，不创建）
static SectionComplexData* getSectionComplexData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return nullptr;
    
    SectionData* data = section->getSectionData();
    if (!data) return nullptr;
    
    uint32_t complexId = data->header.complex_id;
    if (complexId == INVALID_COMPLEX_ID) return nullptr;
    
    return SectionComplexDataPool::instance().get(complexId);
}

extern "C" {

CRUST_API uint32_t crust_getOrCreateComplexData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return INVALID_COMPLEX_ID;
    
    Section* section = world->getOrCreateSection(sx, sy, sz);
    if (!section) return INVALID_COMPLEX_ID;
    
    SectionData* data = section->ensureInflated();
    if (!data) return INVALID_COMPLEX_ID;
    
    if (data->header.complex_id == INVALID_COMPLEX_ID) {
        data->header.complex_id = SectionComplexDataPool::instance().allocate();
        data->header.flags |= SectionFlags::HAS_BLOCK_ENTITIES;
    }
    
    return data->header.complex_id;
}

CRUST_API int crust_getBlockEntityCount(int worldId, int sx, int sy, int sz) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->getCount();
}

CRUST_API void* crust_allocBlockEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
    SectionComplexData* complex = getOrCreateSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return nullptr;
    return complex->allocateScratchpad(static_cast<uint32_t>(size));
}

CRUST_API int crust_commitBlockEntity(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ,
                                       int actualSize) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->commitScratchpad(localX, localY, localZ, 
                                      static_cast<uint32_t>(actualSize)) ? 1 : 0;
}

CRUST_API int crust_setBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ,
                                       const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getOrCreateSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->setBlockEntity(localX, localY, localZ, 
                                    nbtData, static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API const void* crust_getBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                               int localX, int localY, int localZ,
                                               int* outSize) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (!complex) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* data = complex->getBlockEntity(localX, localY, localZ, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return data;
}

CRUST_API int crust_removeBlockEntity(int worldId, int sx, int sy, int sz,
                                       int localX, int localY, int localZ) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->removeBlockEntity(localX, localY, localZ) ? 1 : 0;
}

CRUST_API int crust_hasBlockEntity(int worldId, int sx, int sy, int sz,
                                    int localX, int localY, int localZ) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (!complex) return 0;
    return complex->hasBlockEntity(localX, localY, localZ) ? 1 : 0;
}

CRUST_API int crust_enumerateBlockEntities(int worldId, int sx, int sy, int sz,
                                            CrustBlockEntityInfo* outEntries,
                                            int maxCount) {
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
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
    SectionComplexData* complex = getSectionComplexData(worldId, sx, sy, sz);
    if (complex) {
        complex->discardScratchpad();
    }
}

} // extern "C"
