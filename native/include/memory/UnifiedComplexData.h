/**
 * UnifiedComplexData - 统一的 Section 复杂数据容器
 * 
 * 设计目标:
 * 1. 统一索引 - 一个 complex_id 访问所有复杂数据类型
 * 2. 按需分配 - 只分配实际需要的数据类型
 * 3. 简化 IO - 序列化时处理一个复合对象
 * 4. 消除全局 map - 不再需要 (worldId, sx, sy, sz) 查找
 * 
 * 数据类型:
 * - BlockEntity: 方块实体 (箱子、熔炉等)
 * - Structure: 结构数据 (starts + references)
 * - Entity: 实体数据 (生物、物品等)
 * - Tick: 待处理 Tick (block_ticks + fluid_ticks)
 * 
 * 通过 Section.unified_complex_id_ 索引到 UnifiedComplexDataStore
 * UnifiedComplexDataStore 内部存储 UnifiedComplexData*
 */

#ifndef CRUST_UNIFIED_COMPLEX_DATA_H
#define CRUST_UNIFIED_COMPLEX_DATA_H

#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include "ComplexDataConstants.h"  // INVALID_COMPLEX_ID
#include "Allocator.h"             // 使用统一分配器
#include "SectionComplexData.h"
#include "SectionStructureData.h"
#include "SectionEntityData.h"
#include "SectionTickData.h"

namespace crust {

// 前向声明
class EntityRegistry;
class BlockEntityRegistry;

// 前向声明
class BlobStore;

// ============================================================================
// 数据类型标志位
// ============================================================================

namespace ComplexDataFlags {
    constexpr uint8_t NONE            = 0x00;
    constexpr uint8_t HAS_BLOCK_ENTITY = 0x01;  // 有方块实体数据
    constexpr uint8_t HAS_STRUCTURE    = 0x02;  // 有结构数据
    constexpr uint8_t HAS_ENTITY       = 0x04;  // 有实体数据
    constexpr uint8_t HAS_TICK         = 0x08;  // 有 Tick 数据
    constexpr uint8_t DIRTY            = 0x80;  // 需要保存
}

// INVALID_COMPLEX_ID 已在 ComplexDataConstants.h 定义

// ============================================================================
// UnifiedComplexData - 统一的复杂数据容器
// ============================================================================

/**
 * 统一的 Section 复杂数据容器
 * 
 * 所有数据类型按需分配，只有在实际使用时才创建
 * 通过 Section.unified_complex_id_ 索引到 UnifiedComplexDataStore
 */
class UnifiedComplexData {
public:
    // ========================================================================
    // 自定义内存分配 - 使用统一分配器
    // ========================================================================
    void* operator new(size_t size) {
        return memory::allocate_object(size);
    }
    
    void operator delete(void* ptr) noexcept {
        memory::deallocate_object(ptr);
    }
    
    UnifiedComplexData();
    ~UnifiedComplexData();
    
    // 禁止拷贝
    UnifiedComplexData(const UnifiedComplexData&) = delete;
    UnifiedComplexData& operator=(const UnifiedComplexData&) = delete;
    
    // 允许移动
    UnifiedComplexData(UnifiedComplexData&& other) noexcept;
    UnifiedComplexData& operator=(UnifiedComplexData&& other) noexcept;
    
    // ========================================================================
    // 数据访问 - 按需创建
    // ========================================================================
    
    /**
     * 获取或创建 BlockEntity 数据
     * 首次调用时会创建 SectionComplexData
     */
    SectionComplexData* getOrCreateBlockEntityData();
    
    /**
     * 获取 BlockEntity 数据 (只读，不创建)
     */
    SectionComplexData* getBlockEntityData() { return blockEntityData_.get(); }
    const SectionComplexData* getBlockEntityData() const { return blockEntityData_.get(); }
    
    /**
     * 获取或创建 Structure 数据
     */
    SectionStructureData* getOrCreateStructureData();
    
    /**
     * 获取 Structure 数据 (只读，不创建)
     */
    SectionStructureData* getStructureData() { return structureData_.get(); }
    const SectionStructureData* getStructureData() const { return structureData_.get(); }
    
    /**
     * 获取或创建 Entity 数据
     */
    SectionEntityData* getOrCreateEntityData();
    
    /**
     * 获取 Entity 数据 (只读，不创建)
     */
    SectionEntityData* getEntityData() { return entityData_.get(); }
    const SectionEntityData* getEntityData() const { return entityData_.get(); }
    
    /**
     * 获取或创建 Tick 数据
     */
    SectionTickData* getOrCreateTickData();
    
    /**
     * 获取 Tick 数据 (只读，不创建)
     */
    SectionTickData* getTickData() { return tickData_.get(); }
    const SectionTickData* getTickData() const { return tickData_.get(); }
    
    // ========================================================================
    // 状态查询
    // ========================================================================
    
    /** 获取当前标志位 */
    uint8_t getFlags() const { return flags_.load(std::memory_order_acquire); }
    
    /** 是否有任何数据 */
    bool hasAnyData() const { 
        uint8_t f = getFlags();
        return (f & (ComplexDataFlags::HAS_BLOCK_ENTITY | 
                     ComplexDataFlags::HAS_STRUCTURE | 
                     ComplexDataFlags::HAS_ENTITY | 
                     ComplexDataFlags::HAS_TICK)) != 0;
    }
    
    /** 是否有 BlockEntity 数据 */
    bool hasBlockEntityData() const { 
        return (getFlags() & ComplexDataFlags::HAS_BLOCK_ENTITY) != 0; 
    }
    
