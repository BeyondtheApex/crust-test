/**
 * TypedDirtyTracker 实现
 * 
 * 使用 SpinLock 替代 shared_mutex 优化高频写操作
 * consumeDirtySections 采用"快进快出"策略
 */

#include "sync/TypedDirtyTracker.h"
#include <algorithm>

namespace crust {

// ============================================================================
// 构造函数
// ============================================================================

TypedDirtyTracker::TypedDirtyTracker() 
    : triggersEnabled_(true) 
{
    // 默认触发规则：LIGHT_AFFECTED 触发 PERSISTENCE
    // 当光照更新时，Section 需要保存
    addTrigger(DirtyType::LIGHT_AFFECTED, DirtyType::PERSISTENCE);
}

// ============================================================================
// 触发器配置
// ============================================================================

bool TypedDirtyTracker::addTrigger(DirtyType triggerType, DirtyType targetType) {
    // 避免自触发
    if (triggerType == targetType) return false;
    
    size_t triggerIdx = typeIndex(triggerType);
    size_t targetIdx = typeIndex(targetType);
    
    // 死锁检测：检查是否会形成环形依赖
    // 如果 target 已经触发 trigger，则添加 trigger->target 会形成环
    if (triggers_[targetIdx].test(triggerIdx)) {
        // 检测到环形依赖！A->B 且 B->A
        // 记录警告并拒绝添加
        return false;
    }
    
    // 更复杂的环检测：深度优先搜索
    // 检查从 targetType 出发是否能到达 triggerType
    std::bitset<static_cast<size_t>(DirtyType::COUNT)> visited;
    std::vector<size_t> stack;
    stack.push_back(targetIdx);
    
    while (!stack.empty()) {
        size_t current = stack.back();
        stack.pop_back();
        
        if (current == triggerIdx) {
            // 检测到环：从 target 可以到达 trigger
            return false;
        }
        
        if (visited.test(current)) continue;
        visited.set(current);
        
        // 将当前节点的所有触发目标加入栈
        for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
            if (triggers_[current].test(i) && !visited.test(i)) {
                stack.push_back(i);
            }
        }
    }
    
    // 安全，添加触发规则
    triggers_[triggerIdx].set(targetIdx);
    return true;
}

void TypedDirtyTracker::removeTrigger(DirtyType triggerType, DirtyType targetType) {
    size_t triggerIdx = typeIndex(triggerType);
    size_t targetIdx = typeIndex(targetType);
    triggers_[triggerIdx].reset(targetIdx);
}

void TypedDirtyTracker::clearTriggers() {
    for (auto& trigger : triggers_) {
        trigger.reset();
    }
}

// ============================================================================
// 内部方法
// ============================================================================

void TypedDirtyTracker::markDirtyInternal(DirtyType type, int64_t sectionPos) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].insert(sectionPos);
}

void TypedDirtyTracker::executeTriggers(DirtyType type, int64_t sectionPos) {
    if (!triggersEnabled_) return;
    
    size_t triggerIdx = typeIndex(type);
    const auto& triggerBits = triggers_[triggerIdx];
    
    // 遍历所有可能触发的目标类型
    for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
        if (triggerBits.test(targetIdx)) {
            // 直接调用内部方法，避免递归触发
            markDirtyInternal(static_cast<DirtyType>(targetIdx), sectionPos);
        }
    }
}

// ============================================================================
// 标记操作
// ============================================================================

void TypedDirtyTracker::markDirty(DirtyType type, int sx, int sy, int sz) {
    markDirty(type, packSectionPos(sx, sy, sz));
}

void TypedDirtyTracker::markDirty(DirtyType type, int64_t sectionPos) {
    // 先标记原始类型
    markDirtyInternal(type, sectionPos);
    // 然后执行触发器
    executeTriggers(type, sectionPos);
}

void TypedDirtyTracker::markDirtyBulk(DirtyType type, const int64_t* positions, int count) {
    size_t idx = typeIndex(type);
    
    // 批量标记原始类型
    {
        SpinLockGuard guard(locks_[idx]);
        for (int i = 0; i < count; ++i) {
            dirtySets_[idx].insert(positions[i]);
        }
    }
    
    // 批量执行触发器
    if (triggersEnabled_) {
        size_t triggerIdx = typeIndex(type);
        const auto& triggerBits = triggers_[triggerIdx];
        
        for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
            if (triggerBits.test(targetIdx)) {
                SpinLockGuard guard(locks_[targetIdx]);
                for (int i = 0; i < count; ++i) {
                    dirtySets_[targetIdx].insert(positions[i]);
                }
            }
        }
    }
}

void TypedDirtyTracker::markClean(DirtyType type, int sx, int sy, int sz) {
    markClean(type, packSectionPos(sx, sy, sz));
}

void TypedDirtyTracker::markClean(DirtyType type, int64_t sectionPos) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].erase(sectionPos);
}

void TypedDirtyTracker::markCleanBulk(DirtyType type, const int64_t* positions, int count) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    for (int i = 0; i < count; ++i) {
        dirtySets_[idx].erase(positions[i]);
    }
}

void TypedDirtyTracker::markCleanAll(int64_t sectionPos) {
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        dirtySets_[i].erase(sectionPos);
    }
}

// ============================================================================
// 查询操作
// ============================================================================

bool TypedDirtyTracker::isDirty(DirtyType type, int sx, int sy, int sz) const {
    return isDirty(type, packSectionPos(sx, sy, sz));
}

bool TypedDirtyTracker::isDirty(DirtyType type, int64_t sectionPos) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return dirtySets_[idx].find(sectionPos) != dirtySets_[idx].end();
}

bool TypedDirtyTracker::isAnyDirty(int64_t sectionPos) const {
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        if (dirtySets_[i].find(sectionPos) != dirtySets_[i].end()) {
            return true;
        }
    }
    return false;
}

std::vector<int64_t> TypedDirtyTracker::getDirtySections(DirtyType type) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return std::vector<int64_t>(dirtySets_[idx].begin(), dirtySets_[idx].end());
}

int TypedDirtyTracker::consumeDirtySections(DirtyType type, int64_t* outPositions, int maxCount) {
    size_t idx = typeIndex(type);
    
    // "快进快出"策略：先在锁内移动数据，再在锁外转换
    thread_local std::vector<int64_t> tempBuffer;
    tempBuffer.clear();
    
    // 在锁内只做数据移动
    {
        SpinLockGuard guard(locks_[idx]);
        auto& dirtySet = dirtySets_[idx];
        
        // 预留空间
        int actualCount = std::min(static_cast<int>(dirtySet.size()), maxCount);
        tempBuffer.reserve(actualCount);
        
        auto it = dirtySet.begin();
        while (it != dirtySet.end() && static_cast<int>(tempBuffer.size()) < maxCount) {
            tempBuffer.push_back(*it);
            it = dirtySet.erase(it);
        }
    }
    // 锁已释放
    
    // 在锁外进行格式转换
    int count = static_cast<int>(tempBuffer.size());
    for (int i = 0; i < count; ++i) {
        outPositions[i] = convertToMinecraftFormat(tempBuffer[i]);
    }
    
    return count;
}

size_t TypedDirtyTracker::getDirtyCount(DirtyType type) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return dirtySets_[idx].size();
}

size_t TypedDirtyTracker::getTotalDirtyCount() const {
    size_t total = 0;
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        total += dirtySets_[i].size();
    }
    return total;
}

void TypedDirtyTracker::clear(DirtyType type) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].clear();
}

void TypedDirtyTracker::clearAll() {
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        dirtySets_[i].clear();
    }
}

} // namespace crust
