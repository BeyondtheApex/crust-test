/**
 * SectionEntityData - Section 级别的实体数据存储
 * 
 * 设计目标:
 * 1. 轻量级索引 - 内联 8 个实体，溢出时动态扩展
 * 2. NBT 数据共享 Buffer - 避免每个实体独立分配
 * 3. Section 级存储 - 对应原版 EntitySection<T> (16x16x16)
 * 4. 高频创建/销毁优化 - 生物生成、死亡、卸载
 * 
 * 原版对应:
 * - EntitySection<T> 按 SectionPos (16x16x16) 存储
 * - PersistentEntitySectionManager 管理持久化
 * 
 * 内存布局:
 * - EntityIndex 内联数组 (8 × 16B = 128B)
 * - 溢出时分配 vector
 * - NBT 数据存储在共享 NbtBuffer
 */

#ifndef CRUST_SECTION_ENTITY_DATA_H
#define CRUST_SECTION_ENTITY_DATA_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include <memory>
#include <atomic>
#include <type_traits>
#include "Allocator.h"
#include "OverflowPool.h"

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

/** 内联存储的最大实体数量 */
constexpr uint8_t INLINE_ENTITY_CAPACITY = 8;

/** 无效的 NBT Buffer ID */
constexpr uint32_t INVALID_NBT_BUFFER_ID = 0xFFFFFFFF;

// ============================================================================
// EntityIndex - 实体索引条目 (16 字节)
// ============================================================================

/**
 * 实体索引结构
 * 
 * 只存储实体的元数据和 NBT 引用，不存储完整 NBT
 * 位置信息由实体 NBT 的 Pos 字段提供
 */
#pragma pack(push, 1)
struct EntityIndex {
    // UUID 标识 (8 字节 = 高 64 位)
    uint64_t uuid_high;     // UUID 高 64 位
    
    // NBT 数据引用 (4 字节)
    uint32_t nbt_offset;    // 在共享 Buffer 中的偏移
    
    // NBT 大小 (2 字节)
    uint16_t nbt_size;      // NBT 数据大小 (最大 64KB)
    
    // 类型和标志 (2 字节)
    uint8_t type_id;        // EntityType 注册 ID (低 8 位)
    uint8_t flags;          // 标志位
    
    EntityIndex() 
        : uuid_high(0), nbt_offset(0), nbt_size(0)
        , type_id(0), flags(0) {}
    
    EntityIndex(uint64_t uuidHigh, uint32_t offset, uint16_t size, uint8_t typeId)
        : uuid_high(uuidHigh), nbt_offset(offset), nbt_size(size)
        , type_id(typeId), flags(0) {}
    
    bool isEmpty() const { return uuid_high == 0 && nbt_offset == 0; }
    void clear() { uuid_high = 0; nbt_offset = 0; nbt_size = 0; type_id = 0; flags = 0; }
};
#pragma pack(pop)

static_assert(sizeof(EntityIndex) == 16, "EntityIndex must be 16 bytes");
static_assert(std::is_trivially_copyable<EntityIndex>::value, 
              "EntityIndex must be trivially copyable for memcpy safety");

/** 实体标志位 */
namespace EntityFlags {
    constexpr uint8_t NONE = 0x00;
    constexpr uint8_t DIRTY = 0x01;           // 需要保存
    constexpr uint8_t PENDING_REMOVE = 0x02;  // 待删除
    constexpr uint8_t ALWAYS_TICKING = 0x04;  // 始终 tick (如玩家)
    constexpr uint8_t PASSENGER = 0x08;       // 是乘客
}

// ============================================================================
// SectionEntityData - Section 的实体数据容器
// ============================================================================

/**
 * Section 实体数据管理器
 * 
 * 特性:
 * - 内联数组 (8 实体, 128B)
 * - 溢出时使用 vector
 * - NBT 数据外挂存储
 * - 线程安全 (mutex)
 */
class SectionEntityData {
public:
    SectionEntityData();
    ~SectionEntityData();
    
    // 禁止拷贝
    SectionEntityData(const SectionEntityData&) = delete;
    SectionEntityData& operator=(const SectionEntityData&) = delete;
    
    // 允许移动
    SectionEntityData(SectionEntityData&& other) noexcept;
    SectionEntityData& operator=(SectionEntityData&& other) noexcept;
    
    // ========================================================================
    // 实体操作
    // ========================================================================
    
    /**
     * 添加实体
     * 
     * @param uuidHigh UUID 高 64 位 (用于唯一标识)
     * @param typeId EntityType 注册 ID
     * @param nbtData NBT 二进制数据
     * @param nbtSize NBT 数据大小
     * @return true=成功, false=已存在相同 UUID
     */
    bool addEntity(uint64_t uuidHigh, uint8_t typeId,
                   const void* nbtData, uint32_t nbtSize);
    
    /**
     * 更新实体 NBT
     */
    bool updateEntity(uint64_t uuidHigh, const void* nbtData, uint32_t nbtSize);
    
    /**
     * 移除实体
     */
    bool removeEntity(uint64_t uuidHigh);
    
    /**
     * 检查实体是否存在
     */
    bool hasEntity(uint64_t uuidHigh) const;
    
    /**
     * 获取实体 NBT 数据
     * 
     * @param uuidHigh UUID 高 64 位
     * @param outSize [out] 输出数据大小
     * @return NBT 数据指针，不存在返回 nullptr
     */
    const void* getEntityNbt(uint64_t uuidHigh, uint32_t* outSize) const;
    
    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /**
     * 获取实体数量
     */
    uint8_t getCount() const { return count_; }
    
