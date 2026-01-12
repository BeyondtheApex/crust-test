/**
 * SectionComplexData.cpp - 方块实体句柄存储实现
 */

#include "memory/SectionComplexData.h"
#include "memory/ContainerStorage.h"

namespace crust {

// ============================================================================
// 生命周期
// ============================================================================

void SectionComplexData::clearAndRelease(BlockEntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    for (uint32_t handle : handles_) {
        BlockEntityCore* core = registry.get(handle);
        if (core) {
            // 释放 NBT blob
            if (core->nbt_blob_ref != BLOCK_ENTITY_NULL_BLOB) {
                blobStore.release(core->nbt_blob_ref);
            }
            // 释放容器页
            if (core->container_page_id != BLOCK_ENTITY_NULL_CONTAINER) {
                containerPool.freePage(core->container_page_id);
            }
        }
        registry.release(handle);
    }
    handles_.clear();
}

// ============================================================================
// Thread-local Scratchpad
// ============================================================================

namespace {
    constexpr size_t DEFAULT_SCRATCHPAD_SIZE = 4096;
    thread_local std::vector<uint8_t> t_scratchpad;
    thread_local uint32_t t_scratchpad_used = 0;
}

void* SectionComplexData::allocateScratchpad(uint32_t size) {
    if (size > DEFAULT_SCRATCHPAD_SIZE) {
        t_scratchpad.resize(size);
    } else if (t_scratchpad.size() < DEFAULT_SCRATCHPAD_SIZE) {
        t_scratchpad.resize(DEFAULT_SCRATCHPAD_SIZE);
    }
    
    t_scratchpad_used = size;
    return t_scratchpad.data();
}

void* SectionComplexData::getScratchpadPtr() {
    return t_scratchpad.data();
}

uint32_t SectionComplexData::getScratchpadUsed() {
    return t_scratchpad_used;
}

bool SectionComplexData::commitScratchpad(int localX, int localY, int localZ, 
                                           uint32_t actualSize, BlockEntityRegistry& registry, BlobStore& blobStore) {
    if (actualSize > t_scratchpad.size()) return false;
    
    uint32_t handle = setBlockEntity(localX, localY, localZ, 
                                      t_scratchpad.data(), actualSize, registry, blobStore);
    t_scratchpad_used = 0;
    return handle != INVALID_BLOCK_ENTITY_HANDLE;
}

void SectionComplexData::discardScratchpad() {
    t_scratchpad_used = 0;
}

// ============================================================================
// BlockEntity 操作
// ============================================================================

uint32_t SectionComplexData::setBlockEntity(int localX, int localY, int localZ, 
                                             const void* nbtData, uint32_t nbtSize,
                                             BlockEntityRegistry& registry, BlobStore& blobStore) {
    // 先查找是否已存在
    uint32_t existingHandle = findByLocalPosition(localX, localY, localZ, registry);
    
    if (existingHandle != INVALID_BLOCK_ENTITY_HANDLE) {
        // 更新现有的
        BlockEntityCore* core = registry.get(existingHandle);
        if (core) {
            // 释放旧的 NBT blob
            if (core->nbt_blob_ref != 0xFFFFFFFF) {
                blobStore.release(core->nbt_blob_ref);
            }
            // 存储新的 NBT
            if (nbtData && nbtSize > 0) {
                core->nbt_blob_ref = blobStore.intern(nbtData, nbtSize);
            } else {
                core->nbt_blob_ref = 0xFFFFFFFF;
            }
            return existingHandle;
        }
    }
    
    // 创建新的方块实体 (localX/Y/Z 用作世界坐标, 后续需要由调用者更新)
    uint32_t handle = registry.allocate(localX, localY, localZ, 0, 0);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return INVALID_BLOCK_ENTITY_HANDLE;
    
    BlockEntityCore* core = registry.get(handle);
    if (!core) {
        registry.release(handle);
        return INVALID_BLOCK_ENTITY_HANDLE;
    }
    
    // 存储 NBT
    if (nbtData && nbtSize > 0) {
        core->nbt_blob_ref = blobStore.intern(nbtData, nbtSize);
    } else {
        core->nbt_blob_ref = 0xFFFFFFFF;
    }
    
    // 添加句柄
    addHandle(handle);
    return handle;
}

const void* SectionComplexData::getBlockEntity(int localX, int localY, int localZ, 
                                                uint32_t* outSize, BlockEntityRegistry& registry, BlobStore& blobStore) const {
    uint32_t handle = findByLocalPosition(localX, localY, localZ, registry);
    return getBlockEntityNbtByHandle(handle, outSize, registry, blobStore);
}

bool SectionComplexData::removeBlockEntity(int localX, int localY, int localZ,
                                           BlockEntityRegistry& registry, BlobStore& blobStore, ContainerPagePool& containerPool) {
    uint32_t handle = findByLocalPosition(localX, localY, localZ, registry);
    return removeBlockEntityByHandle(handle, registry, blobStore, containerPool);
}

bool SectionComplexData::copyBlockEntityNbt(int localX, int localY, int localZ,
                                             uint8_t* outBuffer, uint32_t maxSize, 
                                             uint32_t* outActualSize, BlockEntityRegistry& registry, BlobStore& blobStore) const {
    if (outActualSize) *outActualSize = 0;
    
    uint32_t handle = findByLocalPosition(localX, localY, localZ, registry);
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
    
    const BlockEntityCore* core = registry.get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) return false;
    
