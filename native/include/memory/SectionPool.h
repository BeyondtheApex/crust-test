/**
 * SectionPool - Section 对象池分配器
 * 
 * 基于 FixedObjectPool<Section> 的包装实现
 * 保持 API 100% 兼容，同时享受分片锁、TLS缓存等性能优化
 * 
 * 设计目标:
 * - 使用 Arena 分配大块内存
 * - 16 分片锁设计减少锁竞争
 * - TLS 缓存 + 分片粘性提高局部性
 * - 支持 32位句柄节省内存
 * - Java 安全句柄 API
 * 
 * Per-World 模式:
 * - 每个 World 拥有独立的 SectionPool 实例
 * - 通过 WorldContext.getSectionPool() 获取
 */

#ifndef CRUST_SECTION_POOL_H
#define CRUST_SECTION_POOL_H

#include "memory/FixedObjectPool.h"
#include "memory/Allocator.h"  // for SpinLock
#include "section/Section.h"
#include <cstddef>
#include <cstdint>
#include <utility>

namespace crust {

// 前向声明
class Section;
namespace memory { class SharedMemoryArena; }

/**
 * Section 线程局部缓存 (兼容性别名)
 * 实际使用 PoolThreadLocalCache
 */
using SectionThreadLocalCache = PoolThreadLocalCache<64>;

/**
 * Section 对象池
 * 
 * Per-World 模式: 每个 World 拥有独立的 SectionPool
 * 通过 WorldContext.getSectionPool() 获取
 * 
 * 内部使用 FixedObjectPool<Section> 实现
 */
class SectionPool {
public:
    // ========================================================================
    // 配置常量 (保持兼容)
    // ========================================================================
    
    /** 每个 slot 的大小 (Section 64B 对齐) */
    static constexpr size_t SLOT_SIZE = 64;
    
    /** Arena 总大小 - 4MB (最大 65536 slots/arena，64B * 65536 = 4MB) */
    static constexpr size_t ARENA_SIZE = 4 * 1024 * 1024;  // 4MB
    
    /** 每个 Arena 包含的 slot 数量 */
    static constexpr size_t SLOTS_PER_ARENA = ARENA_SIZE / SLOT_SIZE;
    
    /** 无效句柄常量 */
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    // 内部池类型定义
    // AutoConstruct = true（自动构造）
    // EnableGeneration = false（不启用 generation 验证，信任链由 ChunkColumn 验证）
    using InternalPool = FixedObjectPool<Section, SLOT_SIZE, ARENA_SIZE, 64, true>;

    // ========================================================================
    // 构造函数 (实例模式)
    // ========================================================================
    
    /**
     * 创建 Per-World SectionPool 实例
     * @param sharedMemory 可选的共享内存 Arena (nullptr 使用 mimalloc)
     * @param arenaSize 每个 Arena 的大小 (字节)
     */
    explicit SectionPool(memory::SharedMemoryArena* sharedMemory = nullptr,
                         size_t arenaSize = ARENA_SIZE);
    
    /**
     * 析构函数
     */
    ~SectionPool();
    
    // 禁止拷贝和赋值
    SectionPool(const SectionPool&) = delete;
    SectionPool& operator=(const SectionPool&) = delete;
    
    // ========================================================================
    // 对象池操作 (Handle-First API)
    // ========================================================================
    
    /**
     * [推荐] 分配并构造 Section，同时返回指针和句柄
     */
    std::pair<Section*, uint32_t> allocateWithHandle() {
        return pool_.allocateWithHandle();
    }
    
    /**
     * 仅分配句柄 (不构造对象)
     */
    uint32_t allocateHandleOnly() {
        auto [ptr, handle] = pool_.allocateWithHandle();
        return handle;
    }
    
    /**
     * [兼容性] 从对象池分配一个 Section 内存槽
     */
    void* allocate() {
        auto [ptr, handle] = pool_.allocateWithHandle();
        return ptr;
    }
    
    /**
     * 将 Section 归还到对象池 (通过指针)
     */
    void deallocate(void* ptr) {
        pool_.deallocate(ptr);
    }
    
    // ========================================================================
    // 池管理
    // ========================================================================
    
