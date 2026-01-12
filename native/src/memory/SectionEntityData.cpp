/**
 * SectionEntityData.cpp - 实体句柄存储实现
 */

#include "memory/SectionEntityData.h"
#include "memory/ContainerStorage.h"

namespace crust {

// ============================================================================
// 生命周期
// ============================================================================

void SectionEntityData::clearAndRelease(EntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    for (uint32_t handle : handles_) {
        EntityCore* core = registry.get(handle);
        if (core) {
            // 释放 NBT blob
            if (core->nbt_blob_ref != ENTITY_NULL_BLOB) {
                blobStore.release(core->nbt_blob_ref);
            }
            // 释放容器页
            if (core->container_page_id != ENTITY_NULL_CONTAINER) {
                containerPool.freePage(core->container_page_id);
            }
        }
        registry.release(handle);
    }
    handles_.clear();
}

// ============================================================================
// 高层 Entity API 实现
// ============================================================================

uint32_t SectionEntityData::addEntity(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                       const void* nbtData, uint32_t nbtSize, 
                                       EntityRegistry& registry, BlobStore& blobStore) {
    // 检查是否已存在
    if (findByUUID(uuidHigh, uuidLow, registry) != INVALID_ENTITY_HANDLE) {
        return INVALID_ENTITY_HANDLE;  // 已存在
    }
    
    // 从池中分配 (构造函数会初始化所有字段)
    uint32_t handle = registry.allocate(uuidHigh, uuidLow, typeId);
    if (handle == INVALID_ENTITY_HANDLE) return INVALID_ENTITY_HANDLE;
    
    // 如果有 NBT 数据，存储到 BlobStore
    if (nbtData && nbtSize > 0) {
        EntityCore* core = registry.get(handle);
        if (core) {
            core->nbt_blob_ref = blobStore.intern(nbtData, nbtSize);
        }
    }
    // 否则保持构造函数设置的 ENTITY_NULL_BLOB (0xFFFFFFFF)
    
    // 添加句柄
    addHandle(handle);
    return handle;
}

bool SectionEntityData::updateEntity(uint64_t uuidHigh, uint64_t uuidLow,
                                      const void* nbtData, uint32_t nbtSize,
                                      EntityRegistry& registry, BlobStore& blobStore) {
    uint32_t handle = findByUUID(uuidHigh, uuidLow, registry);
    if (handle == INVALID_ENTITY_HANDLE) return false;
    
    return updateEntityByHandle(handle, nbtData, nbtSize, registry, blobStore);
}

bool SectionEntityData::updateEntityByHandle(uint32_t handle, const void* nbtData, 
                                              uint32_t nbtSize, EntityRegistry& registry, BlobStore& blobStore) {
    if (handle == INVALID_ENTITY_HANDLE) return false;
    if (!hasHandle(handle)) return false;  // 验证 handle 属于此 section
    
    EntityCore* core = registry.get(handle);
    if (!core) return false;
    
    // 释放旧的 NBT
    if (core->nbt_blob_ref != 0xFFFFFFFF) {
        blobStore.release(core->nbt_blob_ref);
    }
    
    // 存储新的 NBT
    if (nbtData && nbtSize > 0) {
        core->nbt_blob_ref = blobStore.intern(nbtData, nbtSize);
    } else {
        core->nbt_blob_ref = 0xFFFFFFFF;
    }
    
    return true;
}

bool SectionEntityData::removeEntity(uint64_t uuidHigh, uint64_t uuidLow,
                                      EntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool) {
    uint32_t handle = findByUUID(uuidHigh, uuidLow, registry);
    if (handle == INVALID_ENTITY_HANDLE) return false;
    
    return removeEntityByHandle(handle, registry, blobStore, containerPool);
}

bool SectionEntityData::removeEntityByHandle(uint32_t handle,
                                              EntityRegistry& registry, BlobStore& blobStore, 
                                              ContainerPagePool& containerPool) {
    if (handle == INVALID_ENTITY_HANDLE) return false;
    
    // 从句柄列表移除 (同时验证 handle 属于此 section)
    if (!removeHandle(handle)) return false;
    
    // 释放 NBT blob
    EntityCore* core = registry.get(handle);
    if (core) {
        if (core->nbt_blob_ref != 0xFFFFFFFF) {
            blobStore.release(core->nbt_blob_ref);
        }
        // 释放容器页
        if (core->container_page_id != 0xFFFFFFFF) {
            containerPool.freePage(core->container_page_id);
        }
    }
    
    // 释放池中的对象
    registry.release(handle);
    
    return true;
}

const void* SectionEntityData::getEntityNbt(uint64_t uuidHigh, uint64_t uuidLow, 
                                             uint32_t* outSize, EntityRegistry& registry, BlobStore& blobStore) const {
    uint32_t handle = findByUUID(uuidHigh, uuidLow, registry);
    return getEntityNbtByHandle(handle, outSize, registry, blobStore);
}

const void* SectionEntityData::getEntityNbtByHandle(uint32_t handle, uint32_t* outSize,
                                                     EntityRegistry& registry, BlobStore& blobStore) const {
    if (outSize) *outSize = 0;
    if (handle == INVALID_ENTITY_HANDLE) return nullptr;
    
    const EntityCore* core = registry.get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) return nullptr;
    
    return blobStore.get(core->nbt_blob_ref, outSize);
}

uint32_t SectionEntityData::getEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, EntityRegistry& registry) const {
    uint32_t handle = findByUUID(uuidHigh, uuidLow, registry);
    return getEntityContainerByHandle(handle, registry);
}

