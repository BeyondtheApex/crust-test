/**
 * SectionEntityData - Section 级别的实体数据存储
 * 
 * 设计目标:
 * 1. 轻量级索引 - 内联 4 个实体 (256B)，溢出时动态扩展
 * 2. NBT 数据共享 Buffer - 避免每个实体独立分配
 * 3. Section 级存储 - 对应原版 EntitySection<T> (16x16x16)
 * 4. 高频创建/销毁优化 - 生物生成、死亡、卸载
 * 5. 缓存友好 - EntityIndex 64B 对齐 (1 缓存行)
 * 
 * 原版对应:
 * - EntitySection<T> 按 SectionPos (16x16x16) 存储
 * - PersistentEntitySectionManager 管理持久化
 * 
 * 内存布局:
 * - EntityIndex 内联数组 (4 × 64B = 256B)
 * - 溢出时分配 vector
 * - NBT 数据存储在共享 NbtBuffer
 * - 常用属性 (位置/速度/生命值) 内联存储，避免 NBT 解析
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
#include <unordered_map>
#include "Allocator.h"
#include "OverflowPool.h"

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

/** 内联存储的最大实体数量 (4 × 64B = 256B) */
constexpr uint8_t INLINE_ENTITY_CAPACITY = 4;

/** 无效的 NBT Buffer ID */
constexpr uint32_t INVALID_NBT_BUFFER_ID = 0xFFFFFFFF;

// ============================================================================
// EntityIndex - 实体索引条目 (64 字节 = 1 缓存行)
// ============================================================================

/**
 * 实体索引结构
 * 
 * 存储实体的核心数据、常用物理属性、NBT 引用和容器引用
 * 64 字节对齐确保单缓存行访问，高频属性无需解析 NBT
 * 
 * 原版对应:
 * - Entity.java: Pos, Motion, Rotation, OnGround, Fire
 * - LivingEntity.java: Health
 * - 碰撞箱: Entity.getBoundingBox() = AABB(pos, width, height)
 * 
 * 内存布局 (64B, 1 cache line):
 * [0-15]   UUID 标识
 * [16-23]  NBT 引用 + 类型/标志
 * [24-31]  容器引用 + 碰撞箱尺寸 + 扩展标志
 * [32-43]  位置 (float × 3) - 相对于 Section 原点
 * [44-55]  速度 (float × 3) - 用于碰撞预测
 * [56-63]  生命值 + 状态标志
 */
#pragma pack(push, 1)
struct EntityIndex {
    // ======== 基本标识 (16 字节) ========
    uint64_t uuid_high;         // [0-7]   UUID 高 64 位
    uint64_t uuid_low;          // [8-15]  UUID 低 64 位
    
    // ======== NBT 引用 + 类型 (8 字节) ========
    uint32_t nbt_offset;        // [16-19] 在共享 Buffer 中的偏移
    uint16_t nbt_size;          // [20-21] NBT 数据大小 (最大 64KB)
    uint8_t type_id;            // [22]    EntityType 注册 ID
    uint8_t flags;              // [23]    基本标志位 (EntityFlags)
    
    // ======== 容器 + 碰撞箱 + 扩展标志 (8 字节) ========
    uint32_t container_page_id; // [24-27] ContainerPagePool 页 ID (0xFFFFFFFF = 无)
    uint8_t bb_width;           // [28]    碰撞箱宽度 (×0.05m, 0-12.75m)
    uint8_t bb_height;          // [29]    碰撞箱高度 (×0.05m, 0-12.75m)
    uint8_t flags2;             // [30]    扩展标志位 (EntityFlags2)
    uint8_t reserved1;          // [31]    保留
    
    // ======== 位置 (12 字节) ========
    // 相对于 Section 原点 (section_pos × 16)，float 精度足够
    float pos_x;                // [32-35] X 坐标
    float pos_y;                // [36-39] Y 坐标
    float pos_z;                // [40-43] Z 坐标
    