    uint32_t blobSize = 0;
    const void* blobData = blobStore.get(core->nbt_blob_ref, &blobSize);
    if (!blobData || blobSize == 0) return false;
    
    if (outActualSize) *outActualSize = blobSize;
    
    if (outBuffer && maxSize > 0) {
        uint32_t copySize = (blobSize < maxSize) ? blobSize : maxSize;
        std::memcpy(outBuffer, blobData, copySize);
    }
    
    return true;
}

// ============================================================================
// Handle-based BlockEntity 操作
// ============================================================================

bool SectionComplexData::updateBlockEntityByHandle(uint32_t handle, 
                                                    const void* nbtData, uint32_t nbtSize,
                                                    BlockEntityRegistry& registry, BlobStore& blobStore) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
    if (!hasHandle(handle)) return false;  // 验证 handle 属于此 section
    
    BlockEntityCore* core = registry.get(handle);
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

const void* SectionComplexData::getBlockEntityNbtByHandle(uint32_t handle, 
                                                           uint32_t* outSize,
                                                           BlockEntityRegistry& registry, BlobStore& blobStore) const {
    if (outSize) *outSize = 0;
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return nullptr;
    
    const BlockEntityCore* core = registry.get(handle);
    if (!core || core->nbt_blob_ref == 0xFFFFFFFF) return nullptr;
    
    return blobStore.get(core->nbt_blob_ref, outSize);
}

bool SectionComplexData::removeBlockEntityByHandle(uint32_t handle,
                                                    BlockEntityRegistry& registry, BlobStore& blobStore,
                                                    ContainerPagePool& containerPool) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
    
    // 从句柄列表移除 (同时验证 handle 属于此 section)
    if (!removeHandle(handle)) return false;
    
    // 释放 NBT blob
    BlockEntityCore* core = registry.get(handle);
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

uint32_t SectionComplexData::getBlockEntityContainerByHandle(uint32_t handle, BlockEntityRegistry& registry) const {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return 0xFFFFFFFF;
    
    const BlockEntityCore* core = registry.get(handle);
    return core ? core->container_page_id : 0xFFFFFFFF;
}

bool SectionComplexData::setBlockEntityContainerByHandle(uint32_t handle, uint32_t pageId, BlockEntityRegistry& registry) {
    if (handle == INVALID_BLOCK_ENTITY_HANDLE) return false;
    
    BlockEntityCore* core = registry.get(handle);
    if (!core) return false;
    
    core->container_page_id = pageId;
    return true;
}

