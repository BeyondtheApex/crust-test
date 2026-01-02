/**
 * GlobalDirtyTracker - 全局脏状态追踪器单例
 * 
 * 追踪需要处理的 Section 状态：
 * - DirtyType: 使用 int64_t 坐标存储 (统一使用 Section 坐标 sx, sy, sz)
 *   - UNSAVED: 需要保存到磁盘
 *   - LIGHT_AFFECTED: 光照已更新
 * 
 * 设计特点：
 * - 所有状态都使用 int64_t 坐标存储，避免指针反查开销
 * - 使用 ankerl::unordered_dense::set 开放寻址哈希集
 * - 每种类型独立锁，支持高并发
 * - 触发器机制：标记某类型时可自动触发其他类型
 */

#ifndef CRUST_GLOBAL_DIRTY_TRACKER_H
#define CRUST_GLOBAL_DIRTY_TRACKER_H

#include "crust_core.h"
#include "memory/Allocator.h"  // for SpinLock
#include "ankerl/unordered_dense.h"
#include <array>
#include <bitset>
#include <cstdint>

namespace crust {

/**
 * 脏标记类型 (统一使用 Section 坐标: sx, sy, sz)
 */
enum class DirtyType : uint8_t {
    UNSAVED = 0,              // 需要保存到磁盘
    LIGHT_AFFECTED = 1,       // 光照已更新
    
    COUNT = 2
};

/**
 * 全局脏状态追踪器
 */
class GlobalDirtyTracker {
public:
    // 单例访问
    static GlobalDirtyTracker& getInstance() {
        static GlobalDirtyTracker instance;
        return instance;
    }
    
    // 禁止拷贝
    GlobalDirtyTracker(const GlobalDirtyTracker&) = delete;
    GlobalDirtyTracker& operator=(const GlobalDirtyTracker&) = delete;
    
    // ========================================================================
    // 坐标打包工具
    // ========================================================================
    
    /**
     * 打包 Section 坐标 (用于 LIGHT_AFFECTED)
     */
    static int64_t packSectionPos(int sx, int sy, int sz) {
        // sx: 22位, sy: 8位 (偏移128), sz: 22位
        int64_t syOffset = static_cast<int64_t>(sy + 128) & 0xFF;
        return (static_cast<int64_t>(sx) & 0x3FFFFF) |
               (syOffset << 22) |
               ((static_cast<int64_t>(sz) & 0x3FFFFF) << 30);
    }
    
    static void unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz) {
        sx = static_cast<int32_t>((packed << 42) >> 42);  // 符号扩展 22 位
        sy = static_cast<int32_t>((packed >> 22) & 0xFF) - 128;
        sz = static_cast<int32_t>((packed << 12) >> 42);  // 符号扩展 22 位
    }
    
    // ========================================================================
    // 标记操作
    // ========================================================================
    
    /**
     * 标记为脏 (通过打包坐标)
     */
    void markDirty(DirtyType type, int64_t packedPos);
    
    /**
     * 批量标记
     */
    void markDirtyBulk(DirtyType type, const int64_t* positions, int count);
    
    /**
     * 标记为干净
     */
    void markClean(DirtyType type, int64_t packedPos);
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    bool isDirty(DirtyType type, int64_t packedPos) const;
    size_t getDirtyCount(DirtyType type) const;
    
    /**
     * 获取脏坐标 (不消费)
     */
    int getDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) const;
    
    /**
     * 获取并消费脏坐标
     */
    int consumeDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount);
    
    /**
     * 清空指定类型
     */
    void clear(DirtyType type);
    
    /**
     * 清空所有类型
     */
    void clearAll();
    
    // ========================================================================
    // 触发器配置
    // ========================================================================
    
    /**
     * 添加触发规则：当 triggerType 被标记时，自动触发 targetType
     * 
     * 所有类型统一使用 Section 坐标，无需坐标转换
     * 
     * @return true 成功，false 检测到环形依赖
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
     * 设置触发器是否启用
     */
    void setTriggersEnabled(bool enabled) { triggersEnabled_ = enabled; }
    bool isTriggersEnabled() const { return triggersEnabled_; }

private:
    GlobalDirtyTracker();
    ~GlobalDirtyTracker() = default;
    
    // 存储
    std::array<ankerl::unordered_dense::set<int64_t>, 
               static_cast<size_t>(DirtyType::COUNT)> dirtySets_;
    mutable std::array<SpinLock, static_cast<size_t>(DirtyType::COUNT)> locks_;
    
    // 触发器：triggers_[i].test(j) 表示类型 i 触发类型 j
    std::array<std::bitset<static_cast<size_t>(DirtyType::COUNT)>, 
               static_cast<size_t>(DirtyType::COUNT)> triggers_;
    bool triggersEnabled_ = true;
    
    // 内部方法
    bool markDirtyInternal(DirtyType type, int64_t packedPos);  // 返回是否为新插入
    void executeTriggers(DirtyType type, int64_t packedPos);
    
    static size_t typeIndex(DirtyType type) {
        return static_cast<size_t>(type);
    }
};

} // namespace crust

#endif // CRUST_GLOBAL_DIRTY_TRACKER_H