    // ======== 速度 (12 字节) ========
    // Motion 向量，用于碰撞预测和物理计算
    float motion_x;             // [44-47] X 速度
    float motion_y;             // [48-51] Y 速度
    float motion_z;             // [52-55] Z 速度
    
    // ======== 状态 (8 字节) ========
    float health;               // [56-59] 生命值 (LivingEntity), 非生物 = 0
    uint8_t on_ground;          // [60]    是否在地面
    uint8_t fall_flying;        // [61]    鞘翅飞行状态
    int16_t fire;               // [62-63] 燃烧时间 (tick), <0=不燃烧
    
    // ======== 构造函数 ========
    
    EntityIndex() 
        : uuid_high(0), uuid_low(0)
        , nbt_offset(0), nbt_size(0)
        , type_id(0), flags(0)
        , container_page_id(0xFFFFFFFF)
        , bb_width(0), bb_height(0), flags2(0), reserved1(0)
        , pos_x(0), pos_y(0), pos_z(0)
        , motion_x(0), motion_y(0), motion_z(0)
        , health(0), on_ground(0), fall_flying(0), fire(-1) {}
    
    EntityIndex(uint64_t uuidHigh, uint64_t uuidLow, uint32_t offset, uint16_t size, uint8_t typeId)
        : uuid_high(uuidHigh), uuid_low(uuidLow)
        , nbt_offset(offset), nbt_size(size)
        , type_id(typeId), flags(0)
        , container_page_id(0xFFFFFFFF)
        , bb_width(0), bb_height(0), flags2(0), reserved1(0)
        , pos_x(0), pos_y(0), pos_z(0)
        , motion_x(0), motion_y(0), motion_z(0)
        , health(0), on_ground(0), fall_flying(0), fire(-1) {}
    
    // ======== 状态查询 ========
    
    bool isEmpty() const { return uuid_high == 0 && uuid_low == 0 && nbt_offset == 0; }
    
    void clear() { 
        uuid_high = 0; uuid_low = 0;
        nbt_offset = 0; nbt_size = 0; 
        type_id = 0; flags = 0;
        container_page_id = 0xFFFFFFFF;
        bb_width = 0; bb_height = 0; flags2 = 0; reserved1 = 0;
        pos_x = 0; pos_y = 0; pos_z = 0;
        motion_x = 0; motion_y = 0; motion_z = 0;
        health = 0; on_ground = 0; fall_flying = 0; fire = -1;
    }
    
    // ======== 容器操作 ========
    
    /** 检查是否有容器 */
    bool hasContainer() const { return container_page_id != 0xFFFFFFFF; }
    
    /** 清除容器引用 */
    void clearContainer() { container_page_id = 0xFFFFFFFF; }
    
    // ======== 碰撞箱操作 ========
    
    /** 获取碰撞箱宽度 (米) */
    float getBBWidth() const { return bb_width * 0.05f; }
    
    /** 获取碰撞箱高度 (米) */
    float getBBHeight() const { return bb_height * 0.05f; }
    
    /** 设置碰撞箱尺寸 (米) */
    void setBBSize(float width, float height) {
        bb_width = static_cast<uint8_t>(width / 0.05f);
        bb_height = static_cast<uint8_t>(height / 0.05f);
    }
    
    // ======== 状态标志 ========
    
    /** 是否是 LivingEntity (有生命值) */
    bool isLiving() const { return health > 0 || (flags2 & 0x01) != 0; }
    
    /** 设置为 LivingEntity */
    void setLiving(bool living) {
        if (living) flags2 |= 0x01;
        else flags2 &= ~0x01;
    }
};
#pragma pack(pop)

static_assert(sizeof(EntityIndex) == 64, "EntityIndex must be 64 bytes (1 cache line)");
static_assert(std::is_trivially_copyable<EntityIndex>::value, 
              "EntityIndex must be trivially copyable for memcpy safety");

