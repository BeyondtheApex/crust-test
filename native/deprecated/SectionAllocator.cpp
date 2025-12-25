/**
 * SectionAllocator 实现
 * 
 * 现在委托给 SectionDataPool 管理内存
 */

#include "memory/SectionAllocator.h"
#include "memory/SectionDataPool.h"

namespace crust {

// ============================================================================
// Handle-First API
// ============================================================================

uint32_t SectionAllocator::allocateHandleOnly() {
    return SectionDataPool::getInstance().allocateHandleOnly();
}

std::pair<SectionData*, uint32_t> SectionAllocator::allocateWithHandle() {
    return SectionDataPool::getInstance().allocateWithHandle();
}

std::pair<SectionData*, uint32_t> SectionAllocator::allocateEmptyWithHandle() {
    return SectionDataPool::getInstance().allocateEmptyWithHandle();
}

void SectionAllocator::deallocateHandle(uint32_t handle) {
    SectionDataPool::getInstance().deallocateHandle(handle);
}

// ============================================================================
// 句柄转换 API
// ============================================================================

SectionData* SectionAllocator::handleToPtr(uint32_t handle) {
    return SectionDataPool::getInstance().handleToPtr(handle);
}

uint32_t SectionAllocator::ptrToHandle(SectionData* ptr) {
    return SectionDataPool::getInstance().ptrToHandle(ptr);
}

// ============================================================================
// 传统 API (向后兼容)
// ============================================================================

SectionData* SectionAllocator::allocate() {
    return SectionDataPool::getInstance().allocate();
}

void SectionAllocator::deallocate(SectionData* section) {
    SectionDataPool::getInstance().deallocate(section);
}

SectionData* SectionAllocator::allocateEmpty() {
    return SectionDataPool::getInstance().allocateEmpty();
}

size_t SectionAllocator::getAllocatedCount() {
    return SectionDataPool::getInstance().getAllocatedCount();
}

} // namespace crust
