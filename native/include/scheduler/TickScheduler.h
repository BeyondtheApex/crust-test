/**
 * TickScheduler - 全局 Tick 调度器
 * 
 * 设计目标:
 * 1. 以 Section 为粒度进行调度 (避免追踪每个 Tick 的同步噩梦)
 * 2. 懒删除策略 (priority_queue 不支持删除，用 Map 辅助验证)
 * 3. O(1) 判断 Section 是否需要处理
 * 4. O(log N) 全局堆操作
 * 
 * 架构对应:
 * - 原版 LevelTicks.nextTickForContainer → next_tick_map_
 * - 原版 LevelTicks.containersToTick → global_queue_
 * - 原版 LevelChunkTicks → SectionTickData (已有)
 * 
 * 双层调度:
 * - 全局层: TickScheduler 管理 "哪个 Section 有到期的 Tick"
 * - Section层: SectionTickData 管理 "具体哪些 Tick 到期了"
 */

#ifndef CRUST_TICK_SCHEDULER_H
#define CRUST_TICK_SCHEDULER_H

#include <cstdint>
#include <queue>
#include <unordered_map>
#include <mutex>
#include <vector>
#include <functional>
#include "memory/Allocator.h"

namespace crust {

// ============================================================================
// SectionTickRef - Section 级别的 Tick 引用 (8 字节)
// ============================================================================

/**
 * 只存储 Section 标识和下一个 Tick 时间
 * 不追踪具体的 TickEntry，避免同步问题
 */
struct SectionTickRef {
    int64_t trigger_tick;    // 该 Section 下一个 Tick 的触发时间
    int32_t section_x;       // Section X 坐标
    int32_t section_y;       // Section Y 坐标 (世界高度)
    int32_t section_z;       // Section Z 坐标
    int32_t world_id;        // 世界 ID
    
    // 用于最小堆的比较 (按 trigger_tick 升序)
    bool operator>(const SectionTickRef& other) const {
        return trigger_tick > other.trigger_tick;
    }
    
    /**
     * 生成 Map 键 (64位 packed)
     * 
     * 位布局 (充分利用 64 位):
     * - World: 8 bits [63:56] (256 个维度足够)
     * - Y: 8 bits [55:48] (0-255 sections, height 4096)
     * - X: 24 bits [47:24] (±8,388,608 sections = ±1.34 亿 blocks, 超过世界边界)
     * - Z: 24 bits [23:0] (同上)
     */
    uint64_t toKey() const {
        // 24位有符号数的掩码
        constexpr uint64_t MASK_24 = 0xFFFFFF;
        return (static_cast<uint64_t>(world_id & 0xFF) << 56) |
               (static_cast<uint64_t>(section_y & 0xFF) << 48) |
               (static_cast<uint64_t>(section_x & MASK_24) << 24) |
               (static_cast<uint64_t>(section_z & MASK_24));
    }
    
    static SectionTickRef fromKey(uint64_t key, int64_t triggerTick) {
        SectionTickRef ref;
        ref.trigger_tick = triggerTick;
        ref.world_id = static_cast<int32_t>((key >> 56) & 0xFF);
        ref.section_y = static_cast<int32_t>((key >> 48) & 0xFF);
        
        // 24位有符号数解码 (符号扩展)
        ref.section_x = static_cast<int32_t>((key >> 24) & 0xFFFFFF);
        if (ref.section_x & 0x800000) ref.section_x |= 0xFF000000; // 符号扩展
        
        ref.section_z = static_cast<int32_t>(key & 0xFFFFFF);
        if (ref.section_z & 0x800000) ref.section_z |= 0xFF000000; // 符号扩展
        
        return ref;
    }
};

static_assert(sizeof(SectionTickRef) == 24, "SectionTickRef should be 24 bytes");

// ============================================================================
// TickScheduler - 全局调度器
// ============================================================================

/**
 * 全局 Tick 调度器
 * 
 * 特性:
 * - 以 Section 为粒度调度
 * - 懒删除 (无效任务在弹出时丢弃)
 * - 线程安全
 */
class TickScheduler {
public:
    using SectionCallback = std::function<void(int worldId, int sx, int sy, int sz)>;
    
    TickScheduler() = default;
    ~TickScheduler() = default;
    
    // 禁止拷贝
    TickScheduler(const TickScheduler&) = delete;
    TickScheduler& operator=(const TickScheduler&) = delete;
    
    // ========================================================================
    // Section 生命周期
    // ========================================================================
    
    /**
     * Section 加载时调用
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param minTriggerTick 该 Section 中最小的 triggerTick (无 Tick 时传 INT64_MAX)
     */
    void onSectionLoad(int worldId, int sx, int sy, int sz, int64_t minTriggerTick);
    
    /**
     * Section 卸载时调用
     * 
     * 不需要从堆中删除，懒删除策略会在弹出时处理
     */
    void onSectionUnload(int worldId, int sx, int sy, int sz);
    
    /**
     * 更新 Section 的下一个 Tick 时间
     * 
     * 当添加/移除 Tick 后调用，用于更新调度器状态
     */
    void updateSectionNextTick(int worldId, int sx, int sy, int sz, int64_t newMinTriggerTick);
    
    // ========================================================================
    // Tick 调度
    // ========================================================================
    
    /**
     * 收集到期的 Section
     * 
     * @param gameTime 当前游戏时间
     * @param maxSections 最大返回数量 (0 = 不限制)
     * @return 需要处理的 Section 列表
     * 
     * @note 此方法会分配内存，高频调用请使用 buffer 版本
     */
    std::vector<SectionTickRef> collectExpiredSections(int64_t gameTime, size_t maxSections = 0);
    
    /**
     * 收集到期的 Section (零分配版本)
     * 
     * @param gameTime 当前游戏时间
     * @param outBuffer 输出缓冲区
     * @param bufferSize 缓冲区大小
     * @return 实际写入的 Section 数量
     */
    size_t collectExpiredSections(int64_t gameTime, SectionTickRef* outBuffer, size_t bufferSize);
    
    /**
     * 处理到期的 Tick
     * 
     * @param gameTime 当前游戏时间
     * @param maxTicks 最大处理数量
     * @param callback Section 处理回调
     * @return 实际处理的 Section 数量
     */
    size_t tick(int64_t gameTime, size_t maxTicks, const SectionCallback& callback);
    
    // ========================================================================
    // 查询接口
    // ========================================================================
    
    /**
     * 获取调度器中的 Section 数量
     */
    size_t getScheduledSectionCount() const;
    
    /**
     * 检查 Section 是否在调度器中
     */
    bool isSectionScheduled(int worldId, int sx, int sy, int sz) const;
    
    /**
     * 获取 Section 的下一个 Tick 时间
     * @return 下一个 triggerTick，不存在返回 INT64_MAX
     */
    int64_t getSectionNextTick(int worldId, int sx, int sy, int sz) const;
    
    /**
     * 清空调度器
     */
    void clear();

private:
    // 最小堆 (按 trigger_tick 升序)
    using MinHeap = std::priority_queue<
        SectionTickRef, 
        std::vector<SectionTickRef>,
        std::greater<SectionTickRef>
    >;
    
    MinHeap global_queue_;
    
    // Section -> 下一个 Tick 时间的映射
    // 用于懒删除验证和去重
    std::unordered_map<uint64_t, int64_t> next_tick_map_;
    
    mutable std::mutex mutex_;
    
    // 内部辅助
    uint64_t makeKey(int worldId, int sx, int sy, int sz) const;
    bool isValidEntry(const SectionTickRef& ref) const;
};

} // namespace crust

#endif // CRUST_TICK_SCHEDULER_H
