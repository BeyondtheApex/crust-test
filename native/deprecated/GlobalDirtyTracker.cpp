/**
 * GlobalDirtyTracker.cpp - 全局脏状态追踪器实现 (兼容层)
 * 
 * 委托给 SharedDirtyTracker 实现
 */

#include "sync/GlobalDirtyTracker.h"

namespace crust {

// ============================================================================
// 构造函数
// ============================================================================

GlobalDirtyTracker::GlobalDirtyTracker() 
    : triggersEnabled_(true) 
{
    // 分配本地后备内存
    size_t requiredSize = sync::SharedDirtyTracker::getRequiredSize();
    localMemory_ = std::make_unique<uint8_t[]>(requiredSize);
    
    // 初始化本地追踪器
    sharedTracker_.initialize(localMemory_.get());
    
    // 默认触发规则：LIGHT_AFFECTED -> UNSAVED
    addTrigger(DirtyType::LIGHT_AFFECTED, DirtyType::UNSAVED);
}

// ============================================================================
// 初始化
// ============================================================================

bool GlobalDirtyTracker::initializeShared(void* sharedMemory) {
    if (!sharedMemory) return false;
    
    // 切换到共享内存
    if (sharedTracker_.initialize(sharedMemory)) {
        // 释放本地后备内存
        localMemory_.reset();
        return true;
    }
    return false;
}

bool GlobalDirtyTracker::attachShared(void* sharedMemory, bool readOnly) {
    if (!sharedMemory) return false;
    
    if (sharedTracker_.attach(sharedMemory, readOnly)) {
        localMemory_.reset();
        return true;
    }
    return false;
}

bool GlobalDirtyTracker::isInitialized() const {
    return sharedTracker_.isInitialized();
}

// ============================================================================
// 触发器配置
// ============================================================================

bool GlobalDirtyTracker::addTrigger(DirtyType triggerType, DirtyType targetType) {
    if (triggerType == targetType) return false;
    
    size_t triggerIdx = static_cast<size_t>(triggerType);
    size_t targetIdx = static_cast<size_t>(targetType);
    
    if (triggerIdx >= static_cast<size_t>(DirtyType::COUNT) ||
        targetIdx >= static_cast<size_t>(DirtyType::COUNT)) {
        return false;
    }
    
    // 简单环检测
    if (triggers_[targetIdx].test(triggerIdx)) {
        return false;
    }
    
    triggers_[triggerIdx].set(targetIdx);
    return true;
}

void GlobalDirtyTracker::removeTrigger(DirtyType triggerType, DirtyType targetType) {
    size_t triggerIdx = static_cast<size_t>(triggerType);
    size_t targetIdx = static_cast<size_t>(targetType);
    
    if (triggerIdx < static_cast<size_t>(DirtyType::COUNT) &&
        targetIdx < static_cast<size_t>(DirtyType::COUNT)) {
        triggers_[triggerIdx].reset(targetIdx);
    }
}

void GlobalDirtyTracker::clearTriggers() {
    for (auto& trigger : triggers_) {
        trigger.reset();
    }
}

void GlobalDirtyTracker::executeTriggers(DirtyType type, int sx, int sy, int sz) {
    if (!triggersEnabled_) return;
    
    size_t typeIdx = static_cast<size_t>(type);
    if (typeIdx >= static_cast<size_t>(DirtyType::COUNT)) return;
    
    const auto& triggerBits = triggers_[typeIdx];
    
    for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
        if (triggerBits.test(targetIdx)) {
            sharedTracker_.markDirty(toSharedType(static_cast<DirtyType>(targetIdx)), sx, sy, sz);
        }
    }
}

// ============================================================================
// 标记操作
// ============================================================================

void GlobalDirtyTracker::markDirty(DirtyType type, int64_t packedPos) {
    int sx, sy, sz;
    unpackSectionPos(packedPos, sx, sy, sz);
    
    if (sharedTracker_.markDirty(toSharedType(type), sx, sy, sz)) {
        // 新标记，执行触发器
        executeTriggers(type, sx, sy, sz);
    }
}

void GlobalDirtyTracker::markDirtyBulk(DirtyType type, const int64_t* positions, int count) {
    if (!positions || count <= 0) return;
    
    for (int i = 0; i < count; ++i) {
        markDirty(type, positions[i]);
    }
}

void GlobalDirtyTracker::markClean(DirtyType type, int64_t packedPos) {
    int sx, sy, sz;
    unpackSectionPos(packedPos, sx, sy, sz);
    sharedTracker_.markClean(toSharedType(type), sx, sy, sz);
}

// ============================================================================
// 查询操作
// ============================================================================

bool GlobalDirtyTracker::isDirty(DirtyType type, int64_t packedPos) const {
    int sx, sy, sz;
    unpackSectionPos(packedPos, sx, sy, sz);
    return sharedTracker_.isDirty(toSharedType(type), sx, sy, sz);
}

size_t GlobalDirtyTracker::getDirtyCount(DirtyType type) const {
    return sharedTracker_.getDirtyCount(toSharedType(type));
}

int GlobalDirtyTracker::getDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) const {
    if (!outPositions || maxCount <= 0) return 0;
    
    int count = 0;
    sharedTracker_.forEachDirty(toSharedType(type), [&](int sx, int sy, int sz) {
        if (count >= maxCount) return false;
        outPositions[count++] = packSectionPos(sx, sy, sz);
        return true;
    });
    return count;
}

int GlobalDirtyTracker::consumeDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) {
    if (!outPositions || maxCount <= 0) return 0;
    
    // 获取脏位置
    int count = getDirtyPositions(type, outPositions, maxCount);
    
    // 清除已获取的位置
    for (int i = 0; i < count; ++i) {
        markClean(type, outPositions[i]);
    }
    
    return count;
}

void GlobalDirtyTracker::clear(DirtyType type) {
    sharedTracker_.clearType(toSharedType(type));
}

void GlobalDirtyTracker::clearAll() {
    sharedTracker_.clearAll();
}

} // namespace crust
