/**
 * Memory Allocator - mimalloc 包装层
 * 
 * 提供统一的内存分配接口
 * 
 * 当 CRUST_USE_MIMALLOC 定义时使用 mimalloc
 * 否则使用标准 malloc/free
 */

#ifndef CRUST_MEMORY_ALLOCATOR_H
#define CRUST_MEMORY_ALLOCATOR_H

#include <cstddef>
#include <cstdlib>
#include <cstring>  // for std::memcpy
#include <new>      // for std::bad_alloc

#ifdef CRUST_USE_MIMALLOC
#include <mimalloc.h>
#endif

namespace crust {
namespace memory {

/**
 * 分配内存
 */
inline void* allocate(size_t size) {
#ifdef CRUST_USE_MIMALLOC
    return mi_malloc(size);
#else
    return std::malloc(size);
#endif
}

/**
 * 释放内存
 */
inline void deallocate(void* ptr) {
#ifdef CRUST_USE_MIMALLOC
    mi_free(ptr);
#else
    std::free(ptr);
#endif
}

/**
 * 重新分配内存
 */
inline void* reallocate(void* ptr, size_t new_size) {
#ifdef CRUST_USE_MIMALLOC
    return mi_realloc(ptr, new_size);
#else
    return std::realloc(ptr, new_size);
#endif
}

/**
 * 分配对齐内存
 * 
 * @note std::aligned_alloc 要求 size 必须是 alignment 的倍数
 *       mimalloc 和 _aligned_malloc 会自动向上取整
 */
inline void* allocate_aligned(size_t size, size_t alignment) {
#ifdef CRUST_USE_MIMALLOC
    return mi_malloc_aligned(size, alignment);
#elif defined(_WIN32)
    return _aligned_malloc(size, alignment);
#else
    // std::aligned_alloc 要求 size 是 alignment 的倍数，需手动向上取整
    size_t aligned_size = (size + alignment - 1) / alignment * alignment;
    return std::aligned_alloc(alignment, aligned_size);
#endif
}

/**
 * 释放对齐内存
 */
inline void deallocate_aligned(void* ptr) {
#ifdef CRUST_USE_MIMALLOC
    mi_free(ptr);
#elif defined(_WIN32)
    _aligned_free(ptr);
#else
    std::free(ptr);
#endif
}

/**
 * 重新分配对齐内存
 * 
 * @note 标准库没有 aligned_realloc，需手动实现
 */
inline void* reallocate_aligned(void* ptr, size_t new_size, size_t alignment) {
#ifdef CRUST_USE_MIMALLOC
    return mi_realloc_aligned(ptr, new_size, alignment);
#elif defined(_WIN32)
    return _aligned_realloc(ptr, new_size, alignment);
#else
    // 标准库无 aligned_realloc，需手动实现
    if (!ptr) {
        return allocate_aligned(new_size, alignment);
    }
    if (new_size == 0) {
        deallocate_aligned(ptr);
        return nullptr;
    }
    void* new_ptr = allocate_aligned(new_size, alignment);
    if (new_ptr) {
        // 无法知道旧指针的大小，假设调用者保证 new_size >= old_size
        std::memcpy(new_ptr, ptr, new_size);
        deallocate_aligned(ptr);
    }
    return new_ptr;
#endif
}

/**
 * 分配清零内存
 */
inline void* allocate_zeroed(size_t size) {
#ifdef CRUST_USE_MIMALLOC
    return mi_zalloc(size);
#else
    return std::calloc(1, size);
#endif
}

/**
 * 分配清零的数组内存
 */
inline void* allocate_array(size_t count, size_t elem_size) {
#ifdef CRUST_USE_MIMALLOC
    return mi_calloc(count, elem_size);
#else
    return std::calloc(count, elem_size);
#endif
}

/**
 * 分配 C++ 对象内存（用于自定义 operator new）
 */
inline void* allocate_object(size_t size) {
#ifdef CRUST_USE_MIMALLOC
    void* p = mi_malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
#else
    void* p = std::malloc(size);
    if (!p) throw std::bad_alloc();
    return p;
#endif
}

/**
 * 释放 C++ 对象内存（用于自定义 operator delete）
 */
inline void deallocate_object(void* ptr) noexcept {
#ifdef CRUST_USE_MIMALLOC
    mi_free(ptr);
#else
    std::free(ptr);
#endif
}

} // namespace memory
} // namespace crust

#endif // CRUST_MEMORY_ALLOCATOR_H
