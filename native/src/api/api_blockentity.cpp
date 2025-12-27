/**
 * BlockEntity API 实现
 * 
 * 使用统一的 UnifiedComplexData 系统
 */

#include "crust_api.h"
#include "memory/SectionComplexData.h"
#include "memory/ContainerStorage.h"
#include "entity/BlockEntityRegistry.h"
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
    
    int index = 0;
    complex->forEach([&](uint32_t handle, const BlockEntityCore* core) {
        if (index >= maxCount) return false;  // 停止
        
        outEntries[index].localX = core->getLocalX();
        outEntries[index].localY = core->getLocalY();
        outEntries[index].localZ = core->getLocalZ();
        outEntries[index].flags = core->flags;
        
        // 获取 NBT 数据
        if (core->nbt_blob_ref != 0xFFFFFFFF) {
            uint32_t nbtSize = 0;
            const void* nbtData = BlobStore::instance().get(core->nbt_blob_ref, &nbtSize);
            outEntries[index].nbtSize = static_cast<int32_t>(nbtSize);
            outEntries[index].nbtData = nbtData;
        } else {
            outEntries[index].nbtSize = 0;
            outEntries[index].nbtData = nullptr;
        }
        
        index++;
        return true;  // 继续
    });
    
    return index;
}

CRUST_API void crust_discardBlockEntityScratchpad(int worldId, int sx, int sy, int sz) {
    SectionComplexData::discardScratchpad();
}

CRUST_API int crust_setBlockEntityContainer(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ,
                                             uint32_t containerPageId) {
    SectionComplexData* complex = getOrCreateBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return -1;
    
    uint32_t handle = complex->findByLocalPosition(localX, localY, localZ);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return -2;
    
    BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    if (!core) return -2;
    
    core->container_page_id = containerPageId;
    return 0;
}

CRUST_API uint32_t crust_getBlockEntityContainer(int worldId, int sx, int sy, int sz,
                                                  int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0xFFFFFFFF;
    
    uint32_t handle = complex->findByLocalPosition(localX, localY, localZ);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

// ============================================================================
// Handle-based BlockEntity API (O(1) 操作)
// ============================================================================

CRUST_API uint32_t crust_setBlockEntityEx(int worldId, int sx, int sy, int sz,
                                           int localX, int localY, int localZ,
                                           const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getOrCreateBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return INVALID_BLOCK_ENTITY_HANDLE;
    
    return complex->setBlockEntity(localX, localY, localZ, nbtData, 
                                    static_cast<uint32_t>(nbtSize));
}

CRUST_API uint32_t crust_findBlockEntityHandle(int worldId, int sx, int sy, int sz,
                                                int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return INVALID_BLOCK_ENTITY_HANDLE;
    
    return complex->findByLocalPosition(localX, localY, localZ);
}

CRUST_API int crust_updateBlockEntityByHandle(int worldId, int sx, int sy, int sz,
                                               uint32_t handle,
                                               const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    
    return complex->updateBlockEntityByHandle(handle, nbtData, 
                                               static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API int crust_removeBlockEntityByHandle(int worldId, int sx, int sy, int sz,
                                               uint32_t handle) {
    SectionComplexData* complex = getBlockEntityData(worldId, sx, sy, sz);
    if (!complex) return 0;
    
    return complex->removeBlockEntityByHandle(handle) ? 1 : 0;
}

CRUST_API const void* crust_getBlockEntityNbtByHandle(uint32_t handle, int* outSize) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* nbt = BlobStore::instance().get(core->nbt_blob_ref, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return nbt;
}

CRUST_API int crust_setBlockEntityContainerByHandle(uint32_t handle, uint32_t containerPageId) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0;
    
    BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    core->container_page_id = containerPageId;
    return 1;
}

CRUST_API uint32_t crust_getBlockEntityContainerByHandle(uint32_t handle) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

CRUST_API int crust_getBlockEntityInfoByHandle(uint32_t handle, CrustBlockEntityInfo* outInfo) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE || !outInfo) return 0;
    
    const BlockEntityCore* core = BlockEntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    outInfo->localX = core->getLocalX();
    outInfo->localY = core->getLocalY();
    outInfo->localZ = core->getLocalZ();
    outInfo->flags = core->flags;
    
    // 获取 NBT 数据
    if (core->nbt_blob_ref != 0xFFFFFFFF) {
        uint32_t nbtSize = 0;
        const void* nbtData = BlobStore::instance().get(core->nbt_blob_ref, &nbtSize);
        outInfo->nbtSize = static_cast<int32_t>(nbtSize);
        outInfo->nbtData = nbtData;
    } else {
        outInfo->nbtSize = 0;
        outInfo->nbtData = nullptr;
    }
    
    return 1;
}

} // extern "C"