/** 实体标志位 (flags 字段) */
namespace EntityFlags {
    constexpr uint8_t NONE = 0x00;
    constexpr uint8_t DIRTY = 0x01;           // 需要保存
    constexpr uint8_t PENDING_REMOVE = 0x02;  // 待删除
    constexpr uint8_t ALWAYS_TICKING = 0x04;  // 始终 tick (如玩家)
    constexpr uint8_t PASSENGER = 0x08;       // 是乘客
}

/** 扩展标志位 (flags2 字段) */
namespace EntityFlags2 {
    constexpr uint8_t NONE = 0x00;
    constexpr uint8_t IS_LIVING = 0x01;       // 是 LivingEntity (有生命值)
    constexpr uint8_t NO_GRAVITY = 0x02;      // 无重力
    constexpr uint8_t INVISIBLE = 0x04;       // 隐身
    constexpr uint8_t GLOWING = 0x08;         // 发光
    constexpr uint8_t SILENT = 0x10;          // 静音
    constexpr uint8_t CUSTOM_NAME_VISIBLE = 0x20;  // 显示自定义名称
    constexpr uint8_t NO_AI = 0x40;           // 无 AI (Mob)
    constexpr uint8_t INVULNERABLE = 0x80;    // 无敌
}

// ============================================================================
// SectionEntityData - Section 的实体数据容器
// ============================================================================

/**
 * Section 实体数据管理器
 * 
 * 特性:
 * - 内联数组 (4 实体, 256B)
 * - 溢出时使用 vector
 * - NBT 数据外挂存储
 * - 线程安全 (mutex)
 * - 常用属性内联 (位置/速度/生命值)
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
     * @param uuidHigh UUID 高 64 位
     * @param uuidLow UUID 低 64 位
     * @param typeId EntityType 注册 ID
     * @param nbtData NBT 二进制数据
     * @param nbtSize NBT 数据大小
     * @return true=成功, false=已存在相同 UUID
     */
    bool addEntity(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                   const void* nbtData, uint32_t nbtSize);
    
    /**
     * 更新实体 NBT
     */
    bool updateEntity(uint64_t uuidHigh, uint64_t uuidLow, const void* nbtData, uint32_t nbtSize);
    
    /**
     * 移除实体
     */
    bool removeEntity(uint64_t uuidHigh, uint64_t uuidLow);
    
    /**
     * 检查实体是否存在
     */
    bool hasEntity(uint64_t uuidHigh, uint64_t uuidLow) const;
    
    /**
     * 获取实体 NBT 数据
     * 
     * @param uuidHigh UUID 高 64 位
     * @param uuidLow UUID 低 64 位
     * @param outSize [out] 输出数据大小
     * @return NBT 数据指针，不存在返回 nullptr
     */
    const void* getEntityNbt(uint64_t uuidHigh, uint64_t uuidLow, uint32_t* outSize) const;
    
    /**
     * 设置实体的容器页 ID
     */
    bool setEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, uint32_t containerPageId);
    
    /**
     * 获取实体的容器页 ID
     * @return 容器页 ID，无容器返回 0xFFFFFFFF
     */
    uint32_t getEntityContainer(uint64_t uuidHigh, uint64_t uuidLow) const;
    
    // ========================================================================
    // 内联属性修改 (高性能，无需解析 NBT)
    // ========================================================================
    
    /**
     * 获取实体索引 (可变，用于修改内联属性)
     * @return 实体索引指针，不存在返回 nullptr
     */
    EntityIndex* getEntityMutable(uint64_t uuidHigh, uint64_t uuidLow);
    
    /**
     * 获取实体索引 (只读)
     */
    const EntityIndex* getEntity(uint64_t uuidHigh, uint64_t uuidLow) const;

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
    bool commitScratchpad(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId, uint32_t actualSize);
    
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
    
    /** 重映射容器 ID (反序列化后调用) */
    void remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping);

private:
    // ========================================================================
    // 数据成员
    // ========================================================================
    
    // 内联索引存储 (8 × 32B = 256 字节)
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
    
    /** 查找实体索引 (通过完整 UUID) */
    int findEntity(uint64_t uuidHigh, uint64_t uuidLow) const;
    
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
