/**
 * api_container.cpp - Container Storage API 实现
 */

#include "crust_api.h"
#include "memory/ContainerStorage.h"

using namespace crust;

extern "C" {

// ============================================================================
// Container Page API
// ============================================================================

CRUST_API uint32_t crust_allocContainerPage(uint8_t slotCount, uint32_t ownerId) {
    return ContainerPagePool::instance().allocPage(slotCount, ownerId);
}

CRUST_API void crust_freeContainerPage(uint32_t pageId) {
    ContainerPagePool::instance().freePage(pageId);
}

CRUST_API int crust_getContainerSlotCount(uint32_t pageId) {
    const PageHeader* header = ContainerPagePool::instance().getPageHeader(pageId);
    return header ? header->slot_count : 0;
}

CRUST_API void* crust_getContainerSlotsPtr(uint32_t pageId, uint8_t* outSlotCount) {
    return ContainerPagePool::instance().getSlots(pageId, outSlotCount);
}

CRUST_API int crust_setContainerSlot(uint32_t pageId, uint8_t slotIndex,
                                      uint16_t itemId, uint8_t count, uint8_t flags,
                                      uint32_t auxValue, uint32_t extraRef) {
    SlotData* slot = ContainerPagePool::instance().getSlot(pageId, slotIndex);
    if (!slot) return 0;
    
    slot->item_id = itemId;
    slot->count = count;
    slot->flags = flags;
    slot->aux_value = auxValue;
    slot->extra_ref = extraRef;
    slot->reserved = 0;
    
    return 1;
}

CRUST_API int crust_getContainerSlot(uint32_t pageId, uint8_t slotIndex,
                                      uint16_t* outItemId, uint8_t* outCount, uint8_t* outFlags,
                                      uint32_t* outAuxValue, uint32_t* outExtraRef) {
    const SlotData* slot = ContainerPagePool::instance().getSlot(pageId, slotIndex);
    if (!slot) return 0;
    
    if (outItemId) *outItemId = slot->item_id;
    if (outCount) *outCount = slot->count;
    if (outFlags) *outFlags = slot->flags;
    if (outAuxValue) *outAuxValue = slot->aux_value;
    if (outExtraRef) *outExtraRef = slot->extra_ref;
    
    return 1;
}

CRUST_API void crust_clearContainerSlot(uint32_t pageId, uint8_t slotIndex) {
    SlotData* slot = ContainerPagePool::instance().getSlot(pageId, slotIndex);
    if (slot) {
        slot->clear();
    }
}

CRUST_API void crust_clearContainer(uint32_t pageId) {
    uint8_t slotCount;
    SlotData* slots = ContainerPagePool::instance().getSlots(pageId, &slotCount);
    if (slots) {
        for (uint8_t i = 0; i < slotCount; ++i) {
            slots[i].clear();
        }
    }
}

// ============================================================================
// BlobStore API
// ============================================================================

CRUST_API uint32_t crust_internBlob(const void* data, uint32_t size) {
    if (!data || size == 0) return CONTAINER_NULL_REF;
    return BlobStore::instance().intern(data, size);
}

CRUST_API const void* crust_getBlob(uint32_t blobId, uint32_t* outSize) {
    return BlobStore::instance().get(blobId, outSize);
}

CRUST_API void crust_addBlobRef(uint32_t blobId) {
    BlobStore::instance().addRef(blobId);
}

CRUST_API void crust_releaseBlobRef(uint32_t blobId) {
    BlobStore::instance().release(blobId);
}

} // extern "C"
