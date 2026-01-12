/**
 * @file api_entity.cpp
 * @brief Entity 数据存储 API 实现 (Column-based)
 * 
 * 所有 API 使用 void* columnPtr 作为 ChunkColumn* 指针。
 * Entity 数据按 Section 存储，通过 Column 访问。
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionEntityData.h"
#include "entity/EntityRegistry.h"
#include "memory/ContainerStorage.h"  // BlobStore
#include "memory/UnifiedComplexDataStore.h"
#include <cstring>
#include <vector>

using namespace crust;

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * 获取 UnifiedComplexDataStore（通过 Column 的 World）
 */
static UnifiedComplexDataStore* getComplexDataStore(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    return &world->getContext().getComplexDataStore();
}

/**
 * 获取 SectionEntityData（只读）
 */
static SectionEntityData* getEntityData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getEntityData(*complexStore);
}

/**
 * 获取或创建 SectionEntityData
 */
static SectionEntityData* getOrCreateEntityData(void* columnPtr, int sectionY) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getOrCreateSection(sectionY);
    if (!section) return nullptr;
    
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return nullptr;
    
    return section->getOrCreateEntityData(*complexStore);
}

/**
 * 获取 BlobStore（通过 Column 的 World）
 */
static BlobStore* getBlobStore(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    return &world->getContext().getBlobStore();
}

/**
 * 获取 ContainerPagePool（通过 Column 的 World）
 */
static ContainerPagePool* getContainerPagePool(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    return &world->getContext().getContainerPagePool();
}

/**
 * 获取 EntityRegistry（通过 Column 的 World）
 */
static EntityRegistry* getEntityRegistry(void* columnPtr) {
    if (!columnPtr) return nullptr;
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    World* world = column->getWorld();
    if (!world) return nullptr;
    return &world->getContext().getEntityRegistry();
}

/**
 * 填充 EntityInfo 结构
 */
static void fillEntityInfo(CrustEntityInfo& info, const EntityCore* core, BlobStore* blobStore) {
    info.uuidHigh = core->uuid_high;
    info.uuidLow = core->uuid_low;
    info.typeId = core->type_id;
    info.flags = 0;
    info.flags2 = 0;
    info.bbWidth = core->bb_width;
    info.bbHeight = core->bb_height;
    info.onGround = 0;
    info.fallFlying = 0;
    info.reserved1 = 0;
    info.containerPageId = core->container_page_id;
    info.posX = core->pos_x;
    info.posY = core->pos_y;
    info.posZ = core->pos_z;
    info.motionX = core->motion_x;
    info.motionY = core->motion_y;
    info.motionZ = core->motion_z;
    info.health = 0.0f;
    info.fire = 0;
    info.reserved2 = 0;
    
    // NBT 数据
    if (core->nbt_blob_ref != 0xFFFFFFFF && blobStore) {
        uint32_t nbtSize = 0;
        const void* nbtData = blobStore->get(core->nbt_blob_ref, &nbtSize);
        info.nbtSize = static_cast<int32_t>(nbtSize);
        info.nbtData = nbtData;
    } else {
        info.nbtSize = 0;
        info.nbtData = nullptr;
    }
}

// ============================================================================
// C API 实现
// ============================================================================

extern "C" {

// ============================================================================
// 基础 Entity API
// ============================================================================

CRUST_API uint32_t crust_getOrCreateEntityData(void* columnPtr, int sectionY) {
    auto* data = getOrCreateEntityData(columnPtr, sectionY);
    return data ? 1 : 0xFFFFFFFF;
}

CRUST_API int crust_getEntityCount(void* columnPtr, int sectionY) {
    auto* data = getEntityData(columnPtr, sectionY);
    return data ? static_cast<int>(data->getCount()) : 0;
}

CRUST_API int crust_addEntity(void* columnPtr, int sectionY,
                              uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                              const void* nbtData, int nbtSize) {
    auto* data = getOrCreateEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return data->addEntity(uuidHigh, uuidLow, typeId, 
                           nbtData, static_cast<uint32_t>(nbtSize), *registry, *blobStore) != INVALID_ENTITY_HANDLE ? 1 : 0;
}

CRUST_API uint32_t crust_addEntityEx(void* columnPtr, int sectionY,
                                      uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                      const void* nbtData, int nbtSize) {
    auto* data = getOrCreateEntityData(columnPtr, sectionY);
    if (!data) return INVALID_ENTITY_HANDLE;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return INVALID_ENTITY_HANDLE;
    
    return data->addEntity(uuidHigh, uuidLow, typeId, 
                            nbtData, static_cast<uint32_t>(nbtSize), *registry, *blobStore);
}

CRUST_API int crust_updateEntity(void* columnPtr, int sectionY,
                                  uint64_t uuidHigh, uint64_t uuidLow,
                                  const void* nbtData, int nbtSize) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return data->updateEntity(uuidHigh, uuidLow, 
                               nbtData, static_cast<uint32_t>(nbtSize), *registry, *blobStore) ? 1 : 0;
}

