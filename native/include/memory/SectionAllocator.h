/**
 * SectionAllocator - Section 对齐内存分配器
 */

#ifndef CRUST_SECTION_ALLOCATOR_H
#define CRUST_SECTION_ALLOCATOR_H

#include "SectionData.h"
#include "Allocator.h"
#include <cstddef>

namespace crust {

/**
 * Section 内存分配器
 * 
 * 提供 64 字节对齐的 Section 内存分配
 */
class SectionAllocator {
public:
    /** 分配一个 SectionData */
    static SectionData* allocate();
    
    /** 释放一个 SectionData */
    static void deallocate(SectionData* section);
    
    /** 分配并初始化为空 Section */
    static SectionData* allocateEmpty();
    
    /** 获取已分配数量（调试用） */
    static size_t getAllocatedCount();
};

} // namespace crust

#endif // CRUST_SECTION_ALLOCATOR_H
