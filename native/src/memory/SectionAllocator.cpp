/**
 * SectionAllocator 实现
 */

#include "memory/SectionAllocator.h"
#include <atomic>

namespace crust {

static std::atomic<size_t> s_allocated_count{0};

SectionData* SectionAllocator::allocate() {
    void* mem = memory::allocate_aligned(sizeof(SectionData), SECTION_ALIGNMENT);
    if (mem) {
        s_allocated_count.fetch_add(1, std::memory_order_relaxed);
    }
    return static_cast<SectionData*>(mem);
}

void SectionAllocator::deallocate(SectionData* section) {
    if (section) {
        memory::deallocate_aligned(section);
        s_allocated_count.fetch_sub(1, std::memory_order_relaxed);
    }
}

SectionData* SectionAllocator::allocateEmpty() {
    SectionData* section = allocate();
    if (section) {
        section->initEmpty();
    }
    return section;
}

size_t SectionAllocator::getAllocatedCount() {
    return s_allocated_count.load(std::memory_order_relaxed);
}

} // namespace crust
