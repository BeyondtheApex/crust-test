/**
 * SectionAllocator - Section 对齐内存分配器
 * 
 * 现在作为 SectionDataPool 的门面 (Facade)
 * 提供向后兼容的 API
 */

#ifndef CRUST_SECTION_ALLOCATOR_H
#define CRUST_SECTION_ALLOCATOR_H

#include "SectionData.h"
#include <cstddef>

namespace crust {

/**
 * Section 内存分配器
 * 
 * 提供 128 字节对齐的 Section 内存分配
 * 内部委托给 SectionDataPool 实现对象池管理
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
