/**
 * ChunkColumnPool - ChunkColumn 对象池分配器
 * 
 * 设计目标:
 * - 使用 Arena 分配大块内存 (例如 8MB 一次)
 * - 切分为固定大小的 slot (832B + 对齐到 64B 边界 = 832B)
 * - 使用空闲链表 (Free List) 管理已释放的 slot
 * - Thread-Local Cache 减少锁竞争 (95% 操作无锁)
 * - 原子计数器实现 O(1) 统计
 * 
 * 架构: 与 SectionDataPool 完全一致
 * - TLS Cache: 每线程 64 个 slot
 * - Batch Transfer: 32 slot 批量传输
 * - Generation: 自动失效检测
 */

#ifndef CRUST_CHUNK_COLUMN_POOL_H
#define CRUST_CHUNK_COLUMN_POOL_H

#include <cstddef>
#include <cstdint>
#include <vector>
#include <mutex>
#include <atomic>

namespace crust {

// 前向声明
class ChunkColumn;

/**
 * 线程局部缓存 (Thread-Local Cache)
 * 
 * 每个线程持有一个小型空闲链表,减少全局锁竞争
 */
struct ChunkColumnThreadCache {
    static constexpr size_t CACHE_SIZE = 64;  ///< 每个线程缓存64个slot
    
    void* slots[CACHE_SIZE];  ///< 空闲slot数组
    size_t count;             ///< 当前缓存数量
    uint64_t generation;      ///< Pool代数,用于检测Pool重启
    
    ChunkColumnThreadCache() : count(0), generation(0) {
        std::memset(slots, 0, sizeof(slots));
    }
    
    /** 从缓存获取一个slot */
    void* pop() {
        if (count > 0) {
            return slots[--count];
        }
        return nullptr;
    }
    
    /** 放入缓存,返回是否成功 */
    bool push(void* slot) {
        if (count < CACHE_SIZE) {
            slots[count++] = slot;
            return true;
        }
        return false;
    }
};

/**
 * ChunkColumn 对象池
 * 
 * 单例模式，线程安全
 * 使用 TLS Cache + Arena 分配器
 */
class ChunkColumnPool {
public:
    // 获取单例
    static ChunkColumnPool& getInstance();
    
    // 禁止拷贝
    ChunkColumnPool(const ChunkColumnPool&) = delete;
    ChunkColumnPool& operator=(const ChunkColumnPool&) = delete;
    
    // ========================================================================
    // 对象池操作
    // ========================================================================
    
    /**
     * 从对象池分配一个 ChunkColumn slot
     * @return 指向 64B 对齐的内存的指针
     */
    void* allocate();
    
    /**
     * 将 ChunkColumn slot 归还到对象池
     * @param ptr 需要释放的指针 (必须来自 allocate())
     */
    void deallocate(void* ptr);
    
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
    
    ChunkColumnPool();
    ~ChunkColumnPool();
    
    // ========================================================================
    // 常量定义
    // ========================================================================
    
    // ChunkColumn 大小计算 (固定内存布局):
    // - existsMask_:    32 字节 (4 × uint64_t)
    // - nonEmptyMask_:  32 字节 (4 × uint64_t)
    // - pages_:         32 字节 (4 × Section**)
    // - chunkX_/chunkZ_: 8 字节 (2 × int)
    // - 统计/缓存:      8 字节 (int16_t × 3 + uint16_t)
    // - heightmapData_: 2048 字节 (4种 × 256 × int16_t, 64B 对齐)
    // 合计约: 2816 字节，对齐到 64B 边界 = 2880 字节
    static constexpr size_t SLOT_SIZE = 2880;             ///< ChunkColumn 大小 (含高度图固定布局)
    static constexpr size_t ALIGNMENT = 64;               ///< 64字节对齐
    static constexpr size_t SLOTS_PER_ARENA = 3000;       ///< 每个 Arena 容纳 3000 个 ChunkColumn
    static constexpr size_t ARENA_SIZE = SLOTS_PER_ARENA * SLOT_SIZE;  ///< ~8MB per Arena
    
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
    static ChunkColumnThreadCache& getThreadCache();
    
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

#endif // CRUST_CHUNK_COLUMN_POOL_H
