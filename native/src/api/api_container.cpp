/**
 * api_container.cpp - Container Storage API 实现
 * 
 * Per-World 隔离版本 - 使用 WorldContext 的池
 */

#include "crust_api.h"
#include "memory/ContainerStorage.h"
#include "world/World.h"

using namespace crust;

// 辅助函数：获取 World 的容器页池
static ContainerPagePool* getContainerPool(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return &world->getContext().getContainerPagePool();
}

// 辅助函数：获取 World 的 BlobStore
static BlobStore* getBlobStore(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return &world->getContext().getBlobStore();
}

extern "C" {

// ============================================================================
// Container Page API (Per-World)
// ============================================================================

CRUST_API uint32_t crust_allocContainerPage(int worldId, uint8_t slotCount, uint32_t ownerId) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return CONTAINER_NULL_REF;
    return pool->allocPage(slotCount, ownerId);
}

CRUST_API void crust_freeContainerPage(int worldId, uint32_t pageId) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (pool) pool->freePage(pageId);
}

CRUST_API int crust_getContainerSlotCount(int worldId, uint32_t pageId) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return 0;
    const PageHeader* header = pool->getPageHeader(pageId);
    return header ? header->slot_count : 0;
}

CRUST_API void* crust_getContainerSlotsPtr(int worldId, uint32_t pageId, uint8_t* outSlotCount) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return nullptr;
    return pool->getSlots(pageId, outSlotCount);
}

CRUST_API int crust_setContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex,
                                      uint16_t itemId, uint8_t count, uint8_t flags,
                                      uint32_t auxValue, uint32_t extraRef) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return 0;
    SlotData* slot = pool->getSlot(pageId, slotIndex);
    if (!slot) return 0;
    
    slot->item_id = itemId;
    slot->count = count;
    slot->flags = flags;
    slot->aux_value = auxValue;
    slot->extra_ref = extraRef;
    slot->reserved = 0;
    
    return 1;
}

CRUST_API int crust_getContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex,
                                      uint16_t* outItemId, uint8_t* outCount, uint8_t* outFlags,
                                      uint32_t* outAuxValue, uint32_t* outExtraRef) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return 0;
    const SlotData* slot = pool->getSlot(pageId, slotIndex);
    if (!slot) return 0;
    
    if (outItemId) *outItemId = slot->item_id;
    if (outCount) *outCount = slot->count;
    if (outFlags) *outFlags = slot->flags;
    if (outAuxValue) *outAuxValue = slot->aux_value;
    if (outExtraRef) *outExtraRef = slot->extra_ref;
    
    return 1;
}

CRUST_API void crust_clearContainerSlot(int worldId, uint32_t pageId, uint8_t slotIndex) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return;
    SlotData* slot = pool->getSlot(pageId, slotIndex);
    if (slot) {
        slot->clear();
    }
}

CRUST_API void crust_clearContainer(int worldId, uint32_t pageId) {
    ContainerPagePool* pool = getContainerPool(worldId);
    if (!pool) return;
    uint8_t slotCount;
    SlotData* slots = pool->getSlots(pageId, &slotCount);
    if (slots) {
        for (uint8_t i = 0; i < slotCount; ++i) {
            slots[i].clear();
        }
    }
}

// ============================================================================
// BlobStore API (Per-World)
// ============================================================================

CRUST_API uint32_t crust_internBlob(int worldId, const void* data, uint32_t size) {
    if (!data || size == 0) return CONTAINER_NULL_REF;
    BlobStore* store = getBlobStore(worldId);
    if (!store) return CONTAINER_NULL_REF;
    return store->intern(data, size);
}

CRUST_API const void* crust_getBlob(int worldId, uint32_t blobId, uint32_t* outSize) {
    BlobStore* store = getBlobStore(worldId);
    if (!store) return nullptr;
    return store->get(blobId, outSize);
}

CRUST_API void crust_addBlobRef(int worldId, uint32_t blobId) {
    BlobStore* store = getBlobStore(worldId);
    if (store) store->addRef(blobId);
}

CRUST_API void crust_releaseBlobRef(int worldId, uint32_t blobId) {
    BlobStore* store = getBlobStore(worldId);
    if (store) store->release(blobId);
}

} // extern "C"
