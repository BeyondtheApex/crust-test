/**
 * Entity API 实现
 * 
 * 使用池化 EntityRegistry 系统
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionEntityData.h"
#include "memory/ContainerStorage.h"
#include "entity/EntityRegistry.h"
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

// 辅助函数：从 EntityCore 填充 CrustEntityInfo
static void fillEntityInfo(CrustEntityInfo& info, const EntityCore* core) {
    info.uuidHigh = core->uuid_high;
    info.uuidLow = core->uuid_low;
    info.typeId = core->type_id;
    info.flags = 0;      // EntityCore 不再存储 flags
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
    if (core->nbt_blob_ref != 0xFFFFFFFF) {
        uint32_t nbtSize = 0;
        const void* nbtData = BlobStore::instance().get(core->nbt_blob_ref, &nbtSize);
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
                              uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                              const void* nbtData, int nbtSize) {
    auto* data = getOrCreateEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t handle = data->addEntity(uuidHigh, uuidLow, typeId, nbtData, 
                                       static_cast<uint32_t>(nbtSize));
    return (handle != INVALID_ENTITY_HANDLE) ? 1 : 0;
}

CRUST_API uint32_t crust_addEntityEx(int worldId, int sx, int sy, int sz,
                                      uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                      const void* nbtData, int nbtSize) {
    auto* data = getOrCreateEntityData(worldId, sx, sy, sz);
    if (!data) return INVALID_ENTITY_HANDLE;
    
    return data->addEntity(uuidHigh, uuidLow, typeId, nbtData, 
                           static_cast<uint32_t>(nbtSize));
}

CRUST_API int crust_updateEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh, uint64_t uuidLow,
                                  const void* nbtData, int nbtSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->updateEntity(uuidHigh, uuidLow, nbtData, 
                               static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API int crust_removeEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeEntity(uuidHigh, uuidLow) ? 1 : 0;
}

CRUST_API int crust_moveEntity(int worldId,
                                int fromSx, int fromSy, int fromSz,
                                int toSx, int toSy, int toSz,
                                uint64_t uuidHigh, uint64_t uuidLow) {
    // 源 section 和目标 section 相同，无需移动
    if (fromSx == toSx && fromSy == toSy && fromSz == toSz) {
        return 1;  // 视为成功
    }
    
    // 获取源 section 数据
    auto* fromData = getEntityData(worldId, fromSx, fromSy, fromSz);
    if (!fromData) return 0;
    
    // 从源 section 分离实体 (不释放资源)
    uint32_t handle = fromData->detachByUUID(uuidHigh, uuidLow);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    // 获取或创建目标 section 数据
    auto* toData = getOrCreateEntityData(worldId, toSx, toSy, toSz);
    if (!toData) {
        // 回滚：重新添加回源 section
        fromData->addHandle(handle);
        return 0;
    }
    
    // 添加到目标 section
    if (!toData->addHandle(handle)) {
        // 目标已有该实体？这不应该发生，回滚
        fromData->addHandle(handle);
        return 0;
    }
    
    return 1;
}

CRUST_API int crust_hasEntity(int worldId, int sx, int sy, int sz,
                              uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->hasEntity(uuidHigh, uuidLow) ? 1 : 0;
}

CRUST_API const void* crust_getEntityNbt(int worldId, int sx, int sy, int sz,
                                          uint64_t uuidHigh, uint64_t uuidLow, int* outSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* nbt = data->getEntityNbt(uuidHigh, uuidLow, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return nbt;
}

CRUST_API int crust_setEntityContainer(int worldId, int sx, int sy, int sz,
                                        uint64_t uuidHigh, uint64_t uuidLow,
                                        uint32_t containerPageId) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->setEntityContainer(uuidHigh, uuidLow, containerPageId) ? 1 : 0;
}

CRUST_API uint32_t crust_getEntityContainer(int worldId, int sx, int sy, int sz,
                                             uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0xFFFFFFFF;
    
    return data->getEntityContainer(uuidHigh, uuidLow);
}

// ============================================================================
// Handle-based API (O(1) 操作)
// ============================================================================

CRUST_API uint32_t crust_findEntityHandle(int worldId, int sx, int sy, int sz,
                                           uint64_t uuidHigh, uint64_t uuidLow) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return INVALID_ENTITY_HANDLE;
    
    return data->findByUUID(uuidHigh, uuidLow);
}

CRUST_API int crust_updateEntityByHandle(int worldId, int sx, int sy, int sz,
                                          uint32_t handle,
                                          const void* nbtData, int nbtSize) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->updateEntityByHandle(handle, nbtData, 
                                       static_cast<uint32_t>(nbtSize)) ? 1 : 0;
}

CRUST_API int crust_removeEntityByHandle(int worldId, int sx, int sy, int sz,
                                          uint32_t handle) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    return data->removeEntityByHandle(handle) ? 1 : 0;
}

CRUST_API int crust_moveEntityByHandle(int worldId,
                                        int fromSx, int fromSy, int fromSz,
                                        int toSx, int toSy, int toSz,
                                        uint32_t handle) {
    // 源 section 和目标 section 相同，无需移动
    if (fromSx == toSx && fromSy == toSy && fromSz == toSz) {
        return 1;  // 视为成功
    }
    
    // 获取源 section 数据
    auto* fromData = getEntityData(worldId, fromSx, fromSy, fromSz);
    if (!fromData) return 0;
    
    // 从源 section 移除 handle (不释放资源)
    if (!fromData->removeHandle(handle)) return 0;
    
    // 获取或创建目标 section 数据
    auto* toData = getOrCreateEntityData(worldId, toSx, toSy, toSz);
    if (!toData) {
        // 回滚：重新添加回源 section
        fromData->addHandle(handle);
        return 0;
    }
    
    // 添加到目标 section
    if (!toData->addHandle(handle)) {
        // 回滚
        fromData->addHandle(handle);
        return 0;
    }
    
    return 1;
}

CRUST_API const void* crust_getEntityNbtByHandle(uint32_t handle, int* outSize) {
    if (handle == INVALID_ENTITY_HANDLE) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    uint32_t size = 0;
    const void* nbt = BlobStore::instance().get(core->nbt_blob_ref, &size);
    if (outSize) *outSize = static_cast<int>(size);
    return nbt;
}

CRUST_API int crust_setEntityContainerByHandle(uint32_t handle, uint32_t containerPageId) {
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    core->container_page_id = containerPageId;
    return 1;
}

CRUST_API uint32_t crust_getEntityContainerByHandle(uint32_t handle) {
    if (handle == INVALID_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const EntityCore* core = EntityRegistry::getInstance().get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

CRUST_API int crust_getEntityInfoByHandle(uint32_t handle, CrustEntityInfo* outInfo) {
    if (handle == INVALID_ENTITY_HANDLE || !outInfo) return 0;
    
    const EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    fillEntityInfo(*outInfo, core);
    return 1;
}

CRUST_API int crust_enumerateEntities(int worldId, int sx, int sy, int sz,
                                       CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    int index = 0;
    data->forEach([&](uint32_t handle, const EntityCore* core) {
        if (index >= maxCount) return false;
        fillEntityInfo(outEntries[index], core);
        index++;
        return true;
    });
    
    return index;
}

CRUST_API int crust_enumerateEntitiesByType(int worldId, int sx, int sy, int sz,
                                             uint8_t typeId,
                                             CrustEntityInfo* outEntries, int maxCount) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data || !outEntries || maxCount <= 0) return 0;
    
    int index = 0;
    data->forEach([&](uint32_t handle, const EntityCore* core) {
        if (index >= maxCount) return false;
        if (core->type_id == typeId) {
            fillEntityInfo(outEntries[index], core);
            index++;
        }
        return true;
    });
    
    return index;
}

// Scratchpad API
namespace {
    thread_local std::vector<uint8_t> t_entity_scratchpad;
    thread_local uint32_t t_entity_scratchpad_used = 0;
}

CRUST_API void* crust_allocEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
    if (size <= 0) return nullptr;
    
    if (static_cast<size_t>(size) > t_entity_scratchpad.size()) {
        t_entity_scratchpad.resize(static_cast<size_t>(size));
    }
    t_entity_scratchpad_used = static_cast<uint32_t>(size);
    return t_entity_scratchpad.data();
}

CRUST_API int crust_commitEntity(int worldId, int sx, int sy, int sz,
                                  uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId, int actualSize) {
    auto* data = getOrCreateEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t useSize = static_cast<uint32_t>(actualSize);
    if (useSize > t_entity_scratchpad.size()) return 0;
    
    bool result = data->addEntity(uuidHigh, uuidLow, typeId, 
                                   t_entity_scratchpad.data(), useSize);
    t_entity_scratchpad_used = 0;
    return result ? 1 : 0;
}

CRUST_API void crust_discardEntityScratchpad(int worldId, int sx, int sy, int sz) {
    t_entity_scratchpad_used = 0;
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
// Entity 物理属性 API
// ============================================================================

CRUST_API int crust_getEntityInfo(int worldId, int sx, int sy, int sz,
                                   uint64_t uuidHigh, uint64_t uuidLow,
                                   CrustEntityInfo* outInfo) {
    if (!outInfo) return 0;
    
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    const EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    fillEntityInfo(*outInfo, core);
    return 1;
}

CRUST_API int crust_setEntityPosition(int worldId, int sx, int sy, int sz,
                                       uint64_t uuidHigh, uint64_t uuidLow,
                                       float posX, float posY, float posZ) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    core->pos_x = posX;
    core->pos_y = posY;
    core->pos_z = posZ;
    return 1;
}

CRUST_API int crust_setEntityMotion(int worldId, int sx, int sy, int sz,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     float motionX, float motionY, float motionZ) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    core->motion_x = motionX;
    core->motion_y = motionY;
    core->motion_z = motionZ;
    return 1;
}

CRUST_API int crust_setEntityHealth(int worldId, int sx, int sy, int sz,
                                     uint64_t uuidHigh, uint64_t uuidLow,
                                     float health) {
    // health 不再直接存储在 EntityCore 中
    // 需要更新 NBT 数据
    (void)worldId; (void)sx; (void)sy; (void)sz;
    (void)uuidHigh; (void)uuidLow; (void)health;
    return 0;  // 暂不支持
}

CRUST_API int crust_setEntityState(int worldId, int sx, int sy, int sz,
                                    uint64_t uuidHigh, uint64_t uuidLow,
                                    uint8_t onGround, uint8_t fallFlying, int16_t fire) {
    // 状态不再直接存储在 EntityCore 中
    (void)worldId; (void)sx; (void)sy; (void)sz;
    (void)uuidHigh; (void)uuidLow; (void)onGround; (void)fallFlying; (void)fire;
    return 0;  // 暂不支持
}

CRUST_API int crust_setEntityBoundingBox(int worldId, int sx, int sy, int sz,
                                          uint64_t uuidHigh, uint64_t uuidLow,
                                          uint8_t bbWidth, uint8_t bbHeight) {
    auto* data = getEntityData(worldId, sx, sy, sz);
    if (!data) return 0;
    
    uint32_t handle = data->findByUUID(uuidHigh, uuidLow);
    if (handle == INVALID_ENTITY_HANDLE) return 0;
    
    EntityCore* core = EntityRegistry::getInstance().get(handle);
    if (!core) return 0;
    
    core->bb_width = bbWidth;
    core->bb_height = bbHeight;
    return 1;
}

CRUST_API int crust_setEntityFlags(int worldId, int sx, int sy, int sz,
                                    uint64_t uuidHigh, uint64_t uuidLow,
                                    uint8_t flags, uint8_t flags2) {
    // flags 不再直接存储在 EntityCore 中
    (void)worldId; (void)sx; (void)sy; (void)sz;
    (void)uuidHigh; (void)uuidLow; (void)flags; (void)flags2;
    return 0;  // 暂不支持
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
                total += static_cast<int>(data->getCount());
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
    
    for (int sy = ChunkColumn::MIN_SECTION_Y; 
         sy <= ChunkColumn::MAX_SECTION_Y && total < maxCount; ++sy) {
        Section* section = column->getSection(sy);
        if (!section) continue;
        
        SectionEntityData* data = section->getEntityData();
        if (!data) continue;
        
        data->forEach([&](uint32_t handle, const EntityCore* core) {
            if (total >= maxCount) return false;
            fillEntityInfo(outEntries[total], core);
            total++;
            return true;
        });
    }
    
    return total;
}

} // extern "C"