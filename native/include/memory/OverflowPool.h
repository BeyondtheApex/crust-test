/**
 * OverflowPool - 统一的溢出存储分配池
 * 
 * 设计目标:
 * 1. 管理 SectionTickData 和 SectionEntityData 的 overflow vector
 * 2. 减少 vector 对象的创建/销毁开销
 * 3. 统一的内存分配策略（使用 Allocator.h）
 * 4. 线程安全的分配/回收
 * 
 * 使用场景:
 * - SectionTickData: 当 Tick 数量超过 128 时
 * - SectionEntityData: 当 Entity 数量超过 8 时
 */

#ifndef CRUST_OVERFLOW_POOL_H
#define CRUST_OVERFLOW_POOL_H

#include <vector>
#include <mutex>
#include <memory>
#include <atomic>
#include <type_traits>
#include "Allocator.h"

namespace crust {

// ============================================================================
// CrustAllocator - 自定义 STL 分配器 (使用 mimalloc)
// ============================================================================

/**
 * 自定义 STL 分配器
 * 
 * 确保 std::vector 等容器使用 crust::memory 分配函数
 */
template <typename T>
class CrustAllocator {
public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using propagate_on_container_move_assignment = std::true_type;
    using is_always_equal = std::true_type;
    
    CrustAllocator() noexcept = default;
    
    template <typename U>
    CrustAllocator(const CrustAllocator<U>&) noexcept {}
    
    T* allocate(size_type n) {
        if (n == 0) return nullptr;
        if (n > max_size()) {
            throw std::bad_alloc();
        }
        void* ptr = memory::allocate(n * sizeof(T));
        if (!ptr) {
            throw std::bad_alloc();
        }
        return static_cast<T*>(ptr);
    }
    
    void deallocate(T* ptr, size_type) noexcept {
        memory::deallocate(ptr);
    }
    
    size_type max_size() const noexcept {
        // 使用括号防止 Windows max 宏干扰
        return (std::numeric_limits<size_type>::max)() / sizeof(T);
    }
    
    template <typename U>
    bool operator==(const CrustAllocator<U>&) const noexcept { return true; }
    
    template <typename U>
    bool operator!=(const CrustAllocator<U>&) const noexcept { return false; }
};

// ============================================================================
// OverflowVector - 使用 CrustAllocator 的 vector
// ============================================================================

template <typename T>
using OverflowVector = std::vector<T, CrustAllocator<T>>;

// ============================================================================
// OverflowPool - 溢出 vector 对象池
// ============================================================================

/**
 * 类型无关的溢出池基类
 */
class OverflowPoolBase {
public:
    virtual ~OverflowPoolBase() = default;
    virtual void clear() = 0;
    virtual size_t getPooledCount() const = 0;
    virtual size_t getAllocatedCount() const = 0;
};

/**
 * 类型特定的溢出池
 * 
 * @tparam T 存储的元素类型 (如 TickEntry, EntityIndex)
 */
template <typename T>
class OverflowPool : public OverflowPoolBase {
public:
    using VectorType = OverflowVector<T>;
    using VectorPtr = VectorType*;
    
    static OverflowPool& instance() {
        static OverflowPool pool;
        return pool;
    }
    
    // 禁止拷贝
    OverflowPool(const OverflowPool&) = delete;
    OverflowPool& operator=(const OverflowPool&) = delete;
    
    /**
     * 分配一个 vector
     * 
     * @param reserveCapacity 预留容量
     * @return 新分配或复用的 vector
     */
    VectorPtr allocate(size_t reserveCapacity = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        
        VectorPtr vec = nullptr;
        
        // 尝试从空闲列表获取
        if (!free_list_.empty()) {
            vec = free_list_.back();
            free_list_.pop_back();
            vec->clear();
        } else {
            // 分配新的
            void* mem = memory::allocate(sizeof(VectorType));
            if (!mem) {
                throw std::bad_alloc();
            }
            vec = new (mem) VectorType();
            allocated_count_.fetch_add(1, std::memory_order_relaxed);
        }
        
        if (reserveCapacity > 0 && vec->capacity() < reserveCapacity) {
            vec->reserve(reserveCapacity);
        }
        
        return vec;
    }
    
    /**
     * 归还一个 vector
     */
    void release(VectorPtr vec) {
        if (!vec) return;
        
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 控制空闲列表大小
        if (free_list_.size() < MAX_POOLED) {
            vec->clear();
            // 如果容量过大，缩小以节省内存
            if (vec->capacity() > SHRINK_THRESHOLD) {
                vec->shrink_to_fit();
                vec->reserve(DEFAULT_CAPACITY);
            }
            free_list_.push_back(vec);
        } else {
            // 超过池大小限制，直接销毁
            vec->~VectorType();
            memory::deallocate(vec);
            allocated_count_.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    
    /**
     * 清空池
     */
    void clear() override {
        std::lock_guard<std::mutex> lock(mutex_);
        
        for (auto* vec : free_list_) {
            vec->~VectorType();
            memory::deallocate(vec);
        }
        free_list_.clear();
        allocated_count_.store(0, std::memory_order_relaxed);
    }
    
    size_t getPooledCount() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return free_list_.size();
    }
    
    size_t getAllocatedCount() const override {
        return allocated_count_.load(std::memory_order_relaxed);
    }

private:
    OverflowPool() = default;
    ~OverflowPool() override { clear(); }
    
    // 配置常量
    static constexpr size_t MAX_POOLED = 256;       // 最大池化数量
    static constexpr size_t DEFAULT_CAPACITY = 64;  // 默认预留容量
    static constexpr size_t SHRINK_THRESHOLD = 512; // 超过此容量时缩小
    
    std::vector<VectorPtr> free_list_;
    mutable std::mutex mutex_;
    std::atomic<size_t> allocated_count_{0};
};

// ============================================================================
// 前向声明和辅助函数声明
// ============================================================================

// 前向声明类型
struct TickEntry;
struct EntityIndex;

// 辅助函数声明 (实现在 OverflowPool.cpp 中)
OverflowVector<TickEntry>* allocateTickOverflow(size_t capacity = 64);
void releaseTickOverflow(OverflowVector<TickEntry>* vec);
OverflowVector<EntityIndex>* allocateEntityOverflow(size_t capacity = 16);
void releaseEntityOverflow(OverflowVector<EntityIndex>* vec);

} // namespace crust

#endif // CRUST_OVERFLOW_POOL_H
