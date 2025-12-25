/**
 * TypedDirtyTracker - 类型化脏区块追踪
 * 
 * 按类型分离追踪需要处理的 Section：
 * - PERSISTENCE: 需要保存到磁盘
 * - LIGHT_AFFECTED: 光照已更新，需要通知 Java
 * 
 * 设计思路：
 * - 每种类型独立的 unordered_set
 * - 使用 SpinLock 替代 shared_mutex (高频写优化)
 * - markDirty/consumeDirtySections 是高频操作
 * 
 * 触发器机制：
 * - 当某类型被标记时，可以自动触发其他类型
 * - 例如 LIGHT_AFFECTED 触发 PERSISTENCE
 * - 由于使用 set，重复标记不会叠加
 * 
 * 锁粒度优化：
 * - consumeDirtySections: 快进快出，转换在锁外进行
 */

#ifndef CRUST_TYPED_DIRTY_TRACKER_H
#define CRUST_TYPED_DIRTY_TRACKER_H

#include "crust_core.h"
#include "memory/Allocator.h"  // for SpinLock
#include <unordered_set>
#include <vector>
#include <array>
#include <bitset>

namespace crust {

/**
 * 脏标记类型
 * 
 * 与 Section::flags_ 对应:
 * - PERSISTENCE 对应 FLAG_UNSAVED (0x01)
 * - LIGHT_AFFECTED 对应 LightEngine 的 sectionsAffectedByLightUpdates
 */
enum class DirtyType : uint8_t {
    PERSISTENCE = 0,      // 需要保存到磁盘 (对应 Section::FLAG_UNSAVED)
    LIGHT_AFFECTED = 1,   // 光照已更新，需要通知 Java (原 LightEngine::affectedSections_)
    
    COUNT = 2             // 类型总数
};

/**
 * 类型化脏区块追踪器
 * 
 * 支持触发器机制：当标记某类型时可自动触发其他关联类型
 */
class TypedDirtyTracker {
public:
    TypedDirtyTracker();
    ~TypedDirtyTracker() = default;
    
    // 禁止拷贝
    TypedDirtyTracker(const TypedDirtyTracker&) = delete;
    TypedDirtyTracker& operator=(const TypedDirtyTracker&) = delete;
    
    // ========================================================================
    // 触发器配置
    // ========================================================================
    
    /**
     * 添加触发规则：当 triggerType 被标记时，自动触发 targetType
     * 
     * 例如：addTrigger(LIGHT_AFFECTED, PERSISTENCE)
     * 表示当光照更新时，自动标记需要持久化
     * 
     * ⚠️ 死锁警告：禁止配置环形触发依赖！
     * 例如：A->B, B->A 会导致死锁
     * 此方法会检测直接环（A->B, B->A）并拒绝
     * 
     * @return true 如果成功添加，false 如果检测到环形依赖
     */
    bool addTrigger(DirtyType triggerType, DirtyType targetType);
    
    /**
     * 移除触发规则
     */
    void removeTrigger(DirtyType triggerType, DirtyType targetType);
    
    /**
     * 清除所有触发规则
     */
    void clearTriggers();
    
    /**
     * 设置是否启用触发器（默认启用）
     */
    void setTriggersEnabled(bool enabled) { triggersEnabled_ = enabled; }
    bool isTriggersEnabled() const { return triggersEnabled_; }
    
    // ========================================================================
    // 标记操作
    // ========================================================================
    
    /**
     * 标记 Section 为脏
     * @param type 脏标记类型
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     */
    void markDirty(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 标记 Section 为脏（使用打包坐标）
     */
    void markDirty(DirtyType type, int64_t sectionPos);
    
    /**
     * 批量标记为脏
     */
    void markDirtyBulk(DirtyType type, const int64_t* positions, int count);
    
    /**
     * 标记 Section 为干净
     */
    void markClean(DirtyType type, int sx, int sy, int sz);
    
    /**
     * 标记 Section 为干净（使用打包坐标）
     */
    void markClean(DirtyType type, int64_t sectionPos);
    
    /**
     * 批量标记为干净
     */
    void markCleanBulk(DirtyType type, const int64_t* positions, int count);
    
    /**
     * 从所有类型中移除
     */
    void markCleanAll(int64_t sectionPos);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 检查是否为脏
     */
    bool isDirty(DirtyType type, int sx, int sy, int sz) const;
    bool isDirty(DirtyType type, int64_t sectionPos) const;
    
    /**
     * 检查是否在任何类型中为脏
     */
    bool isAnyDirty(int64_t sectionPos) const;
    
    /**
     * 获取脏 Section 列表
     */
    std::vector<int64_t> getDirtySections(DirtyType type) const;
    
    /**
     * 获取并清空脏 Section 列表
     * @param type 类型
     * @param outPositions 输出数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int consumeDirtySections(DirtyType type, int64_t* outPositions, int maxCount);
    
    /**
     * 获取脏 Section 数量
     */
    size_t getDirtyCount(DirtyType type) const;
    
    /**
     * 获取所有类型的总脏数量
     */
    size_t getTotalDirtyCount() const;
    
    /**
     * 清空指定类型的所有脏标记
     */
    void clear(DirtyType type);
    
    /**
     * 清空所有类型的脏标记
     */
    void clearAll();

private:
    // ========================================================================
    // 内部实现
    // ========================================================================
    
    /**
     * 内部标记方法（不触发触发器）
     */
    void markDirtyInternal(DirtyType type, int64_t sectionPos);
    
    /**
     * 执行触发器（标记关联类型）
     */
    void executeTriggers(DirtyType type, int64_t sectionPos);
    
    // 每种类型一个独立的 set
    std::array<std::unordered_set<int64_t>, static_cast<size_t>(DirtyType::COUNT)> dirtySets_;
    
    // 每种类型一个独立的 SpinLock（高频写优化）
    mutable std::array<SpinLock, static_cast<size_t>(DirtyType::COUNT)> locks_;
    
    // 触发器规则：triggers_[i] 的每个 bit j 表示类型 i 触发类型 j
    std::array<std::bitset<static_cast<size_t>(DirtyType::COUNT)>, 
               static_cast<size_t>(DirtyType::COUNT)> triggers_;
    
    // 触发器是否启用
    bool triggersEnabled_ = true;
    
    // 获取类型索引
    static size_t typeIndex(DirtyType type) {
        return static_cast<size_t>(type);
    }
};

} // namespace crust

#endif // CRUST_TYPED_DIRTY_TRACKER_H
