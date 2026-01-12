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
#include <utility>
#include <vector>
#include <shared_mutex>
#include <atomic>
#include <algorithm>

namespace crust {

/**
 * 线程局部缓存 (Handle-First 设计)
 * 
 * 存储 32 位句柄而非 64 位指针：
 * - 内存占用更小 (256B vs 512B for 64个槽位)
 * - 分配时无需 ptrToHandle 反向查找
 */
struct SectionDataThreadLocalCache {
    static constexpr size_t CACHE_SIZE = 64;  ///< 每个线程缓存64个句柄
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    uint32_t handles[CACHE_SIZE];  ///< 句柄数组 (比指针数组省一半内存)
    size_t count;                   ///< 当前缓存数量
    uint64_t generation;            ///< Pool代数,用于检测Pool重启
    
    SectionDataThreadLocalCache() : count(0), generation(0) {
        std::memset(handles, 0xFF, sizeof(handles));  // 初始化为 INVALID_HANDLE
    }
    
    /** 从缓存获取一个句柄 */
    uint32_t pop() {
        if (count > 0) {
            return handles[--count];
        }
        return INVALID_HANDLE;
    }
    
    /** 归还句柄到缓存 */
    bool push(uint32_t handle) {
        if (count < CACHE_SIZE) {
            handles[count++] = handle;
            return true;
        }
        return false;  // 缓存已满
    }
    
    /** 检查缓存是否为空 */
    bool isEmpty() const { return count == 0; }
    
    /** 检查缓存是否已满 */
    bool isFull() const { return count >= CACHE_SIZE; }
    
    /** 清空缓存 */
    void clear() { count = 0; }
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
    // 对象池操作 (Handle-First API)
    // ========================================================================
    
    /**
     * [推荐] 分配 SectionData，同时返回指针和句柄
     * @return (SectionData*, handle) 对, 失败时返回 (nullptr, INVALID_HANDLE)
     * 
     * 这是最高效的分配方式：
     * - 直接从 TLS 缓存获取句柄 (O(1))
     * - 通过句柄计算指针 (O(1) 算术运算)
     */
    std::pair<SectionData*, uint32_t> allocateWithHandle();
    
    /**
     * 仅分配句柄 (不初始化数据)
     * @return 32 位句柄, INVALID_HANDLE 表示失败
     */
    uint32_t allocateHandleOnly();
    
    /**
     * 通过句柄释放内存 (优化版本)
     * @param handle 要释放的句柄
     */
    void deallocateHandle(uint32_t handle);
    
    /**
     * [兼容性] 从对象池分配一个 SectionData
     * @return 指向 128B 对齐的 SectionData 的指针
     * 
     * @note 如果后续需要句柄，请优先使用 allocateWithHandle()
     */
    SectionData* allocate();
    
    /**
     * [兼容性] 将 SectionData 归还到对象池
     * @param ptr 需要释放的指针 (必须来自 allocate())
     */
    void deallocate(SectionData* ptr);
    
    /**
     * 分配并初始化为空 Section
     */
    SectionData* allocateEmpty();
    
    /**
     * 分配并初始化为空 Section，同时返回句柄
     */
    std::pair<SectionData*, uint32_t> allocateEmptyWithHandle();
    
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
    
    /**
     * 清零所有 Arena 的数据 (用于测试环境清理或调试)
     * 
     * 这个方法会遍历所有已分配的 Arena,将内存全部清零。
     * 适用场景:
     * - 单元测试开始前清除脏数据
     * - 调试时重置对象池状态
     * - 需要确保数据完全清除的场景
     * 
     * 注意: 这是一个开销较大的操作 (64MB * Arena数量的memset)
     */
    void clearAllData();
    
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
    
    // ========================================================================
    // 句柄转换 (32位句柄节省内存)
    // ========================================================================
    
    /** 无效句柄常量 */
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    /**
     * 将 SectionData 指针转换为 32 位句柄
     * 句柄格式: (arenaIndex << 16) | slotIndex
     * 
     * @param ptr SectionData 指针 (必须来自本池)
     * @return 32 位句柄, 无效指针返回 INVALID_HANDLE
     */
    uint32_t ptrToHandle(SectionData* ptr) const;
    
    /**
     * 将 32 位句柄转换为 SectionData 指针
     * 
     * @param handle 32 位句柄
     * @return SectionData 指针, 无效句柄返回 nullptr
     */
    SectionData* handleToPtr(uint32_t handle) const;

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
    static SectionDataThreadLocalCache& getThreadCache();
    
    // ========================================================================
    // 内部句柄转换 (无锁版本，调用者需已持有锁)
    // ========================================================================
    
    uint32_t ptrToHandleLocked(SectionData* ptr) const;
    SectionData* handleToPtrLocked(uint32_t handle) const;
    
    /**
     * 初始化 SectionData 为空 Section
     * 抽取公共初始化逻辑，避免代码重复
     */
    void initSectionData(SectionData* section);
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    mutable std::shared_mutex mutex_;             ///< 读写锁 (读多写少优化)
    std::vector<Arena> arenas_;                   ///< Arena 列表
    
    /// 按地址排序的 Arena (baseAddr, arenaIndex) 对, 用于 O(logN) 二分查找
    std::vector<std::pair<uintptr_t, size_t>> sortedArenas_;
    
    FreeNode* freeListHead_;                      ///< 空闲链表头
    std::atomic<size_t> allocatedCount_;          ///< 已分配计数器 (原子变量,快路径无锁)
    size_t freeCount_;                            ///< 空闲slot计数器 (O(1)查询)
    uint64_t generation_;                         ///< Pool代数,cleanup时递增使TLS缓存失效
    bool initialized_;                            ///< 初始化标志
};

} // namespace crust

#endif // CRUST_SECTION_DATA_POOL_H
