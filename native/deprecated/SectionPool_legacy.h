/**
 * SectionPool - Section 对象池分配器
 * 
 * 设计目标:
 * - 使用 Arena 分配大块内存 (例如 4MB 一次)
 * - 切分为固定大小的 slot (64B Section + 对齐 = 64B)
 * - 使用空闲链表 (Free List) 管理已释放的 slot
 * - 减少内存碎片化和系统调用次数
 * - 提供线程安全的分配/释放操作
 * - 支持 32位句柄节省内存（ChunkColumn 使用句柄而非指针）
 * 
 * 内存布局:
 * - 每个 Arena: 连续分配 N 个 slot
 * - 每个 slot: 64B (Section 大小)
 * - 空闲 slot 通过侵入式链表连接 (slot 首 8 字节存储 next 指针)
 * 
 * 句柄设计:
 * - 32位句柄: (arenaIndex << 16) | slotIndex
 * - 最多支持 65536 个 Arena，每个 Arena 65536 个 slot
 * - 实际配置: 每个 Arena 4096 个 slot (256KB)
 */

#ifndef CRUST_SECTION_POOL_H
#define CRUST_SECTION_POOL_H

#include "section/Section.h"
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>
#include <mutex>
#include <atomic>

namespace crust {

// 前向声明 Section
class Section;

/**
 * Section 线程局部缓存 (Handle-First 设计)
 * 
 * 存储 32 位句柄而非 64 位指针：
 * - 内存占用更小 (32B vs 64B for 8个槽位)
 * - 分配时无需 ptrToHandle 反向查找
 */
struct SectionThreadLocalCache {
    static constexpr size_t CACHE_SIZE = 64;  ///< 每个线程缓存64个句柄
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    uint32_t handles[CACHE_SIZE];  ///< 句柄数组 (比指针数组省一半内存)
    size_t count;                   ///< 当前缓存数量
    uint64_t generation;            ///< Pool代数,用于检测Pool重启
    
    SectionThreadLocalCache() : count(0), generation(0) {
        std::memset(handles, 0xFF, sizeof(handles));  // 初始化为 INVALID_HANDLE
    }
    
    uint32_t pop() {
        if (count > 0) {
            return handles[--count];
        }
        return INVALID_HANDLE;
    }
    
    bool push(uint32_t handle) {
        if (count < CACHE_SIZE) {
            handles[count++] = handle;
            return true;
        }
        return false;
    }
    
    bool isEmpty() const { return count == 0; }
    bool isFull() const { return count >= CACHE_SIZE; }
    
    void clear() {
        count = 0;
    }
};

/**
 * Section 对象池
 * 
 * 单例模式,全局共享
 */
class SectionPool {
public:
    // ========================================================================
    // 配置常量
    // ========================================================================
    
    /** 每个 slot 的大小 (Section 64B 对齐) */
    static constexpr size_t SLOT_SIZE = 64;
    
    /** 每个 Arena 包含的 slot 数量 (256KB / 64B = 4096 slots) */
    static constexpr size_t SLOTS_PER_ARENA = 4096;
    
    /** Arena 总大小 */
    static constexpr size_t ARENA_SIZE = SLOTS_PER_ARENA * SLOT_SIZE;  // 256KB
    
    /** 无效句柄常量 */
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static SectionPool& getInstance() {
        static SectionPool instance;
        return instance;
    }
    
    // 禁止拷贝和赋值
    SectionPool(const SectionPool&) = delete;
    SectionPool& operator=(const SectionPool&) = delete;
    
    // ========================================================================
    // 对象池操作 (Handle-First API)
    // ========================================================================
    
    /**
     * [推荐] 分配并构造 Section，同时返回指针和句柄
     * @return (Section*, handle) 对, 失败时返回 (nullptr, INVALID_HANDLE)
     * 
     * 这是最高效的分配方式：
     * - 直接从 TLS 缓存获取句柄 (O(1))
     * - 通过句柄计算指针 (O(1) 算术运算)
     * - 使用 placement new 构造对象
     */
    std::pair<Section*, uint32_t> allocateWithHandle();
    
    /**
     * 仅分配句柄 (不构造对象)
     * @return 32 位句柄, INVALID_HANDLE 表示失败
     */
    uint32_t allocateHandleOnly();
    
    /**
     * [兼容性] 从对象池分配一个 Section 内存槽
     * @return 指向 64B 对齐的内存的指针
     * 
     * @note 如果后续需要句柄，请优先使用 allocateWithHandle()
     */
    void* allocate();
    
