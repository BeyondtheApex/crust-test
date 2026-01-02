/**
 * GlobalDirtyTracker - 全局脏 Section 追踪器单例
 * 
 * 这是 TypedDirtyTracker 的全局单例包装。
 * 直接使用 Section* 指针，避免句柄转换开销。
 * 
 * 使用方式：
 *   GlobalDirtyTracker::getInstance().markDirty(DirtyType::UNSAVED, section);
 */

#ifndef CRUST_GLOBAL_DIRTY_TRACKER_H
#define CRUST_GLOBAL_DIRTY_TRACKER_H

#include "sync/TypedDirtyTracker.h"

namespace crust {

/**
 * 全局脏 Section 追踪器单例
 * 
 * 包装 TypedDirtyTracker，提供全局访问点
 */
class GlobalDirtyTracker {
public:
    static GlobalDirtyTracker& getInstance() {
        static GlobalDirtyTracker instance;
        return instance;
    }
    
    // 禁止拷贝
    GlobalDirtyTracker(const GlobalDirtyTracker&) = delete;
    GlobalDirtyTracker& operator=(const GlobalDirtyTracker&) = delete;
    
    // ========================================================================
    // 代理到 TypedDirtyTracker
    // ========================================================================
    
    void markDirty(DirtyType type, Section* section) {
        tracker_.markDirty(type, section);
    }
    
    void markDirtyBulk(DirtyType type, Section** sections, int count) {
        tracker_.markDirtyBulk(type, sections, count);
    }
    
    void markClean(DirtyType type, Section* section) {
        tracker_.markClean(type, section);
    }
    
    void markCleanBulk(DirtyType type, Section** sections, int count) {
        tracker_.markCleanBulk(type, sections, count);
    }
    
    void markCleanAll(Section* section) {
        tracker_.markCleanAll(section);
    }
    
    bool isDirty(DirtyType type, Section* section) const {
        return tracker_.isDirty(type, section);
    }
    
    bool isAnyDirty(Section* section) const {
        return tracker_.isAnyDirty(section);
    }
    
    std::vector<Section*> getDirtySections(DirtyType type) const {
        return tracker_.getDirtySections(type);
    }
    
    int getDirtySections(DirtyType type, Section** outSections, int maxCount) const {
        return tracker_.getDirtySections(type, outSections, maxCount);
    }
    
    size_t getDirtyCount(DirtyType type) const {
        return tracker_.getDirtyCount(type);
    }
    
    size_t getTotalDirtyCount() const {
        return tracker_.getTotalDirtyCount();
    }
    
    void clear(DirtyType type) {
        tracker_.clear(type);
    }
    
    void clearAll() {
        tracker_.clearAll();
    }
    
    // 触发器配置
    bool addTrigger(DirtyType triggerType, DirtyType targetType) {
        return tracker_.addTrigger(triggerType, targetType);
    }
    
    void removeTrigger(DirtyType triggerType, DirtyType targetType) {
        tracker_.removeTrigger(triggerType, targetType);
    }
    
    void setTriggersEnabled(bool enabled) {
        tracker_.setTriggersEnabled(enabled);
    }
    
    // ========================================================================
    // 临时状态追踪 (使用坐标存储，用于光照等单次消费场景)
    // ========================================================================
    
    void markTempState(TempStateType type, int64_t packedSectionPos) {
        tracker_.markTempState(type, packedSectionPos);
    }
    
    void markTempState(TempStateType type, int sx, int sy, int sz) {
        tracker_.markTempState(type, sx, sy, sz);
    }
    
    void markTempStateBulk(TempStateType type, const int64_t* positions, int count) {
        tracker_.markTempStateBulk(type, positions, count);
    }
    
    bool isTempState(TempStateType type, int64_t packedSectionPos) const {
        return tracker_.isTempState(type, packedSectionPos);
    }
    
    int consumeTempStateCoords(TempStateType type, int64_t* outPositions, int maxCount) {
        return tracker_.consumeTempStateCoords(type, outPositions, maxCount);
    }
    
    size_t getTempStateCount(TempStateType type) const {
        return tracker_.getTempStateCount(type);
    }
    
    void clearTempState(TempStateType type) {
        tracker_.clearTempState(type);
    }
    
    void clearAllTempStates() {
        tracker_.clearAllTempStates();
    }
    
    // 获取内部 tracker 引用（用于高级操作）
    TypedDirtyTracker& getTracker() { return tracker_; }
    const TypedDirtyTracker& getTracker() const { return tracker_; }

private:
    GlobalDirtyTracker() = default;
    ~GlobalDirtyTracker() = default;
    
    TypedDirtyTracker tracker_;
};

} // namespace crust

#endif // CRUST_GLOBAL_DIRTY_TRACKER_H
