/**
 * SectionDataPool - Section Data 对象池分配器
 * 
 * 设计目标:
 * - 使用 Arena 分配大块内存 (例如 64MB 一次)
 * - 切分为固定大小的 slot (12416B + 对齐到 128B 边界 = 12544B)
 * - 使用空闲链表 (Free List) 管理已释放的 slot
 * - 减少内存碎片化和系统调用次数
 * - 提供线程安全的分配/释放操作
 * 
 * 内存布局:
 * - 每个 Arena: 连续分配 N 个 slot
 * - 每个 slot: 12544B (12416B SectionData + 128B 对齐补齐)
 * - 空闲 slot 通过侵入式链表连接 (slot 首 8 字节存储 next 指针)
 */

#ifndef CRUST_SECTION_DATA_POOL_H
#define CRUST_SECTION_DATA_POOL_H

#include "memory/SectionData.h"
#include <cstddef>
#include <cstdint>
#include <vector>
#include <mutex>
#include <atomic>

namespace crust {

/**
 * 线程局部缓存 (Thread-Local Cache)
 * 
 * 每个线程持有一个小型空闲链表,减少全局锁竞争
 */
struct ThreadLocalCache {
    static constexpr size_t CACHE_SIZE = 64;  ///< 每个线程缓存64个slot
    
    void* slots[CACHE_SIZE];  ///< 空闲slot数组
    size_t count;             ///< 当前缓存数量
    uint64_t generation;      ///< Pool代数,用于检测Pool重启
    
    ThreadLocalCache() : count(0), generation(0) {
        std::memset(slots, 0, sizeof(slots));
    }
    
    /** 从缓存获取一个slot */
    void* pop() {
        if (count > 0) {
            return slots[--count];
        }
        return nullptr;
    }
    
    /** 归还slot到缓存 */
    bool push(void* slot) {
        if (count < CACHE_SIZE) {
            slots[count++] = slot;
            return true;
        }
        return false;  // 缓存已满
    }
    
    /** 检查缓存是否为空 */
    bool isEmpty() const { return count == 0; }
    
    /** 检查缓存是否已满 */
    bool isFull() const { return count >= CACHE_SIZE; }
};

/**
 * Section Data 对象池
 * 
 * 单例模式,全局共享
 * 支持 Thread-Local Cache 减少锁竞争
 */
class SectionDataPool {
public:
    // ========================================================================
    // 配置常量
    // ========================================================================
    
    /** 每个 slot 的大小 (12416B 向上对齐到 128B) */
    static constexpr size_t SLOT_SIZE = 12544;  // (12416 + 127) & ~127
    
    /** 每个 Arena 包含的 slot 数量 (64MB / 12544 ≈ 5334 slots) */
    static constexpr size_t SLOTS_PER_ARENA = 5120;  // 5120 * 12544 = 64MB
    
    /** Arena 总大小 */
    static constexpr size_t ARENA_SIZE = SLOTS_PER_ARENA * SLOT_SIZE;
    
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static SectionDataPool& getInstance() {
        static SectionDataPool instance;
        return instance;
    }
    
    // 禁止拷贝和赋值
    SectionDataPool(const SectionDataPool&) = delete;
    SectionDataPool& operator=(const SectionDataPool&) = delete;
    
    // ========================================================================
    // 对象池操作
    // ========================================================================
    
    /**
     * 从对象池分配一个 SectionData
     * @return 指向 128B 对齐的 SectionData 的指针
     */
    SectionData* allocate();
    
    /**
     * 将 SectionData 归还到对象池
     * @param ptr 需要释放的指针 (必须来自 allocate())
     */
    void deallocate(SectionData* ptr);
    
    /**
     * 分配并初始化为空 Section
     */
    SectionData* allocateEmpty();
    
    // ========================================================================
    // 池管理
    // ========================================================================
    
    /**
     * 初始化对象池 (预分配一个 Arena)
     */
    void initialize();
    
    /**
     * 清理对象池 (释放所有 Arena)
     */
    void cleanup();
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    struct PoolStats {
        size_t arenasAllocated;     ///< 已分配的 Arena 数量
        size_t totalCapacity;       ///< 总容量 (slots)
        size_t activeSlots;         ///< 正在使用的 slots
        size_t freeSlots;           ///< 空闲 slots (链表中)
        size_t memoryUsed;          ///< 实际内存使用 (bytes)
        double fragmentation;       ///< 碎片化率 (0.0 - 1.0)
    };
    
    /**
     * 获取统计信息
     */
    PoolStats getStats() const;
    
    /**
     * 获取已分配的 slot 数量
     */
    size_t getAllocatedCount() const;

private:
    // ========================================================================
    // 私有构造
    // ========================================================================
    
    SectionDataPool();
    ~SectionDataPool();
    
    // ========================================================================
    // Arena 管理
    // ========================================================================
    
    /**
     * Arena 结构
     */
    struct Arena {
        void* basePtr;          ///< Arena 起始地址
        size_t capacity;        ///< 容量 (slots)
        
        Arena(void* ptr, size_t cap) : basePtr(ptr), capacity(cap) {}
    };
    
    /**
     * 分配一个新 Arena
     * @return 是否成功
     */
    bool allocateArena();
    
    /**
     * 释放所有 Arena
     */
    void freeAllArenas();
    
    // ========================================================================
    // 空闲链表
    // ========================================================================
    
    /**
     * 空闲链表节点 (侵入式设计,存储在 slot 内部)
     */
    struct FreeNode {
        FreeNode* next;
    };
    
    /**
     * 将 slot 加入空闲链表
     */
    void pushFreeSlot(void* slot);
    
    /**
     * 从空闲链表取出一个 slot
     */
    void* popFreeSlot();
    
    // ========================================================================
    // 批量操作 (用于 TLS 缓存)
    // ========================================================================
    
    /**
     * 批量分配多个 slot (无锁版本,调用者需持有锁)
     * @param count 需要分配的数量
     * @param outSlots 输出数组
     * @return 实际分配的数量
     */
    size_t popFreeSlotBatch(size_t count, void** outSlots);
    
    /**
     * 批量归还多个 slot (无锁版本,调用者需持有锁)
     * @param count slot 数量
     * @param slots slot 数组
     */
    void pushFreeSlotBatch(size_t count, void** slots);
    
    /**
     * 获取线程本地缓存 (thread_local)
     */
    static ThreadLocalCache& getThreadCache();
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    mutable std::mutex mutex_;                    ///< 线程安全锁
    std::vector<Arena> arenas_;                  ///< Arena 列表
    FreeNode* freeListHead_;                     ///< 空闲链表头
    std::atomic<size_t> allocatedCount_;         ///< 已分配计数器 (原子变量,快路径无锁)
    size_t freeCount_;                           ///< 空闲slot计数器 (O(1)查询)
    uint64_t generation_;                        ///< Pool代数,cleanup时递增使TLS缓存失效
    bool initialized_;                           ///< 初始化标志
};

} // namespace crust

#endif // CRUST_SECTION_DATA_POOL_H
