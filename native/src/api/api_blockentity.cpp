/**
 * BlockEntity API 实现 (Column-based)
 * 
 * 所有 API 通过 ChunkColumn 指针访问，Column 内部持有 World 引用
 */

#include "crust_api.h"
#include "memory/SectionComplexData.h"
#include "memory/ContainerStorage.h"
#include "entity/BlockEntityRegistry.h"
#include "section/Section.h"
#include "world/World.h"
#include "world/ChunkColumn.h"

using namespace crust;

// ============================================================================
// 辅助函数
// ============================================================================

// 通过 Column 指针获取 Section 的 BlockEntity 数据（只读）
static SectionComplexData* getBlockEntityData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    World* world = column->getWorld();
    if (!world) return nullptr;
    
    auto& store = world->getContext().getComplexDataStore();
    return section->getBlockEntityData(store);
}

// 通过 Column 指针获取或创建 Section 的 BlockEntity 数据
static SectionComplexData* getOrCreateBlockEntityData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return nullptr;
    
    World* world = column->getWorld();
    if (!world) return nullptr;
    
    auto& store = world->getContext().getComplexDataStore();
    return section->getOrCreateBlockEntityData(store);
}

// 通过 Column 指针获取 BlobStore
static BlobStore* getBlobStore(void* columnPtr) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    
    return &world->getContext().getBlobStore();
}

// 通过 Column 指针获取 ContainerPagePool
static ContainerPagePool* getContainerPagePool(void* columnPtr) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    
    return &world->getContext().getContainerPagePool();
}

// 通过 Column 指针获取 BlockEntityRegistry
static BlockEntityRegistry* getBlockEntityRegistry(void* columnPtr) {
    if (!columnPtr) return nullptr;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    
    return &world->getContext().getBlockEntityRegistry();
}

// 通过 worldId 获取 BlobStore（供 Handle-based API 使用）
static BlobStore* getBlobStoreForWorld(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return &world->getContext().getBlobStore();
}

extern "C" {

// ============================================================================
// BlockEntity 基础 API
// ============================================================================

CRUST_API uint32_t crust_getOrCreateComplexData(void* columnPtr, int sectionY) {
    if (!columnPtr) return INVALID_COMPLEX_ID;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return INVALID_COMPLEX_ID;
    
    World* world = column->getWorld();
    if (!world) return INVALID_COMPLEX_ID;
    
    auto& store = world->getContext().getComplexDataStore();
    section->getOrCreateComplexData(store);
    return section->getUnifiedComplexId();
}

CRUST_API int crust_getBlockEntityCount(void* columnPtr, int sectionY) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    return complex->getCount();
}

CRUST_API void* crust_allocBlockEntityScratchpad(void* columnPtr, int sectionY, int size) {
    SectionComplexData* complex = getOrCreateBlockEntityData(columnPtr, sectionY);
    if (!complex) return nullptr;
    return complex->allocateScratchpad(static_cast<uint32_t>(size));
}

CRUST_API int crust_commitBlockEntity(void* columnPtr, int sectionY,
                                       int localX, int localY, int localZ,
                                       int actualSize) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return complex->commitScratchpad(localX, localY, localZ, 
                                      static_cast<uint32_t>(actualSize),
                                      *registry, *blobStore) ? 1 : 0;
}

CRUST_API int crust_setBlockEntityNbt(void* columnPtr, int sectionY,
                                       int localX, int localY, int localZ,
                                       const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getOrCreateBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return complex->setBlockEntity(localX, localY, localZ, 
                                    nbtData, static_cast<uint32_t>(nbtSize),
                                    *registry, *blobStore) != INVALID_BLOCK_ENTITY_HANDLE ? 1 : 0;
}

CRUST_API const void* crust_getBlockEntityNbt(void* columnPtr, int sectionY,
                                               int localX, int localY, int localZ,
                                               int* outSize) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* data = complex->getBlockEntity(localX, localY, localZ, &size, *registry, *blobStore);
    if (outSize) *outSize = static_cast<int>(size);
    return data;
}

CRUST_API int crust_copyBlockEntityNbt(void* columnPtr, int sectionY,
                                        int localX, int localY, int localZ,
                                        void* outBuffer, int maxSize, int* outActualSize) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) {
        if (outActualSize) *outActualSize = 0;
        return 0;
    }
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) {
        if (outActualSize) *outActualSize = 0;
        return 0;
    }
    
    uint32_t actualSize = 0;
    bool success = complex->copyBlockEntityNbt(localX, localY, localZ,
                                                static_cast<uint8_t*>(outBuffer),
                                                static_cast<uint32_t>(maxSize),
                                                &actualSize, *registry, *blobStore);
    if (outActualSize) *outActualSize = static_cast<int>(actualSize);
    return success ? 1 : 0;
}

CRUST_API int crust_removeBlockEntity(void* columnPtr, int sectionY,
                                       int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    ContainerPagePool* containerPool = getContainerPagePool(columnPtr);
    if (!registry || !blobStore || !containerPool) return 0;
    
    return complex->removeBlockEntity(localX, localY, localZ, *registry, *blobStore, *containerPool) ? 1 : 0;
}

CRUST_API int crust_hasBlockEntity(void* columnPtr, int sectionY,
                                    int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    return complex->hasBlockEntity(localX, localY, localZ, *registry) ? 1 : 0;
}

