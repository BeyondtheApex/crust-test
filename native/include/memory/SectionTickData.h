/**
 * SectionTickData - Section 级别的 Tick 数据存储
 * 
 * 设计目标:
 * 1. 零堆分配 - 使用固定大小紧凑数组
 * 2. 高频创建/销毁优化 - O(1) 添加, O(1) 删除 (swap-pop)
 * 3. SIMD 友好 - packed_pos 允许并行比较
 * 4. Section 级存储 - Chunk API 聚合多个 Section
 * 
 * 原版对应:
 * - 原版按 Chunk 存储 (LevelChunkTicks<Block>, LevelChunkTicks<Fluid>)
 * - 我们按 Section 分散存储，查询时聚合返回
 * 
 * 内存布局 (约 1.5KB):
 * - 固定 128 个 TickEntry (每个 12 字节)
 * - 溢出时使用外挂存储
 */

#ifndef CRUST_SECTION_TICK_DATA_H
#define CRUST_SECTION_TICK_DATA_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <mutex>
#include "Allocator.h"
#include "OverflowPool.h"

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

/** 每个 Section 内联存储的最大 Tick 数量 */
constexpr uint16_t INLINE_TICK_CAPACITY = 128;

/** Tick 类型 */
enum class TickType : uint8_t {
    BLOCK = 0,    // 方块 Tick (block_ticks)
    FLUID = 1     // 流体 Tick (fluid_ticks)
};

/** Tick 优先级 (对应原版 TickPriority) */
enum class TickPriority : int8_t {
    EXTREMELY_HIGH = -3,
    VERY_HIGH = -2,
    HIGH = -1,
    NORMAL = 0,
    LOW = 1,
    VERY_LOW = 2,
    EXTREMELY_LOW = 3
};

// ============================================================================
// TickEntry - 单个 Tick 条目 (24 字节)
// ============================================================================

/**
 * Tick 条目结构
 * 
 * 32 字节结构，与原版 ScheduledTick 完全兼容
 * 排序顺序：triggerTick -> priority -> subTickOrder
 * 
 * 内存布局 (32 字节):
 *   [0-1]   packed_pos      - Section 内坐标
 *   [2-3]   target_id       - Block/Fluid ID
 *   [4]     priority        - TickPriority
 *   [5]     type_flags      - Block(0)/Fluid(1)
 *   [6-7]   reserved        - 对齐填充
 *   [8-15]  trigger_tick    - 绝对触发时间 (int64)
 *   [16-23] sub_tick_order  - 同 tick 排序 (int64)
 *   [24-31] reserved2       - 对齐到 32 字节
 */
#pragma pack(push, 1)
struct alignas(8) TickEntry {
    // 位置信息 (2 字节)
    uint16_t packed_pos;    // (y << 8) | (z << 4) | x，Section 内坐标
    
    // 方块/流体 ID (2 字节)
    uint16_t target_id;     // Block ID 或 Fluid ID
    
    // 优先级和类型 (2 字节)
    int8_t priority;        // TickPriority 值 (-3 ~ 3)
    uint8_t type_flags;     // 低1位: 0=block, 1=fluid; 高7位: 保留
    
    // 保留 (2 字节，用于对齐 trigger_tick 到 8 字节边界)
    uint16_t reserved1;
    
    // 触发时间 (8 字节) - 与 Java long 兼容
    int64_t trigger_tick;   // 绝对触发时间 (gameTime + delay)
    
    // subTickOrder (8 字节) - 同 tick 内的排序序号
    int64_t sub_tick_order;
    
    // 保留 (8 字节，用于对齐到 32 字节)
    uint64_t reserved2;
    
    TickEntry() 
        : packed_pos(0), target_id(0), priority(0), type_flags(0)
        , reserved1(0), trigger_tick(0), sub_tick_order(0), reserved2(0) {}
    
    TickEntry(int x, int y, int z, uint16_t targetId, 
              int64_t triggerTick, int64_t subTickOrder,
              TickPriority prio, TickType type)
        : packed_pos(packPos(x, y, z))
        , target_id(targetId)
        , priority(static_cast<int8_t>(prio))
        , type_flags(static_cast<uint8_t>(type))
        , reserved1(0)
        , trigger_tick(triggerTick)
        , sub_tick_order(subTickOrder)
        , reserved2(0) {}
    
    // 位置编解码
    static uint16_t packPos(int x, int y, int z) {
        return static_cast<uint16_t>(
            ((y & 0xF) << 8) | ((z & 0xF) << 4) | (x & 0xF)
        );
    }
    
    int getLocalX() const { return packed_pos & 0xF; }
    int getLocalY() const { return (packed_pos >> 8) & 0xF; }
    int getLocalZ() const { return (packed_pos >> 4) & 0xF; }
    