CRUST_API int crust_removeEntity(void* columnPtr, int sectionY,
                                  uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    ContainerPagePool* containerPool = getContainerPagePool(columnPtr);
    if (!registry || !blobStore || !containerPool) return 0;
    
    return data->removeEntity(uuidHigh, uuidLow, *registry, *blobStore, *containerPool) ? 1 : 0;
}

CRUST_API int crust_moveEntity(void* fromColumnPtr, int fromSectionY,
                                void* toColumnPtr, int toSectionY,
                                uint64_t uuidHigh, uint64_t uuidLow) {
    // 相同位置无需移动
    if (fromColumnPtr == toColumnPtr && fromSectionY == toSectionY) {
        return 1;
    }
    
    auto* fromData = getEntityData(fromColumnPtr, fromSectionY);
    if (!fromData) return 0;
    
    EntityRegistry* registry = getEntityRegistry(fromColumnPtr);
    if (!registry) return 0;
    
    // 查找 handle
    uint32_t handle = fromData->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    // 从源移除（不释放资源）
    if (!fromData->removeHandle(handle)) return 0;
    
    // 获取或创建目标
    auto* toData = getOrCreateEntityData(toColumnPtr, toSectionY);
    if (!toData) {
        fromData->addHandle(handle);  // 回滚
        return 0;
    }
    
    // 添加到目标
    if (!toData->addHandle(handle)) {
        fromData->addHandle(handle);  // 回滚
        return 0;
    }
    
    return 1;
}

CRUST_API int crust_hasEntity(void* columnPtr, int sectionY,
                              uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    return data->hasEntity(uuidHigh, uuidLow, *registry) ? 1 : 0;
}

CRUST_API const void* crust_getEntityNbt(void* columnPtr, int sectionY,
                                          uint64_t uuidHigh, uint64_t uuidLow, int* outSize) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const EntityCore* core = registry->get(handle);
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

CRUST_API int crust_setEntityContainer(void* columnPtr, int sectionY,
                                        uint64_t uuidHigh, uint64_t uuidLow,
                                        uint32_t containerPageId) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    return data->setEntityContainer(uuidHigh, uuidLow, containerPageId, *registry) ? 1 : 0;
}

CRUST_API uint32_t crust_getEntityContainer(void* columnPtr, int sectionY,
                                             uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0xFFFFFFFF;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0xFFFFFFFF;
    
    return data->getEntityContainer(uuidHigh, uuidLow, *registry);
}

// ============================================================================
// Handle-based API (O(1) 操作)
// ============================================================================

CRUST_API uint32_t crust_findEntityHandle(void* columnPtr, int sectionY,
                                           uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return INVALID_ENTITY_HANDLE;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return INVALID_ENTITY_HANDLE;
    
    return data->findByUUID(uuidHigh, uuidLow, *registry);
}

CRUST_API int crust_updateEntityByHandle(void* columnPtr, int sectionY,
                                          uint32_t handle,
                                          const void* nbtData, int nbtSize) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!registry || !blobStore) return 0;
    
    return data->updateEntityByHandle(handle, nbtData, 
                                       static_cast<uint32_t>(nbtSize), *registry, *blobStore) ? 1 : 0;
}

CRUST_API int crust_removeEntityByHandle(void* columnPtr, int sectionY,
                                          uint32_t handle) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    ContainerPagePool* containerPool = getContainerPagePool(columnPtr);
    if (!registry || !blobStore || !containerPool) return 0;
    
    return data->removeEntityByHandle(handle, *registry, *blobStore, *containerPool) ? 1 : 0;
}