    /** 是否有 Structure 数据 */
    bool hasStructureData() const { 
        return (getFlags() & ComplexDataFlags::HAS_STRUCTURE) != 0; 
    }
    
    /** 是否有 Entity 数据 */
    bool hasEntityData() const { 
        return (getFlags() & ComplexDataFlags::HAS_ENTITY) != 0; 
    }
    
    /** 是否有 Tick 数据 */
    bool hasTickData() const { 
        return (getFlags() & ComplexDataFlags::HAS_TICK) != 0; 
    }
    
    /** 是否脏 */
    bool isDirty() const { 
        return (getFlags() & ComplexDataFlags::DIRTY) != 0; 
    }
    
    /** 标记为脏 */
    void markDirty() {
        flags_.fetch_or(ComplexDataFlags::DIRTY, std::memory_order_release);
    }
    
    /** 清除脏标记 */
    void clearDirty() {
        flags_.fetch_and(~ComplexDataFlags::DIRTY, std::memory_order_release);
    }
    
    // ========================================================================
    // 清理
    // ========================================================================
    
    /** 释放所有数据 */
    void clear();
    
    /** 释放指定类型的数据 */
    void clearBlockEntityData();
    void clearStructureData();
    void clearEntityData();
    void clearTickData();
    
    // ========================================================================
    // 序列化支持
    // ========================================================================
    
    /**
     * 计算序列化所需的总大小
     * @param entityRegistry 实体注册表
     * @param blockEntityRegistry 方块实体注册表
     * @param blobStore 用于获取 NBT blob 大小
     */
    size_t getSerializedSize(EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const;
    
    /**
     * 序列化到 buffer
     * 
     * @param buffer 输出缓冲区
     * @param maxSize 缓冲区最大大小
     * @param entityRegistry 实体注册表
     * @param blockEntityRegistry 方块实体注册表
     * @param blobStore 用于读取 NBT blob 数据
     * @return 实际写入的字节数，失败返回 0
     */
    size_t serialize(uint8_t* buffer, size_t maxSize, EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const;
    
    /**
     * 从 buffer 反序列化
     * 
     * @param buffer 输入缓冲区
     * @param size 数据大小
     * @param entityRegistry 实体注册表
     * @param blockEntityRegistry 方块实体注册表
     * @param blobStore 用于存储 NBT blob 数据
     * @return 成功返回 true
     */
    bool deserialize(const uint8_t* buffer, size_t size, EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore);

private:
    // 数据指针 - 按需分配
    std::unique_ptr<SectionComplexData> blockEntityData_;
    std::unique_ptr<SectionStructureData> structureData_;
    std::unique_ptr<SectionEntityData> entityData_;
    std::unique_ptr<SectionTickData> tickData_;
    
    // 标志位 (原子操作)
    std::atomic<uint8_t> flags_{0};
    
    // 互斥锁 (用于创建/序列化操作)
    mutable std::mutex mutex_;
    
    // 设置标志位
    void setFlag(uint8_t flag) {
        flags_.fetch_or(flag, std::memory_order_release);
    }
    
    void clearFlag(uint8_t flag) {
        flags_.fetch_and(~flag, std::memory_order_release);
    }
    
    // 内部方法 - 调用者必须持有 mutex_
    size_t getSerializedSizeUnlocked(EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const;
};
// ============================================================================
// 序列化格式
// ============================================================================

/**
 * UnifiedComplexData 序列化格式:
 * 
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ UnifiedComplexDataHeader (16 字节)                              │
 * │  [0x00] magic           (4 字节)  - 魔数 "UCPX" (0x58504355)    │
 * │  [0x04] version         (1 字节)  - 版本号                      │
 * │  [0x05] flags           (1 字节)  - 数据类型标志                 │
 * │  [0x06] reserved        (2 字节)  - 保留                        │
 * │  [0x08] total_size      (4 字节)  - 总大小（含头部）             │
 * │  [0x0C] reserved2       (4 字节)  - 保留                        │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ BlockEntity Data (可选)                                         │
 * │  [0x00] size            (4 字节)  - 数据大小                     │
 * │  [0x04] data            (N 字节)  - SectionComplexData 序列化   │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ Structure Data (可选)                                           │
 * │  [0x00] size            (4 字节)  - 数据大小                     │
 * │  [0x04] data            (N 字节)  - SectionStructureData 序列化 │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ Entity Data (可选)                                              │
 * │  [0x00] size            (4 字节)  - 数据大小                     │
 * │  [0x04] data            (N 字节)  - SectionEntityData 序列化    │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ Tick Data (可选)                                                │
 * │  [0x00] size            (4 字节)  - 数据大小                     │
 * │  [0x04] data            (N 字节)  - SectionTickData 序列化      │
 * └─────────────────────────────────────────────────────────────────┘
 */

constexpr uint32_t UNIFIED_COMPLEX_DATA_MAGIC = 0x58504355;  // "UCPX"
constexpr uint8_t UNIFIED_COMPLEX_DATA_VERSION = 1;

#pragma pack(push, 1)
struct UnifiedComplexDataHeader {
    uint32_t magic;
    uint8_t version;
    uint8_t flags;
    uint16_t reserved;
    uint32_t total_size;
    uint32_t reserved2;
    
    UnifiedComplexDataHeader()
        : magic(UNIFIED_COMPLEX_DATA_MAGIC)
        , version(UNIFIED_COMPLEX_DATA_VERSION)
        , flags(0)
        , reserved(0)
        , total_size(0)
        , reserved2(0) {}
};
#pragma pack(pop)

static_assert(sizeof(UnifiedComplexDataHeader) == 16, "Header must be 16 bytes");

} // namespace crust

#endif // CRUST_UNIFIED_COMPLEX_DATA_H