// ============================================================================
// 序列化实现
// ============================================================================

/**
 * 方块实体序列化格式:
 * 
 * ┌─────────────────────────────────────────────────────────────┐
 * │ Header (4 bytes)                                             │
 * │  [0-3]   block_entity_count: uint32                          │
 * ├─────────────────────────────────────────────────────────────┤
 * │ 对于每个方块实体:                                             │
 * │  [0-31]  BlockEntityCore: 32 bytes (完整属性)                │
 * │          - 注意: nbt_blob_ref 和 container_page_id 是原始 ID │
 * │  [32-35] nbt_size: uint32 (NBT 数据大小, 0 = 无 NBT)         │
 * │  [36+]   nbt_data: nbt_size bytes (如果 nbt_size > 0)        │
 * └─────────────────────────────────────────────────────────────┘
 * 
 * 注意: 
 * - container_page_id 只保存原始 ID，容器数据由 ContainerSerializer 统一序列化
 * - 反序列化后需调用 remapContainerIds() 重映射容器 ID
 */

size_t SectionComplexData::getSerializedSize(BlockEntityRegistry& registry, BlobStore& blobStore) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 基础: 4 字节数量
    size_t size = 4;
    
    for (uint32_t handle : handles_) {
        const BlockEntityCore* core = registry.get(handle);
        if (!core) continue;
        
        // BlockEntityCore (32 字节)
        size += sizeof(BlockEntityCore);
        
        // NBT 数据大小 (4 字节) + 数据
        size += 4;
        if (core->nbt_blob_ref != BLOCK_ENTITY_NULL_BLOB) {
            uint32_t nbtSize = 0;
            blobStore.get(core->nbt_blob_ref, &nbtSize);
            size += nbtSize;
        }
    }
    
    return size;
}

size_t SectionComplexData::serialize(void* buffer, size_t bufferSize, BlockEntityRegistry& registry, BlobStore& blobStore) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    uint8_t* end = ptr + bufferSize;
    
    // 写入方块实体数量
    if (ptr + 4 > end) return 0;
    uint32_t count = static_cast<uint32_t>(handles_.size());
    std::memcpy(ptr, &count, 4);
    ptr += 4;
    
    for (uint32_t handle : handles_) {
        const BlockEntityCore* core = registry.get(handle);
        if (!core) continue;
        
        // 1. 写入 BlockEntityCore (32 字节)
        if (ptr + sizeof(BlockEntityCore) > end) return 0;
        std::memcpy(ptr, core, sizeof(BlockEntityCore));
        ptr += sizeof(BlockEntityCore);
        
        // 2. 写入 NBT 数据
        uint32_t nbtSize = 0;
        const void* nbtData = nullptr;
        if (core->nbt_blob_ref != BLOCK_ENTITY_NULL_BLOB) {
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

bool SectionComplexData::deserialize(const void* buffer, size_t bufferSize, BlockEntityRegistry& registry, BlobStore& blobStore) {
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
        // 检查是否有足够空间读取 BlockEntityCore
        if (ptr + sizeof(BlockEntityCore) > end) return false;
        
        // 1. 读取 BlockEntityCore
        BlockEntityCore tempCore;
        std::memcpy(&tempCore, ptr, sizeof(BlockEntityCore));
        ptr += sizeof(BlockEntityCore);
        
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
        
        // 3. 分配新的 BlockEntityCore
        uint32_t handle = registry.allocate(
            tempCore.world_x, tempCore.world_y, tempCore.world_z,
            tempCore.world_id, tempCore.type_id);
        if (handle == 0xFFFFFFFF) continue;
        
        // 4. 复制属性到新分配的 BlockEntityCore
        BlockEntityCore* core = registry.get(handle);
        if (!core) {
            registry.release(handle);
            continue;
        }
        
        // 复制其他属性
        core->block_state = tempCore.block_state;
        core->flags = tempCore.flags;
        core->tick_priority = tempCore.tick_priority;
        core->tick_delay = tempCore.tick_delay;
        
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