    TickType getType() const { 
        return static_cast<TickType>(type_flags & 0x01); 
    }
    
    TickPriority getPriority() const { 
        return static_cast<TickPriority>(priority); 
    }
    
    void setType(TickType t) {
        type_flags = (type_flags & 0xFE) | static_cast<uint8_t>(t);
    }
    
    /** 匹配检查 (位置 + 类型 + 目标ID) */
    bool matches(uint16_t pos, uint16_t targetId, TickType type) const {
        return packed_pos == pos && target_id == targetId && getType() == type;
    }
    
    /** 仅匹配位置和类型 */
    bool matchesPosAndType(uint16_t pos, TickType type) const {
        return packed_pos == pos && getType() == type;
    }
    
    /** 比较排序 (与原版 ScheduledTick.DRAIN_ORDER 一致) */
    bool operator<(const TickEntry& other) const {
        if (trigger_tick != other.trigger_tick) 
            return trigger_tick < other.trigger_tick;
        if (priority != other.priority)
            return priority < other.priority;
        return sub_tick_order < other.sub_tick_order;
    }
};
#pragma pack(pop)

static_assert(sizeof(TickEntry) == 32, "TickEntry must be 32 bytes");

// ============================================================================
// SectionTickData - Section 的 Tick 数据容器
// ============================================================================

/**
 * Section Tick 数据管理器
 * 
 * 特性:
 * - 内联数组 (128 条目, 1.5KB)
 * - 溢出时使用 vector
 * - O(1) 添加 (追加)
 * - O(1) 删除 (swap-pop)
 * - 线程安全 (mutex)
 */
class SectionTickData {
public:
    SectionTickData();
    ~SectionTickData();  // 需要释放 overflow_
    
    // 禁止拷贝
    SectionTickData(const SectionTickData&) = delete;
    SectionTickData& operator=(const SectionTickData&) = delete;
    
    // 允许移动
    SectionTickData(SectionTickData&& other) noexcept;
    SectionTickData& operator=(SectionTickData&& other) noexcept;
    
    // ========================================================================
    // Tick 操作
    // ========================================================================
    
    /**
     * 添加 Tick
     * 
     * @param localX, localY, localZ Section 内坐标 (0-15)
     * @param targetId Block/Fluid ID
     * @param delay 延迟 tick 数 (相对当前 gameTime)
     * @param gameTime 当前游戏时间
     * @param subTickOrder 同 tick 内的排序序号
     * @param priority 优先级
     * @param type 类型 (BLOCK/FLUID)
     * @return true=成功, false=已存在相同位置+类型+ID的tick
     */
    bool addTick(int localX, int localY, int localZ,
                 uint16_t targetId, int32_t delay, int64_t gameTime,
                 int64_t subTickOrder, TickPriority priority, TickType type);
    
    /**
     * 移除 Tick
     * 
     * @param localX, localY, localZ Section 内坐标
     * @param type 类型
     * @return true=找到并移除, false=不存在
     */
    bool removeTick(int localX, int localY, int localZ, TickType type);
    
    /**
     * 移除匹配的 Tick (位置 + 类型 + ID)
     */
    bool removeTickExact(int localX, int localY, int localZ,
                         uint16_t targetId, TickType type);

    /**
     * 检查是否存在 Scheduled Tick
     */
    bool hasScheduledTick(int localX, int localY, int localZ,
                          uint16_t targetId, TickType type) const;
    
    // ========================================================================
    // 批量操作
    // ========================================================================
    
    /**
     * 获取指定类型的 Tick 数量
     */
    uint16_t getCount(TickType type) const;
    
    /**
     * 获取所有 Tick 数量
     */
    uint16_t getTotalCount() const { return count_; }
    
    /**
     * 检查是否为空
     */
    bool isEmpty() const { return count_ == 0; }
    
    /**
     * 获取到期的 Tick (trigger_tick <= gameTime)
     * 
     * @param gameTime 当前游戏时间
     * @param type 类型
     * @param outEntries 输出数组
     * @param maxCount 最大返回数量
     * @return 实际返回数量
     */
    int getExpiredTicks(int64_t gameTime, TickType type,
                        TickEntry* outEntries, int maxCount) const;
    
    /**
     * 移除到期的 Tick
     * 
     * @param gameTime 当前游戏时间
     * @param type 类型
     * @return 移除的数量
     */
    int removeExpiredTicks(int64_t gameTime, TickType type);
    
    /**
     * 枚举所有 Tick
     * 
     * @param type 类型 (或 nullptr 表示所有类型)
     * @param outEntries 输出数组
     * @param maxCount 最大返回数量
     * @return 实际返回数量
     */
    int enumerateTicks(const TickType* type, TickEntry* outEntries, int maxCount) const;
    