CRUST_API int crust_enumerateBlockEntities(void* columnPtr, int sectionY,
                                            CrustBlockEntityInfo* outEntries,
                                            int maxCount) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex || !outEntries || maxCount <= 0) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry) return 0;
    
    int index = 0;
    complex->forEach(*registry, [&](uint32_t handle, const BlockEntityCore* core) {
        if (index >= maxCount) return false;  // 停止
        
        outEntries[index].localX = core->getLocalX();
        outEntries[index].localY = core->getLocalY();
        outEntries[index].localZ = core->getLocalZ();
        outEntries[index].flags = core->flags;
        
        // 获取 NBT 数据
        if (core->nbt_blob_ref != 0xFFFFFFFF && blobStore) {
            uint32_t nbtSize = 0;
            const void* nbtData = blobStore->get(core->nbt_blob_ref, &nbtSize);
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

CRUST_API void crust_discardBlockEntityScratchpad(void* columnPtr, int sectionY) {
    (void)columnPtr;
    (void)sectionY;
    SectionComplexData::discardScratchpad();
}

// ============================================================================
// BlockEntity Container API
// ============================================================================

CRUST_API int crust_setBlockEntityContainer(void* columnPtr, int sectionY,
                                             int localX, int localY, int localZ,
                                             uint32_t containerPageId) {
    SectionComplexData* complex = getOrCreateBlockEntityData(columnPtr, sectionY);
    if (!complex) return -1;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return -1;
    
    uint32_t handle = complex->findByLocalPosition(localX, localY, localZ, *registry);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return -2;
    
    BlockEntityCore* core = registry->get(handle);
    if (!core) return -2;
    
    core->container_page_id = containerPageId;
    return 0;
}

CRUST_API uint32_t crust_getBlockEntityContainer(void* columnPtr, int sectionY,
                                                  int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0xFFFFFFFF;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return 0xFFFFFFFF;
    
    uint32_t handle = complex->findByLocalPosition(localX, localY, localZ, *registry);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const BlockEntityCore* core = registry->get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

// ============================================================================
// Handle-based BlockEntity API (O(1) 操作)
// ============================================================================

CRUST_API uint32_t crust_setBlockEntityEx(void* columnPtr, int sectionY,
                                           int localX, int localY, int localZ,
                                           const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getOrCreateBlockEntityData(columnPtr, sectionY);
    if (!complex) return INVALID_BLOCK_ENTITY_HANDLE;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return INVALID_BLOCK_ENTITY_HANDLE;
    
    return complex->setBlockEntity(localX, localY, localZ, nbtData, 
                                    static_cast<uint32_t>(nbtSize), *registry, *blobStore);
}

CRUST_API uint32_t crust_findBlockEntityHandle(void* columnPtr, int sectionY,
                                                int localX, int localY, int localZ) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return INVALID_BLOCK_ENTITY_HANDLE;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return INVALID_BLOCK_ENTITY_HANDLE;
    
    return complex->findByLocalPosition(localX, localY, localZ, *registry);
}

CRUST_API int crust_updateBlockEntityByHandle(void* columnPtr, int sectionY,
                                               uint32_t handle,
                                               const void* nbtData, int nbtSize) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return complex->updateBlockEntityByHandle(handle, nbtData, 
                                               static_cast<uint32_t>(nbtSize), *registry, *blobStore) ? 1 : 0;
}

CRUST_API int crust_removeBlockEntityByHandle(void* columnPtr, int sectionY,
                                               uint32_t handle) {
    SectionComplexData* complex = getBlockEntityData(columnPtr, sectionY);
    if (!complex) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    ContainerPagePool* containerPool = getContainerPagePool(columnPtr);
    if (!registry || !blobStore || !containerPool) return 0;
    
    return complex->removeBlockEntityByHandle(handle, *registry, *blobStore, *containerPool) ? 1 : 0;
}

CRUST_API const void* crust_getBlockEntityNbtByHandle(void* columnPtr, uint32_t handle, int* outSize) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const BlockEntityCore* core = registry->get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!blobStore) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* nbt = blobStore->get(core->nbt_blob_ref, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return nbt;
}

CRUST_API int crust_setBlockEntityContainerByHandle(void* columnPtr, uint32_t handle, uint32_t containerPageId) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    BlockEntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    core->container_page_id = containerPageId;
    return 1;
}

CRUST_API uint32_t crust_getBlockEntityContainerByHandle(void* columnPtr, uint32_t handle) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return 0xFFFFFFFF;
    
    const BlockEntityCore* core = registry->get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

CRUST_API int crust_getBlockEntityInfoByHandle(void* columnPtr, uint32_t handle, CrustBlockEntityInfo* outInfo) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE || !outInfo) return 0;
    
    BlockEntityRegistry* registry = getBlockEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    const BlockEntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    outInfo->localX = core->getLocalX();
    outInfo->localY = core->getLocalY();
    outInfo->localZ = core->getLocalZ();
    outInfo->flags = core->flags;
    
    if (core->nbt_blob_ref != 0xFFFFFFFF) {
        BlobStore* blobStore = getBlobStore(columnPtr);
        if (blobStore) {
            uint32_t nbtSize = 0;
            const void* nbtData = blobStore->get(core->nbt_blob_ref, &nbtSize);
            outInfo->nbtSize = static_cast<int32_t>(nbtSize);
            outInfo->nbtData = nbtData;
        } else {
            outInfo->nbtSize = 0;
            outInfo->nbtData = nullptr;
        }
    } else {
        outInfo->nbtSize = 0;
        outInfo->nbtData = nullptr;
    }
    
    return 1;
}

} // extern "C"
