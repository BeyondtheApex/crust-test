/**
 * TypedDirtyTracker - 类型化脏 Section 追踪
 * 
 * 按类型分离追踪需要处理的 Section：
 * - UNSAVED: 需要保存到磁盘 (对应 Section::FLAG_UNSAVED)
 * - LIGHT_AFFECTED (临时状态): 光照已更新，需要通知 Java
 * 
 * 设计思路：
 * - 持久状态使用 Section* 指针，标记时自动同步 Section::flags_
 * - 临时状态使用 int64_t 坐标（packedSectionPos），避免反查开销
 * - 每种类型独立的 unordered_set
 * - 使用 SpinLock 替代 shared_mutex (高频写优化)
 * 
 * 标记与 flags_ 对应关系：
 * - UNSAVED ↔ FLAG_UNSAVED (0x01)
 * - LIGHT_AFFECTED: 仅追踪坐标集合，不对应 Section flag
 * 
 * 触发器机制：
 * - 当某类型被标记时，可以自动触发其他类型
 * - 例如 LIGHT_AFFECTED 触发 UNSAVED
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

// 前向声明
class Section;

/**
 * 脏标记类型（持久状态 - 存储 Section* 指针）
 * 
 * 只有 UNSAVED 需要通过 DirtyTracker 追踪并同步 Section::flags_
 */
enum class DirtyType : uint8_t {
    UNSAVED = 0,              // 需要保存到磁盘 (对应 Section::FLAG_UNSAVED)
    
    COUNT = 1                 // 持久类型总数
};

/**
 * 临时状态类型（临时状态 - 存储 int64_t 坐标）
 * 
 * 用于单次消费的状态追踪，不对应 Section::flags_
 * 直接存储打包坐标 (packedSectionPos) 以避免反查开销
 */
enum class TempStateType : uint8_t {
    LIGHT_AFFECTED = 0,       // 光照已更新，需要通知 Java
    
    COUNT = 1                 // 临时类型总数
};