CRUST_API int crust_moveEntityByHandle(void* fromColumnPtr, int fromSectionY,
                                        void* toColumnPtr, int toSectionY,
                                        uint32_t handle) {
    // 相同位置无需移动
    if (fromColumnPtr == toColumnPtr && fromSectionY == toSectionY) {
        return 1;
    }
    
    auto* fromData = getEntityData(fromColumnPtr, fromSectionY);
    if (!fromData) return 0;
    
    // 从源移除（不释放资源）
    if (!fromData->removeHandle(handle)) return 0;
    
    // 获取或创建目标
    auto* toData = getOrCreateEntityData(toColumnPtr, toSectionY);
    if (!toData) {
        fromData->addHandle(handle);  // 回滚
        return 0;
    }
    
    // 添加到目标
    if (!toData->addHandle(handle)) {
        fromData->addHandle(handle);  // 回滚
        return 0;
    }
    
    return 1;
}

CRUST_API const void* crust_getEntityNbtByHandle(void* columnPtr, uint32_t handle, int* outSize) {
    if (handle == INVALID_ENTITY_HANDLE) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const EntityCore* core = registry->get(handle);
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

CRUST_API int crust_setEntityContainerByHandle(void* columnPtr, uint32_t handle, uint32_t containerPageId) {
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    core->container_page_id = containerPageId;
    return 1;
}

CRUST_API uint32_t crust_getEntityContainerByHandle(void* columnPtr, uint32_t handle) {
    if (handle == INVALID_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0xFFFFFFFF;
    
    const EntityCore* core = registry->get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

CRUST_API int crust_getEntityInfoByHandle(void* columnPtr, uint32_t handle, CrustEntityInfo* outInfo) {
    if (handle == INVALID_ENTITY_HANDLE || !outInfo) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    const EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    fillEntityInfo(*outInfo, core, blobStore);
    return 1;
}

CRUST_API int crust_enumerateEntities(void* columnPtr, int sectionY,
                                       CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    
    int index = 0;
    data->forEach(*registry, [&](uint32_t handle, const EntityCore* core) {
        if (index >= maxCount) return false;
        fillEntityInfo(outEntries[index], core, blobStore);
        index++;
        return true;
    });
    
    return index;
}

CRUST_API int crust_enumerateEntitiesByType(void* columnPtr, int sectionY,
                                             uint8_t typeId,
                                             CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    
    int index = 0;
    data->forEach(*registry, [&](uint32_t handle, const EntityCore* core) {
        if (index >= maxCount) return false;
        if (core->type_id == typeId) {
            fillEntityInfo(outEntries[index], core, blobStore);
            index++;
        }
        return true;
    });
    
    return index;
}

// ============================================================================
// Scratchpad API
// ============================================================================

namespace {
    thread_local std::vector<uint8_t> t_entity_scratchpad;
    thread_local uint32_t t_entity_scratchpad_used = 0;
}

CRUST_API void* crust_allocEntityScratchpad(void* columnPtr, int sectionY, int size) {
    (void)columnPtr;  // 暂存区是线程本地的，不依赖 column
    (void)sectionY;
    
    if (size <= 0) return nullptr;
    
    if (static_cast<size_t>(size) > t_entity_scratchpad.size()) {
        t_entity_scratchpad.resize(static_cast<size_t>(size));
    }
    t_entity_scratchpad_used = static_cast<uint32_t>(size);
    return t_entity_scratchpad.data();
}

CRUST_API int crust_commitEntity(void* columnPtr, int sectionY,
                                  uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId, int actualSize) {
    auto* data = getOrCreateEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    if (!blobStore) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    uint32_t useSize = static_cast<uint32_t>(actualSize);
    if (useSize > t_entity_scratchpad.size()) return 0;
    
    uint32_t handle = data->addEntity(uuidHigh, uuidLow, typeId, 
                                       t_entity_scratchpad.data(), useSize, *registry, *blobStore);
    t_entity_scratchpad_used = 0;
    return handle != INVALID_ENTITY_HANDLE ? 1 : 0;
}

CRUST_API void crust_discardEntityScratchpad(void* columnPtr, int sectionY) {
    (void)columnPtr;
    (void)sectionY;
    t_entity_scratchpad_used = 0;
}

CRUST_API void crust_clearEntities(void* columnPtr, int sectionY) {
    if (!columnPtr) return;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return;
    
    // 清除 Entity 数据
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return;
    
    UnifiedComplexData* complex = section->getComplexData(*complexStore);
    if (complex) {
        complex->clearEntityData();
    }
}

// ============================================================================
// Entity 物理属性 API
// ============================================================================

CRUST_API int crust_getEntityInfo(void* columnPtr, int sectionY,
                                   uint64_t uuidHigh, uint64_t uuidLow,
                                   CrustEntityInfo* outInfo) {
    if (!outInfo) return 0;
    
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    const EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    BlobStore* blobStore = getBlobStore(columnPtr);
    fillEntityInfo(*outInfo, core, blobStore);
    return 1;
}

CRUST_API int crust_setEntityPosition(void* columnPtr, int sectionY,
                                       uint64_t uuidHigh, uint64_t uuidLow,
                                       float posX, float posY, float posZ) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    core->pos_x = posX;
    core->pos_y = posY;
    core->pos_z = posZ;
    return 1;
}

CRUST_API int crust_setEntityMotion(void* columnPtr, int sectionY,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     float motionX, float motionY, float motionZ) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    core->motion_x = motionX;
    core->motion_y = motionY;
    core->motion_z = motionZ;
    return 1;
}

CRUST_API int crust_setEntityHealth(void* columnPtr, int sectionY,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     float health) {
    // health 不再直接存储在 EntityCore 中，需要更新 NBT
    (void)columnPtr; (void)sectionY;
    (void)uuidHigh; (void)uuidLow; (void)health;
    return 0;  // 暂不支持
}

CRUST_API int crust_setEntityState(void* columnPtr, int sectionY,
                                    uint64_t uuidHigh, uint64_t uuidLow,
                                    uint8_t onGround, uint8_t fallFlying, int16_t fire) {
    // 状态不再直接存储在 EntityCore 中
    (void)columnPtr; (void)sectionY;
    (void)uuidHigh; (void)uuidLow; (void)onGround; (void)fallFlying; (void)fire;
    return 0;  // 暂不支持
}

CRUST_API int crust_setEntityBoundingBox(void* columnPtr, int sectionY,
                                          uint64_t uuidHigh, uint64_t uuidLow,
                                          uint8_t bbWidth, uint8_t bbHeight) {
    auto* data = getEntityData(columnPtr, sectionY);
    if (!data) return 0;
    
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!registry) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow, *registry);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = registry->get(handle);
    if (!core) return 0;
    
    core->bb_width = bbWidth;
    core->bb_height = bbHeight;
    return 1;
}

