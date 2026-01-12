/**
 * UnifiedComplexDataStore - UnifiedComplexData Per-World 存储管理
 * 
 * 设计目标:
 * 1. 替代分散的全局 map (g_entityDataMap, g_tickDataMap 等)
 * 2. 通过 Section.unified_complex_id_ 统一索引
 * 3. 16-shard 并行设计，减少锁竞争
 * 4. Section 卸载时自动清理关联数据
 * 5. Per-World 隔离 - 每个 World 拥有独立的 Store
 * 
 * 性能优化:
 * - get() 无锁读取：调用者需保证 ID 的生命周期安全
 * - allocate/release 使用 SpinLock：减少锁等待开销
 * 
 * 使用方式:
 * - 通过 WorldContext::getComplexDataStore() 获取 Per-World 实例
 * - 不再使用全局单例 instance()
 */

#ifndef CRUST_UNIFIED_COMPLEX_DATA_STORE_H
#define CRUST_UNIFIED_COMPLEX_DATA_STORE_H

#include <cstdint>
#include <vector>
#include <atomic>
#include <memory>
#include "UnifiedComplexData.h"
#include "Allocator.h"  // SpinLock

namespace crust {

/**
 * UnifiedComplexData Per-World 存储
 * 
 * 每个 World 拥有独立实例，通过 WorldContext 管理
 * 通过 uint32_t complex_id 索引到 UnifiedComplexData
 */
class UnifiedComplexDataStore {
public:
    // 公共构造/析构 - 由 WorldContext 管理生命周期
    UnifiedComplexDataStore();
    ~UnifiedComplexDataStore();
    
    // 禁止拷贝
    UnifiedComplexDataStore(const UnifiedComplexDataStore&) = delete;
    UnifiedComplexDataStore& operator=(const UnifiedComplexDataStore&) = delete;
    
    // ========================================================================
    // 分配/释放
    // ========================================================================
    
    /**
     * 分配新的 UnifiedComplexData，返回 complex_id
     */
    uint32_t allocate();
    
    /**
     * 释放指定的 UnifiedComplexData
     */
    void release(uint32_t id);
    
    // ========================================================================
    // 访问
    // ========================================================================
    
    /**
     * 获取 UnifiedComplexData (可写)
     * 不存在返回 nullptr
     * 
     * @warning 无锁读取! 调用者必须保证：
     *          1. ID 有效期内不会被其他线程 release()
     *          2. 在游戏主循环中，release 统一在帧末尾 Cleanup 阶段进行
     */
    UnifiedComplexData* get(uint32_t id);
    
    /**
     * 获取 UnifiedComplexData (只读)
     * 
     * @warning 无锁读取! 同 get()，调用者须保证指针有效期内不会 release。
     */
    const UnifiedComplexData* get(uint32_t id) const;
    
    /**
     * 获取或创建 UnifiedComplexData
     * 如果不存在则创建新的并返回
     * 
     * @param id [in/out] 如果为 INVALID_COMPLEX_ID 则分配新 ID
     * @return 非空的 UnifiedComplexData 指针
     */
    UnifiedComplexData* getOrCreate(uint32_t& id);
    
    // ========================================================================
    // 统计/维护
    // ========================================================================
    
    /** 获取已使用数量 */
    size_t getUsedCount() const;
    
    /** 获取总容量 */
    size_t getCapacity() const;
    
    /** 清理所有数据 */
    void clear();
    
    /** 压缩空闲空间 */
    void compact();

private:
    // 16-shard 设计
    static constexpr size_t SHARD_COUNT = 16;
    static constexpr size_t SHARD_MASK = SHARD_COUNT - 1;
    
    struct Slot {
        std::unique_ptr<UnifiedComplexData> data;
        std::atomic<bool> used{false};  // 原子标志，支持无锁读取
        
        Slot() = default;
        ~Slot() = default;
        
        // 禁止拷贝
        Slot(const Slot&) = delete;
        Slot& operator=(const Slot&) = delete;
        
        // 允许移动
        Slot(Slot&& other) noexcept
            : data(std::move(other.data))
            , used(other.used.load(std::memory_order_relaxed)) {}
        
        Slot& operator=(Slot&& other) noexcept {
            if (this != &other) {
                data = std::move(other.data);
                used.store(other.used.load(std::memory_order_relaxed), std::memory_order_relaxed);
            }
            return *this;
        }
    };
    
    struct Shard {
        std::vector<Slot> slots;
        std::vector<size_t> free_list;  // 本地索引
        mutable SpinLock spinlock;  // SpinLock 替代 mutex (在 crust 命名空间)
    };
    
    Shard shards_[SHARD_COUNT];
    
    // 全局 ID 计数器
    std::atomic<uint32_t> next_id_{0};
    
    // ID 编解码
    static size_t getShardIndex(uint32_t id) { return id & SHARD_MASK; }
    static size_t getLocalIndex(uint32_t id) { return id >> 4; }
    static uint32_t makeId(size_t shardIdx, size_t localIdx) {
        return static_cast<uint32_t>((localIdx << 4) | shardIdx);
    }
};

} // namespace crust

#endif // CRUST_UNIFIED_COMPLEX_DATA_STORE_H
