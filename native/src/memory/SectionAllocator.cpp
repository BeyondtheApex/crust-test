/**
 * SectionAllocator 实现
 * 
 * 现在委托给 SectionDataPool 管理内存
 */

#include "memory/SectionAllocator.h"
#include "memory/SectionDataPool.h"

namespace crust {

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
