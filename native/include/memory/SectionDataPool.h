/**
 * SectionDataPool - SectionData 对象池（基于 FixedObjectPool 模板）
 * 
 * 设计目标:
 * - 使用 FixedObjectPool 模板统一实现
 * - Handle-First 设计，支持 32 位句柄
 * - 128 字节对齐内存布局
 * - Lazy 构造策略：只初始化 SectionHeader
 * 
 * Per-World 模式:
 * - 每个 World 拥有独立的 SectionDataPool 实例
 * - 通过 WorldContext.getSectionDataPool() 获取
 * 
 * 内存布局:
 * - SectionHeader (128 字节) - 需要构造
 * - blocks[4096] (8192 字节) - 不构造（Lazy）
 * - block_light[2048] (2048 字节) - 不构造（Lazy）
 * - sky_light[2048] (2048 字节) - 不构造（Lazy）
 * - 实际大小: 12416 字节
 * - 对齐大小: 12544 字节（128B 对齐）
 */

#ifndef CRUST_SECTION_DATA_POOL_H
#define CRUST_SECTION_DATA_POOL_H

#include "memory/SectionData.h"
#include "memory/FixedObjectPool.h"
#include <cstdint>
#include <utility>

namespace crust {

// 前向声明
namespace memory { class SharedMemoryArena; }

// ============================================================================
// SectionDataPool - SectionData 专用对象池
// ============================================================================

/**
 * SectionData 对象池封装
 * 
 * 基于 FixedObjectPool 模板，提供：
 * - 128 字节对齐
 * - Handle-First API
 * - 64MB Arena（5120 个 slot）
 * 
 * 设计模式:
 * - 实例模式 (Per-World): 每个 World 拥有独立的 SectionDataPool
 * - 通过 WorldContext 获取对应的池实例
 */
class SectionDataPool {
public:
    // ========================================================================
    // 配置常量
    // ========================================================================
    
    /** 每个 slot 的大小 (12416B 向上对齐到 128B = 12544B) */
    static constexpr size_t SLOT_SIZE = 12544;
    
    /** 每个 Arena 包含的 slot 数量 (最接近 64MB) */
    static constexpr size_t SLOTS_PER_ARENA = 5349;
    
    /** 每个 Arena 的大小（字节）- 精确为 SLOT_SIZE 的倍数 */
    static constexpr size_t ARENA_SIZE_BYTES = SLOTS_PER_ARENA * SLOT_SIZE;  // 67,097,856 bytes ≈ 63.99 MB
    
    /** 无效句柄常量 */
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
private:
    // ========================================================================
    // 内部池类型定义
    // ========================================================================
    
    /**
     * SectionData 内部对象池
     * 
     * 模板参数：
     * - Type: SectionData
     * - SlotSize: 12544 字节（对齐后）
     * - ArenaSize: 64MB 字节（将被转换为约5120个slot）
     * - TLSCacheSize: 64（默认TLS缓存大小）
     * - AutoConstruct: true（自动构造）
     * - EnableGeneration: false（不启用 generation 验证，信任链由 ChunkColumn 验证）
     */
    using InternalPool = FixedObjectPool<
        SectionData,
        SLOT_SIZE,
        ARENA_SIZE_BYTES,  // 使用字节数而非slot数
        64,                // TLS 缓存大小
        true              // 自动构造
    >;
    
    InternalPool pool_;  ///< 底层对象池实例
    memory::SharedMemoryArena* sharedMemory_;  ///< 共享内存 (Per-World)
    size_t arenaSize_;  ///< Arena 大小
    
public:
    // ========================================================================
    // 构造函数 (实例模式)
    // ========================================================================
    
    /**
     * 创建 Per-World SectionDataPool 实例
     * @param sharedMemory 可选的共享内存 Arena (nullptr 使用 mimalloc)
     * @param arenaSize 每个 Arena 的大小 (字节)
     */
    explicit SectionDataPool(memory::SharedMemoryArena* sharedMemory = nullptr,
                             size_t arenaSize = ARENA_SIZE_BYTES);
    
    /**
     * 析构函数
     */
    ~SectionDataPool();
    
    // 禁止拷贝和赋值
    SectionDataPool(const SectionDataPool&) = delete;
    SectionDataPool& operator=(const SectionDataPool&) = delete;
    
    // ========================================================================
    // Handle-First API
    // ========================================================================
    
    /**
     * [推荐] 分配 SectionData，同时返回指针和句柄
     * 
     * @return (SectionData*, handle) 对
     * - 成功: (有效指针, 有效句柄)
     * - 失败: (nullptr, INVALID_HANDLE)
     */
    std::pair<SectionData*, uint32_t> allocateWithHandle() {
        return pool_.allocateWithHandle();
    }
    
    /**
     * 通过句柄释放 SectionData
     * 
     * @param handle 要释放的句柄
     */
    void deallocateHandle(uint32_t handle) {
        pool_.deallocateHandle(handle);
    }
    
    /**
     * 分配 SectionData（仅返回指针）
     * 
     * @return SectionData 指针，失败返回 nullptr
     */
    SectionData* allocate() {
        return static_cast<SectionData*>(pool_.allocate());
    }
    
    /**
     * 通过指针释放 SectionData
     * 
     * @param ptr 要释放的指针
     */
    void deallocate(SectionData* ptr) {
        pool_.deallocate(ptr);
    }
    
    /**
     * 句柄转指针（O(1)）
     */
    SectionData* handleToPtr(uint32_t handle) {
        return static_cast<SectionData*>(pool_.handleToPtr(handle));
    }
    
    /**
     * 指针转句柄（O(1)）
     */
    uint32_t ptrToHandle(const SectionData* ptr) {
        return pool_.ptrToHandle(const_cast<void*>(static_cast<const void*>(ptr)));
    }
    
    /**
     * 获取已分配数量
     */
    uint64_t getAllocatedCount() const {
        return pool_.getAllocatedCount();
    }
    
    /**
     * 获取对象池统计信息
     */
    InternalPool::PoolStats getStats() const {
        return pool_.getStats();
    }
    
    // ========================================================================
    // 池管理委托方法
    // ========================================================================
    
    /**
     * 设置共享内存 (Per-World 模式，在构造函数中调用)
     */
    void setSharedMemory(memory::SharedMemoryArena* arena) {
        pool_.setSharedMemory(arena, memory::SharedPoolId::SECTION_DATA_POOL);
    }
    
    /**
     * 初始化对象池（为每个分片预分配 Arena）
     */
    void initialize() {
        pool_.initialize();
    }
    
    /**
     * 清理对象池（释放所有 Arena）
     */
    void cleanup() {
        pool_.cleanup();
    }
    
    /**
     * 清零所有数据（用于测试环境）
     */
    void clearAllData() {
        pool_.clearAllData();
    }
};

} // namespace crust

#endif // CRUST_SECTION_DATA_POOL_H