uint32_t SectionEntityData::getEntityContainerByHandle(uint32_t handle, EntityRegistry& registry) const {
    if (handle == INVALID_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const EntityCore* core = registry.get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

bool SectionEntityData::setEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, 
                                            uint32_t pageId, EntityRegistry& registry) {
    uint32_t handle = findByUUID(uuidHigh, uuidLow, registry);
    return setEntityContainerByHandle(handle, pageId, registry);
}

bool SectionEntityData::setEntityContainerByHandle(uint32_t handle, uint32_t pageId, EntityRegistry& registry) {
    if (handle == INVALID_ENTITY_HANDLE) return false;
    
    EntityCore* core = registry.get(handle);
    if (!core) return false;
    
    core->container_page_id = pageId;
    return true;
}

// ============================================================================
// 序列化实现
// ============================================================================

size_t SectionEntityData::getSerializedSize(EntityRegistry& registry, BlobStore& blobStore) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 基础: 4 字节数量
    size_t size = 4;
    
    for (uint32_t handle : handles_) {
        const EntityCore* core = registry.get(handle);
        if (!core) continue;
        
        // EntityCore (64 字节)
        size += sizeof(EntityCore);
        
        // NBT 数据大小 (4 字节) + 数据
        size += 4;
        if (core->nbt_blob_ref != ENTITY_NULL_BLOB) {
            uint32_t nbtSize = 0;
            blobStore.get(core->nbt_blob_ref, &nbtSize);
            size += nbtSize;
        }
    }
    
    return size;
}

size_t SectionEntityData::serialize(void* buffer, size_t bufferSize, 
                                     EntityRegistry& registry, BlobStore& blobStore) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    uint8_t* end = ptr + bufferSize;
    
    // 写入实体数量
    if (ptr + 4 > end) return 0;
    uint32_t count = static_cast<uint32_t>(handles_.size());
    std::memcpy(ptr, &count, 4);
    ptr += 4;
    
    for (uint32_t handle : handles_) {
        const EntityCore* core = registry.get(handle);
        if (!core) continue;
        
        // 1. 写入 EntityCore (64 字节)
        if (ptr + sizeof(EntityCore) > end) return 0;
        std::memcpy(ptr, core, sizeof(EntityCore));
        ptr += sizeof(EntityCore);
        
        // 2. 写入 NBT 数据
        uint32_t nbtSize = 0;
        const void* nbtData = nullptr;
        if (core->nbt_blob_ref != ENTITY_NULL_BLOB) {
            nbtData = blobStore.get(core->nbt_blob_ref, &nbtSize);
        }
        
        if (ptr + 4 > end) return 0;
        std::memcpy(ptr, &nbtSize, 4);
        ptr += 4;
        
        if (nbtSize > 0 && nbtData) {
            if (ptr + nbtSize > end) return 0;
            std::memcpy(ptr, nbtData, nbtSize);
            ptr += nbtSize;
        }
    }
    
    return static_cast<size_t>(ptr - static_cast<uint8_t*>(buffer));
}

bool SectionEntityData::deserialize(const void* buffer, size_t bufferSize,
                                     EntityRegistry& registry, BlobStore& blobStore) {
    if (bufferSize < 4) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(buffer);
    const uint8_t* end = ptr + bufferSize;
    
    // 读取数量
    uint32_t count;
    std::memcpy(&count, ptr, 4);
    ptr += 4;
    
    std::lock_guard<SpinLock> lock(mutex_);
    handles_.clear();
    handles_.reserve(count);
    
    for (uint32_t i = 0; i < count; i++) {
        // 检查是否有足够空间读取 EntityCore
        if (ptr + sizeof(EntityCore) > end) return false;
        
        // 1. 读取 EntityCore
        EntityCore tempCore;
        std::memcpy(&tempCore, ptr, sizeof(EntityCore));
        ptr += sizeof(EntityCore);
        
        // 2. 读取 NBT 大小
        if (ptr + 4 > end) return false;
        uint32_t nbtSize;
        std::memcpy(&nbtSize, ptr, 4);
        ptr += 4;
        
        // 读取 NBT 数据
        const void* nbtData = nullptr;
        if (nbtSize > 0) {
            if (ptr + nbtSize > end) return false;
            nbtData = ptr;
            ptr += nbtSize;
        }
        
        // 3. 分配新的 EntityCore
        uint32_t handle = registry.allocate(
            tempCore.uuid_high, tempCore.uuid_low, tempCore.type_id);
        if (handle == 0xFFFFFFFF) continue;
        
        // 4. 复制属性到新分配的 EntityCore
        EntityCore* core = registry.get(handle);
        if (!core) {
            registry.release(handle);
            continue;
        }
        
        // 复制位置和运动属性
        core->pos_x = tempCore.pos_x;
        core->pos_y = tempCore.pos_y;
        core->pos_z = tempCore.pos_z;
        core->motion_x = tempCore.motion_x;
        core->motion_y = tempCore.motion_y;
        core->motion_z = tempCore.motion_z;
        core->bb_width = tempCore.bb_width;
        core->bb_height = tempCore.bb_height;
        
        // 保留原始 container_page_id (之后由 remapContainerIds 重映射)
        core->container_page_id = tempCore.container_page_id;
        
        // 5. 存储 NBT 到 BlobStore
        if (nbtData && nbtSize > 0) {
            core->nbt_blob_ref = blobStore.intern(nbtData, nbtSize);
        }
        
        handles_.push_back(handle);
    }
    
    return true;
}

} // namespace crust