CRUST_API int crust_setEntityFlags(void* columnPtr, int sectionY,
                                    uint64_t uuidHigh, uint64_t uuidLow,
                                    uint8_t flags, uint8_t flags2) {
    // flags 不再直接存储在 EntityCore 中
    (void)columnPtr; (void)sectionY;
    (void)uuidHigh; (void)uuidLow; (void)flags; (void)flags2;
    return 0;  // 暂不支持
}

// ============================================================================
// Chunk 级别聚合 API
// ============================================================================

CRUST_API int crust_getChunkEntityCount(void* columnPtr) {
    if (!columnPtr) return 0;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    if (!complexStore) return 0;
    
    int total = 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section) {
            SectionEntityData* data = section->getEntityData(*complexStore);
            if (data) {
                total += static_cast<int>(data->getCount());
            }
        }
    }
    
    return total;
}

CRUST_API int crust_enumerateChunkEntities(void* columnPtr,
                                            CrustEntityInfo* outEntries, int maxCount) {
    if (!columnPtr || !outEntries || maxCount <= 0) return 0;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    BlobStore* blobStore = getBlobStore(columnPtr);
    UnifiedComplexDataStore* complexStore = getComplexDataStore(columnPtr);
    EntityRegistry* registry = getEntityRegistry(columnPtr);
    if (!complexStore || !registry) return 0;
    
    int total = 0;
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y && total < maxCount; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        
        SectionEntityData* data = section->getEntityData(*complexStore);
        if (!data) continue;
        
        data->forEach(*registry, [&](uint32_t handle, const EntityCore* core) {
            if (total >= maxCount) return false;
            fillEntityInfo(outEntries[total], core, blobStore);
            total++;
            return true;
        });
    }
    
    return total;
}

} // extern "C"