/**
 * 类型化脏 Section 追踪器
 * 
 * 直接使用 Section* 指针追踪脏 Section
 * 标记操作会自动同步更新 Section::flags_ 内存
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
     * 例如：addTrigger(LIGHT_AFFECTED, UNSAVED)
     * 表示当光照更新时，自动标记需要保存
     * 
     * ⚠️ 死锁警告：禁止配置环形触发依赖！
     * 例如：A->B, B->A 会导致死锁
     * 此方法会检测环形依赖并拒绝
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
    // 标记操作 (直接使用 Section*)
    // ========================================================================
    
    /**
     * 标记 Section 为脏
     * 会自动同步更新 Section::flags_ 内存
     * 
     * @param type 脏标记类型
     * @param section Section 指针
     */
    void markDirty(DirtyType type, Section* section);
    
    /**
     * 批量标记为脏
     */
    void markDirtyBulk(DirtyType type, Section** sections, int count);
    
    /**
     * 标记 Section 为干净
     * 会自动同步更新 Section::flags_ 内存
     */
    void markClean(DirtyType type, Section* section);
    
    /**
     * 批量标记为干净
     */
    void markCleanBulk(DirtyType type, Section** sections, int count);
    
    /**
     * 从所有类型中移除
     */
    void markCleanAll(Section* section);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 检查是否在追踪集合中
     */
    bool isDirty(DirtyType type, Section* section) const;
    
    /**
     * 检查是否在任何类型中为脏
     */
    bool isAnyDirty(Section* section) const;
    
    /**
     * 获取脏 Section 指针列表 (vector 版本)
     */
    std::vector<Section*> getDirtySections(DirtyType type) const;
    
    /**
     * 获取脏 Section 指针列表 (数组版本，只读不消费)
     * @param type 类型
     * @param outSections 输出数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int getDirtySections(DirtyType type, Section** outSections, int maxCount) const;
    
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
     * 注意：不会更新 Section::flags_
     */
    void clear(DirtyType type);
    
    /**
     * 清空所有类型的脏标记
     * 注意：不会更新 Section::flags_
     */
    void clearAll();
    
    // ========================================================================
    // 临时状态追踪 (使用坐标存储，单次消费)
    // ========================================================================
    
    /**
     * 标记 Section 坐标为临时状态
     * 不修改 Section::flags_，仅追踪坐标
     * 
     * @param type 临时状态类型
     * @param packedSectionPos 打包的 Section 坐标
     */
    void markTempState(TempStateType type, int64_t packedSectionPos);
    
    /**
     * 标记 Section 坐标为临时状态（坐标版本）
     */
    void markTempState(TempStateType type, int sx, int sy, int sz);
    
    /**
     * 批量标记临时状态
     */
    void markTempStateBulk(TempStateType type, const int64_t* positions, int count);
    
    /**
     * 检查坐标是否处于临时状态
     */
    bool isTempState(TempStateType type, int64_t packedSectionPos) const;
    
    /**
     * 获取并消费临时状态坐标列表
     * @param type 临时状态类型
     * @param outPositions 输出坐标数组
     * @param maxCount 最大数量
     * @return 实际数量
     */
    int consumeTempStateCoords(TempStateType type, int64_t* outPositions, int maxCount);
    
    /**
     * 获取临时状态数量（不消费）
     */
    size_t getTempStateCount(TempStateType type) const;
    
    /**
     * 清空指定临时状态
     */
    void clearTempState(TempStateType type);
    
    /**
     * 清空所有临时状态
     */
    void clearAllTempStates();
    
    // ========================================================================
    // 类型与 Flag 映射
    // ========================================================================
    
    /**
     * 获取 DirtyType 对应的 Section flag 位
     * @return 对应的 FLAG_xxx 常量，如果无对应返回 0
     */
    static uint8_t typeToFlag(DirtyType type);
    
    /**
     * 判断 DirtyType 是否有对应的 Section flag
     */
    static bool hasCorrespondingFlag(DirtyType type);

private:
    // ========================================================================
    // 内部实现
    // ========================================================================
    
    /**
     * 内部标记方法（不触发触发器，不更新 flags_）
     */
    void markDirtyInternal(DirtyType type, Section* section);
    
    /**
     * 执行触发器（标记关联类型）
     */
    void executeTriggers(DirtyType type, Section* section);
    
    /**
     * 更新 Section 的 flags_ 内存
     */
    void updateSectionFlag(Section* section, DirtyType type, bool setFlag);
    
    // 每种类型一个独立的 set (直接存储 Section*)
    std::array<std::unordered_set<Section*>, static_cast<size_t>(DirtyType::COUNT)> dirtySets_;
    
    // 每种类型一个独立的 SpinLock（高频写优化）
    mutable std::array<SpinLock, static_cast<size_t>(DirtyType::COUNT)> locks_;
    
    // 触发器规则：triggers_[i] 的每个 bit j 表示类型 i 触发类型 j
    std::array<std::bitset<static_cast<size_t>(DirtyType::COUNT)>, 
               static_cast<size_t>(DirtyType::COUNT)> triggers_;
    
    // 触发器是否启用
    bool triggersEnabled_ = true;
    
    // ========================================================================
    // 临时状态存储 (使用坐标)
    // ========================================================================
    
    // 临时状态集合 (存储 packedSectionPos)
    std::array<std::unordered_set<int64_t>, static_cast<size_t>(TempStateType::COUNT)> tempStateSets_;
    
    // 临时状态锁
    mutable std::array<SpinLock, static_cast<size_t>(TempStateType::COUNT)> tempStateLocks_;
    
    // 获取类型索引
    static size_t typeIndex(DirtyType type) {
        return static_cast<size_t>(type);
    }
    
    static size_t tempTypeIndex(TempStateType type) {
        return static_cast<size_t>(type);
    }
};

} // namespace crust

#endif // CRUST_TYPED_DIRTY_TRACKER_H
