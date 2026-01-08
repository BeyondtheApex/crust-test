/**
 * GlobalDirtyTracker - 全局脏状态追踪器 (兼容层)
 * 
 * 【重构说明】
 * 此类现在是 SharedDirtyTracker 的薄包装，保持原有 API 兼容性。
 * 内部委托给 SharedDirtyTracker 实现，支持共享内存跨进程读取。
 * 
 * 追踪需要处理的 Section 状态：
 * - DirtyType: 使用 int64_t 坐标存储 (统一使用 Section 坐标 sx, sy, sz)
 *   - UNSAVED: 需要保存到磁盘
 *   - LIGHT_AFFECTED: 光照已更新
 */

#ifndef CRUST_GLOBAL_DIRTY_TRACKER_H
#define CRUST_GLOBAL_DIRTY_TRACKER_H

#include "sync/SharedDirtyTracker.h"
#include <cstdint>
#include <array>
#include <bitset>
#include <memory>

namespace crust {

/**
 * 脏标记类型 (统一使用 Section 坐标: sx, sy, sz)
 * 
 * 【兼容性】保留原有枚举，内部映射到 SharedDirtyType
 */
enum class DirtyType : uint8_t {
    UNSAVED = 0,              // 需要保存到磁盘
    LIGHT_AFFECTED = 1,       // 光照已更新
    MESH_DIRTY = 2,           // 网格需要重建
    
    COUNT = 8                 // 与 SharedDirtyType 对齐
};

/**
 * 全局脏状态追踪器 (兼容层)
 * 
 * 内部使用 SharedDirtyTracker 实现，支持共享内存跨进程读取。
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
    // 初始化 (新增)
    // ========================================================================
    
    /**
     * 初始化共享内存追踪器 (主进程调用)
     * @param sharedMemory 共享内存基地址
     * @return 是否成功
     */
    bool initializeShared(void* sharedMemory);
    
    /**
     * 附加到已存在的共享内存 (GUI/调试进程调用)
     * @param sharedMemory 共享内存基地址
     * @param readOnly 是否只读
     * @return 是否成功
     */
    bool attachShared(void* sharedMemory, bool readOnly = true);
    
    /**
     * 检查是否已初始化
     */
    bool isInitialized() const;
    
    /**
     * 获取内部 SharedDirtyTracker (用于直接访问)
     */
    sync::SharedDirtyTracker* getSharedTracker() { return &sharedTracker_; }
    const sync::SharedDirtyTracker* getSharedTracker() const { return &sharedTracker_; }
    
    // ========================================================================
    // 坐标打包工具
    // ========================================================================
    
    /**
     * 打包 Section 坐标
     */
    static int64_t packSectionPos(int sx, int sy, int sz) {
        return sync::SharedDirtyTracker::packSectionPos(sx, sy, sz);
    }
    
    static void unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz) {
        sync::SharedDirtyTracker::unpackSectionPos(packed, sx, sy, sz);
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
    // 触发器配置 (保留接口，但简化实现)
    // ========================================================================
    
    /**
     * 添加触发规则：当 triggerType 被标记时，自动触发 targetType
     * @return true 成功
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
    
    // 共享内存追踪器
    sync::SharedDirtyTracker sharedTracker_;
    
    // 本地后备存储 (未初始化共享内存时使用)
    std::unique_ptr<uint8_t[]> localMemory_;
    
    // 触发器配置
    std::array<std::bitset<static_cast<size_t>(DirtyType::COUNT)>, 
               static_cast<size_t>(DirtyType::COUNT)> triggers_;
    bool triggersEnabled_ = true;
    
    // 内部方法
    static sync::SharedDirtyType toSharedType(DirtyType type) {
        return static_cast<sync::SharedDirtyType>(static_cast<uint8_t>(type));
    }
    
    void executeTriggers(DirtyType type, int sx, int sy, int sz);
};

} // namespace crust

#endif // CRUST_GLOBAL_DIRTY_TRACKER_H