    /**
     * 检查是否为空
     */
    bool isEmpty() const { return count_ == 0; }
    
    /**
     * 获取指定索引的实体
     */
    const EntityIndex* getEntityAt(int index) const;
    
    /**
     * 获取指定索引的实体 NBT
     */
    const void* getEntityNbtAt(int index, uint32_t* outSize) const;
    
    /**
     * 枚举所有实体
     * 
     * @param outEntries 输出数组
     * @param maxCount 最大返回数量
     * @return 实际返回数量
     */
    int enumerateEntities(EntityIndex* outEntries, int maxCount) const;
    
    /**
     * 按类型枚举实体
     */
    int enumerateEntitiesByType(uint8_t typeId, EntityIndex* outEntries, int maxCount) const;
    
    /**
     * 清空所有实体
     */
    void clear();
    
    // ========================================================================
    // Scratchpad API (用于 Java 零拷贝写入)
    // ========================================================================
    
    /**
     * 分配暂存区供 Java 直接写入
     */
    void* allocateScratchpad(uint32_t size);
    
    /**
     * 提交暂存区数据为实体
     */
    bool commitScratchpad(uint64_t uuidHigh, uint8_t typeId, uint32_t actualSize);
    
    /**
     * 放弃暂存区
     */
    void discardScratchpad();
    
    // ========================================================================
    // 内存信息
    // ========================================================================
    
    /**
     * 是否使用了溢出存储
     */
    bool hasOverflow() const { return overflow_ != nullptr && !overflow_->empty(); }
    
    /**
     * 获取内存使用量
     */
    size_t getMemoryUsage() const;
    
    /**
     * 获取碎片字节数
     */
    uint32_t getFragmentedBytes() const { return fragmented_bytes_; }
    
    /**
     * 检查是否需要整理 (碎片 > 4KB 或 > 50% 使用率)
     */
    bool needsCompaction() const;
    
    /**
     * 整理 NBT 数据存储
     * 
     * 将有效 NBT 数据紧凑拷贝到新 buffer，消除碎片
     * 当 fragmented_bytes_ > 4KB 或占用 > 50% 时建议调用
     */
    void compact();
    
    // ========================================================================
    // 序列化
    // ========================================================================
    
    size_t getSerializedSize() const;
    size_t serialize(void* buffer, size_t bufferSize) const;
    bool deserialize(const void* buffer, size_t bufferSize);

private:
    // ========================================================================
    // 数据成员
    // ========================================================================
    
    // 内联索引存储 (8 × 16B = 128 字节)
    EntityIndex inline_[INLINE_ENTITY_CAPACITY];
    
    // 当前实体数量
    uint8_t count_;
    
    // 标志位
    uint8_t flags_;
    
    // 保留
    uint16_t reserved_;
    
    // 溢出索引存储 (使用池化)
    OverflowVector<EntityIndex>* overflow_;
    
    // NBT 数据存储
    std::vector<uint8_t> nbt_data_;
    
    // Scratchpad
    std::vector<uint8_t> scratchpad_;
    uint32_t scratchpad_used_;
    
    // 碎片追踪
    uint32_t fragmented_bytes_;
    
    // 线程安全 (使用 SpinLock 节省内存, 仅 1 字节 vs std::mutex 40-80 字节)
    mutable SpinLock mutex_;
    
    // ========================================================================
    // 内部方法
    // ========================================================================
    
    /** 查找实体索引 */
    int findEntity(uint64_t uuidHigh) const;
    
    /** 获取索引指针 */
    EntityIndex* getIndexPtr(int index);
    const EntityIndex* getIndexPtr(int index) const;
    
    /** 添加索引 */
    bool appendIndex(const EntityIndex& index);
    
    /** 移除索引 (swap-pop) */
    void removeIndexAt(int index);
    
    /** 追加 NBT 数据 */
    uint32_t appendNbtData(const void* data, uint32_t size);
    
    // 标志位
    static constexpr uint8_t FLAG_DIRTY = 0x01;
};

// ============================================================================
// SectionEntityDataPool - 实体数据对象池
// ============================================================================

class SectionEntityDataPool {
public:
    static SectionEntityDataPool& instance();
    
    SectionEntityDataPool(const SectionEntityDataPool&) = delete;
    SectionEntityDataPool& operator=(const SectionEntityDataPool&) = delete;
    
    uint32_t allocate();
    void release(uint32_t id);
    SectionEntityData* get(uint32_t id);
    const SectionEntityData* get(uint32_t id) const;
    size_t getUsedCount() const;
    void clear();

private:
    SectionEntityDataPool();
    ~SectionEntityDataPool();
    
    static constexpr size_t SHARD_COUNT = 16;
    static constexpr size_t SHARD_MASK = SHARD_COUNT - 1;
    
    struct Shard {
        std::vector<std::unique_ptr<SectionEntityData>> entries;
        std::vector<uint32_t> free_list;
        mutable std::mutex mutex;
    };
    
    Shard shards_[SHARD_COUNT];
    std::atomic<uint32_t> next_id_{0};
    
    static size_t getShardIndex(uint32_t id) { return id & SHARD_MASK; }
    static size_t getLocalIndex(uint32_t id) { return id >> 4; }
    static uint32_t makeId(size_t shardIdx, size_t localIdx) {
        return static_cast<uint32_t>((localIdx << 4) | shardIdx);
    }
};

} // namespace crust

#endif // CRUST_SECTION_ENTITY_DATA_H
