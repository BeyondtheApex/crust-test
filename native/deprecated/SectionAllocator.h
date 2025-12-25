/**
 * SectionAllocator - Section 对齐内存分配器
 * 
 * 现在作为 SectionDataPool 的门面 (Facade)
 * 提供向后兼容的 API
 */

#ifndef CRUST_SECTION_ALLOCATOR_H
#define CRUST_SECTION_ALLOCATOR_H

#include "SectionData.h"
#include "SectionDataPool.h"
#include <cstddef>
#include <utility>

namespace crust {

/**
 * Section 内存分配器
 * 
 * 提供 128 字节对齐的 Section 内存分配
 * 内部委托给 SectionDataPool 实现对象池管理
 */
class SectionAllocator {
public:
    // ========================================================================
    // Handle-First API (推荐使用)
    // ========================================================================
    
    /** 
     * 仅分配句柄 (不返回指针)
     * 最高效的分配方式
     */
    static uint32_t allocateHandleOnly();
    
    /**
     * 分配并返回 (指针, 句柄) 对
     * 当需要同时使用指针和句柄时使用
     */
    static std::pair<SectionData*, uint32_t> allocateWithHandle();
    
    /**
     * 分配空白初始化的 SectionData 并返回 (指针, 句柄) 对
     */
    static std::pair<SectionData*, uint32_t> allocateEmptyWithHandle();
    
    /**
     * 通过句柄释放
     */
    static void deallocateHandle(uint32_t handle);
    
    // ========================================================================
    // 句柄转换 API
    // ========================================================================
    
    /** 句柄转指针 */
    static SectionData* handleToPtr(uint32_t handle);
    
    /** 指针转句柄 */
    static uint32_t ptrToHandle(SectionData* ptr);
    
    // ========================================================================
    // 传统 API (向后兼容)
    // ========================================================================
    
    /** 分配一个 SectionData */
    static SectionData* allocate();
    
    /** 释放一个 SectionData */
    static void deallocate(SectionData* section);
    
    /** 分配并初始化为空 Section */
    static SectionData* allocateEmpty();
    
    /** 获取已分配数量（调试用） */
    static size_t getAllocatedCount();
    
    /** 无效句柄常量 */
    static constexpr uint32_t INVALID_HANDLE = SectionDataPool::INVALID_HANDLE;
};

} // namespace crust

#endif // CRUST_SECTION_ALLOCATOR_H