    /**
     * 将 Section 归还到对象池 (通过指针)
     * @param ptr 需要释放的指针 (必须来自 allocate())
     * 
     * 注意: 调用者需要先调用析构函数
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
    
    /**
     * 清零所有 Arena 的数据 (用于测试环境清理)
     */
    void clearAllData();
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    struct PoolStats {
        size_t arenasAllocated;
        size_t totalCapacity;
        size_t activeSlots;
        size_t freeSlots;
        size_t memoryUsed;
    };
    
    PoolStats getStats() const;
    size_t getAllocatedCount() const;
    
    // ========================================================================
    // 句柄转换 (32位句柄节省内存)
    // ========================================================================
    
    /**
     * 将 Section 指针转换为 32 位句柄
     * 句柄格式: (arenaIndex << 16) | slotIndex
     * 
     * @note O(N) 遍历 Arena 列表
     */
    uint32_t ptrToHandle(void* ptr) const;
    
    /**
     * 将 32 位句柄转换为 Section 指针
     * 
     * @note O(1) 直接计算
     */
    void* handleToPtr(uint32_t handle) const;
    
    /**
     * 直接分配并返回句柄 (优化版本，避免 O(N) 的 ptrToHandle)
     * @return 32 位句柄, INVALID_HANDLE 表示失败
     */
    uint32_t allocateHandle();
    
    /**
     * 通过句柄释放内存 (优化版本)
     * @param handle 要释放的句柄
     */
    void deallocateHandle(uint32_t handle);
    
    /**
     * 类型安全的句柄转换
     */
    Section* handleToSection(uint32_t handle) const {
        return static_cast<Section*>(handleToPtr(handle));
    }
    
    // ========================================================================
    // Java 安全句柄 API (用于 Java-C++ 桥接)
    // ========================================================================
    
    /**
     * Java 句柄条目结构
     * 包含 generation 字段用于检测过期句柄
     */
    struct JavaHandleEntry {
        Section* section = nullptr;     ///< 对应的 Section 指针
        uint32_t poolHandle = INVALID_HANDLE;  ///< SectionPool 原生句柄
        int worldId = -1;               ///< 世界 ID
        int sx = 0, sy = 0, sz = 0;     ///< Section 坐标
        uint32_t generation = 0;        ///< 用于检测过期句柄
        bool valid = false;             ///< 是否有效
    };
    
    /**
     * 为 Java 端分配一个安全句柄
     * 
     * @param section Section 指针
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @return Java 句柄 (int)，失败返回 -1
     * 
     * @note 句柄格式: [generation(16bit)][slot(16bit)]
     */
    int allocateJavaHandle(Section* section, int worldId, int sx, int sy, int sz);
    
    /**
     * 通过 Java 句柄获取 Section 指针
     * 
     * @param javaHandle Java 句柄
     * @return Section 指针，无效则返回 nullptr
     */
    Section* getByJavaHandle(int javaHandle) const;
    
    /**
     * 检查 Java 句柄是否有效
     * 
     * @param javaHandle Java 句柄
     * @return true 如果有效
     */
    bool isJavaHandleValid(int javaHandle) const;
    
    /**
     * 释放 Java 句柄
     * 
     * @param javaHandle 要释放的 Java 句柄
     */
    void releaseJavaHandle(int javaHandle);
    
    /**
     * 释放指定世界的所有 Java 句柄
     * 
     * @param worldId 世界 ID
     */
    void releaseJavaHandlesForWorld(int worldId);
    
    /**
     * 清空所有 Java 句柄
     */
    void clearJavaHandles();

private:
    SectionPool();
    ~SectionPool();
    
    // Arena 结构
    struct Arena {
        void* basePtr;
        size_t capacity;
        Arena(void* ptr, size_t cap) : basePtr(ptr), capacity(cap) {}
    };
    
    bool allocateArena();
    void freeAllArenas();
    
    // 空闲链表节点
    struct FreeNode {
        FreeNode* next;
    };
    
    void pushFreeSlot(void* slot);
    void* popFreeSlot();
    
    size_t popFreeSlotBatch(size_t count, void** outSlots);
    void pushFreeSlotBatch(size_t count, void** slots);
    
    static SectionThreadLocalCache& getThreadCache();
    
    // 成员变量
    mutable std::mutex mutex_;
    std::vector<Arena> arenas_;
    FreeNode* freeListHead_;
    std::atomic<size_t> allocatedCount_;
    size_t freeCount_;
    uint64_t generation_;
    bool initialized_;
    
    // Java 句柄管理
    mutable std::mutex javaMutex_;           ///< Java 句柄的锁
    std::vector<JavaHandleEntry> javaEntries_;  ///< Java 句柄条目数组
    std::vector<int> freeJavaSlots_;            ///< 空闲的 Java 槽位
};

} // namespace crust

#endif // CRUST_SECTION_POOL_H