    /**
     * 获取最小的 triggerTick (用于调度器)
     * 
     * @return 最小触发时间，无 Tick 时返回 INT64_MAX
     */
    int64_t getMinTriggerTick() const;
    
    /**
     * 获取到期的 Tick
     * 
     * @param gameTime 当前游戏时间
     * @param outEntries 输出数组
     * @param maxCount 最大返回数量
     * @return 实际返回数量
     */
    int getExpiredTicks(int64_t gameTime, TickEntry* outEntries, int maxCount) const;
    
    /**
     * 移除并返回到期的 Tick (用于执行)
     * 
     * @param gameTime 当前游戏时间
     * @param outEntries 输出数组
     * @param maxCount 最大返回数量
     * @return 实际返回数量
     */
    int pollExpiredTicks(int64_t gameTime, TickEntry* outEntries, int maxCount);
    
    /**
     * 清空所有 Tick
     */
    void clear();
    
    /**
     * 清空指定类型的 Tick
     */
    void clear(TickType type);
    
    // ========================================================================
    // 序列化
    // ========================================================================
    
    /**
     * 获取序列化大小
     */
    size_t getSerializedSize() const;
    
    /**
     * 序列化到缓冲区
     * @return 写入的字节数
     */
    size_t serialize(void* buffer, size_t bufferSize) const;
    
    /**
     * 从缓冲区反序列化
     * @return 成功返回 true
     */
    bool deserialize(const void* buffer, size_t bufferSize);
    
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

private:
    // ========================================================================
    // 数据成员
    // ========================================================================
    
    // 内联存储 (固定 128 条目 = 3072 字节, 24B * 128)
    TickEntry inline_[INLINE_TICK_CAPACITY];
    
    // 当前条目数量 (内联 + 溢出)
    uint16_t count_;
    
    // 标志位
    uint16_t flags_;
    
    // 溢出存储 (仅在超过 128 时分配, 使用池化)
    OverflowVector<TickEntry>* overflow_;
    
    // 线程安全 (使用 SpinLock 节省内存, 仅 1 字节 vs std::mutex 40-80 字节)
    mutable SpinLock mutex_;
    
    // ========================================================================
    // 内部方法
    // ========================================================================
    
    /** 查找条目索引 (-1 表示不存在) */
    int findEntry(uint16_t packedPos, uint16_t targetId, TickType type) const;
    
    /** 查找条目索引 (仅位置 + 类型) */
    int findEntryByPosAndType(uint16_t packedPos, TickType type) const;
    
    /** 获取条目指针 (处理内联/溢出) */
    TickEntry* getEntryPtr(int index);
    const TickEntry* getEntryPtr(int index) const;
    
    /** 添加条目到末尾 */
    bool appendEntry(const TickEntry& entry);
    
    /** 移除指定索引的条目 (swap-pop) */
    void removeEntryAt(int index);
    
    // 标志位定义
    static constexpr uint16_t FLAG_DIRTY = 0x01;
    static constexpr uint16_t FLAG_SORTED = 0x02;
};

// ============================================================================
// SectionTickDataPool - Tick 数据对象池 (Per-World)
// ============================================================================

/**
 * Tick 数据对象池 (Per-World)
 * 
 * 管理 SectionTickData 的分配和复用
 * 使用分片锁减少竞争
 * Per-World 隔离，通过 WorldContext 管理
 */
class SectionTickDataPool {
public:
    // 公共构造/析构 - 由 WorldContext 管理生命周期
    SectionTickDataPool();
    ~SectionTickDataPool();
    
    // 禁止拷贝
    SectionTickDataPool(const SectionTickDataPool&) = delete;
    SectionTickDataPool& operator=(const SectionTickDataPool&) = delete;
    
    /**
     * 分配新的 Tick 数据容器
     * @return tick_data_id
     */
    uint32_t allocate();
    
    /**
     * 释放 Tick 数据容器
     */
    void release(uint32_t id);
    
    /**
     * 获取 Tick 数据容器
     */
    SectionTickData* get(uint32_t id);
    const SectionTickData* get(uint32_t id) const;
    
    /**
     * 获取使用数量
     */
    size_t getUsedCount() const;
    
    /**
     * 清理所有
     */
    void clear();

private:
    // 分片数量
    static constexpr size_t SHARD_COUNT = 16;
    static constexpr size_t SHARD_MASK = SHARD_COUNT - 1;
    
    struct Shard {
        std::vector<std::unique_ptr<SectionTickData>> entries;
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

#endif // CRUST_SECTION_TICK_DATA_H