    /**
     * 设置共享内存 (Per-World 模式，在构造函数中调用)
     */
    void setSharedMemory(memory::SharedMemoryArena* arena) {
        pool_.setSharedMemory(arena, memory::SharedPoolId::SECTION_POOL);
    }
    
    /**
     * 初始化对象池
     */
    void initialize() {
        pool_.initialize();
    }
    
    /**
     * 清理对象池
     */
    void cleanup() {
        pool_.cleanup();
    }

    /**
     * 清零所有 Arena 的数据
     */
    void clearAllData() {
        pool_.clearAllData();
    }
    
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
    
    PoolStats getStats() const {
        auto stats = pool_.getStats();
        return PoolStats{
            stats.arenasAllocated,
            stats.totalCapacity,
            stats.activeSlots,
            stats.freeSlots,
            stats.memoryUsed
        };
    }
    
    size_t getAllocatedCount() const {
        return pool_.getAllocatedCount();
    }
    
    size_t getGeneration() const {
        return pool_.getGeneration();
    }
    
    // ========================================================================
    // 句柄转换
    // ========================================================================
    
    /**
     * 将 Section 指针转换为 32 位句柄
     */
    uint32_t ptrToHandle(void* ptr) const {
        return pool_.ptrToHandle(static_cast<Section*>(ptr));
    }
    
    /**
     * 将 32 位句柄转换为 Section 指针
     */
    void* handleToPtr(uint32_t handle) const {
        return pool_.handleToPtr(handle);
    }
    
    /**
     * 直接分配并返回句柄
     */
    uint32_t allocateHandle() {
        auto [ptr, handle] = pool_.allocateWithHandle();
        return handle;
    }
    
    /**
     * 通过句柄释放内存
     */
    void deallocateHandle(uint32_t handle) {
        pool_.deallocateHandle(handle);
    }
    
    /**
     * 类型安全的句柄转换
     */
    Section* handleToSection(uint32_t handle) const {
        return pool_.handleToTyped(handle);
    }

    
    // ========================================================================
    // Java 安全句柄 API (用于 Java-C++ 桥接)
    // ========================================================================
    
    /**
     * Java 句柄条目结构 (兼容性别名)
     */
    using JavaHandleEntry = typename InternalPool::JavaHandleEntry;
    
    /**
     * 为 Java 端分配一个安全句柄
     * 
     * @param section Section 指针
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @return Java 句柄 (int)，失败返回 -1
     */
    int allocateJavaHandle(Section* section, int worldId, int sx, int sy, int sz) {
        return pool_.allocateJavaHandle(section, worldId, sx, sy, sz);
    }
    
    /**
     * 通过 Java 句柄获取 Section 指针
     */
    Section* getByJavaHandle(int javaHandle) const {
        return pool_.getByJavaHandle(javaHandle);
    }
    
    /**
     * 检查 Java 句柄是否有效
     */
    bool isJavaHandleValid(int javaHandle) const {
        return pool_.isJavaHandleValid(javaHandle);
    }
    
    /**
     * 获取 Java 句柄的元信息 (worldId, 坐标)
     */
    bool getJavaHandleInfo(int javaHandle, int* outWorldId, int* outX = nullptr, int* outY = nullptr, int* outZ = nullptr) const {
        return pool_.getJavaHandleInfo(javaHandle, outWorldId, outX, outY, outZ);
    }
    
    /**
     * 释放 Java 句柄
     */
    void releaseJavaHandle(int javaHandle) {
        pool_.releaseJavaHandle(javaHandle);
    }
    
    /**
     * 释放指定世界的所有 Java 句柄
     */
    void releaseJavaHandlesForWorld(int worldId) {
        pool_.releaseJavaHandlesForOwner(worldId);
    }
    
    /**
     * 清空所有 Java 句柄
     */
    void clearJavaHandles() {
        pool_.clearJavaHandles();
    }

private:
    // 内部池实例
    InternalPool pool_;
    
    // Per-World 资源
    memory::SharedMemoryArena* sharedMemory_;
    size_t arenaSize_;
};

} // namespace crust

#endif // CRUST_SECTION_POOL_H
