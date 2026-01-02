/**
 * GlobalDirtyTracker.cpp - 全局脏状态追踪器实现
 */

#include "sync/GlobalDirtyTracker.h"
#include <algorithm>
#include <vector>

namespace crust {

// ============================================================================
// 构造函数
// ============================================================================

GlobalDirtyTracker::GlobalDirtyTracker() 
    : triggersEnabled_(true) 
{
    // 默认触发规则：LIGHT_AFFECTED -> UNSAVED
    // 当 Section 光照更新时，自动标记对应 Chunk 需要保存
    addTrigger(DirtyType::LIGHT_AFFECTED, DirtyType::UNSAVED);
}

// ============================================================================
// 触发器配置
// ============================================================================

bool GlobalDirtyTracker::addTrigger(DirtyType triggerType, DirtyType targetType) {
    // 避免自触发
    if (triggerType == targetType) return false;
    
    size_t triggerIdx = typeIndex(triggerType);
    size_t targetIdx = typeIndex(targetType);
    
    // 死锁检测：检查是否会形成环形依赖
    if (triggers_[targetIdx].test(triggerIdx)) {
        return false;  // A->B 且 B->A
    }
    
    // 深度优先搜索检测更复杂的环
    std::bitset<static_cast<size_t>(DirtyType::COUNT)> visited;
    std::vector<size_t> stack;
    stack.push_back(targetIdx);
    
    while (!stack.empty()) {
        size_t current = stack.back();
        stack.pop_back();
        
        if (current == triggerIdx) {
            return false;  // 检测到环
        }
        
        if (visited.test(current)) continue;
        visited.set(current);
        
        for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
            if (triggers_[current].test(i) && !visited.test(i)) {
                stack.push_back(i);
            }
        }
    }
    
    triggers_[triggerIdx].set(targetIdx);
    return true;
}

void GlobalDirtyTracker::removeTrigger(DirtyType triggerType, DirtyType targetType) {
    triggers_[typeIndex(triggerType)].reset(typeIndex(targetType));
}

void GlobalDirtyTracker::clearTriggers() {
    for (auto& trigger : triggers_) {
        trigger.reset();
    }
}

// ============================================================================
// 内部方法
// ============================================================================

bool GlobalDirtyTracker::markDirtyInternal(DirtyType type, int64_t packedPos) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    auto result = dirtySets_[idx].insert(packedPos);
    return result.second;  // true 表示真正新插入
}

void GlobalDirtyTracker::executeTriggers(DirtyType triggerType, int64_t packedPos) {
    if (!triggersEnabled_) return;
    
    size_t triggerIdx = typeIndex(triggerType);
    const auto& triggerBits = triggers_[triggerIdx];
    
    for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
        if (!triggerBits.test(targetIdx)) continue;
        
        // 所有类型统一使用 Section 坐标，无需转换
        markDirtyInternal(static_cast<DirtyType>(targetIdx), packedPos);
    }
}

// ============================================================================
// 标记操作
// ============================================================================

void GlobalDirtyTracker::markDirty(DirtyType type, int64_t packedPos) {
    // 只有真正新插入时才触发，避免重复触发和潜在死循环
    if (markDirtyInternal(type, packedPos)) {
        executeTriggers(type, packedPos);
    }
}

void GlobalDirtyTracker::markDirtyBulk(DirtyType type, const int64_t* positions, int count) {
    if (!positions || count <= 0) return;
    
    // 收集新插入的位置
    std::vector<int64_t> newlyInserted;
    newlyInserted.reserve(count);  // 最坏情况全部是新的
    
    size_t idx = typeIndex(type);
    {
        SpinLockGuard guard(locks_[idx]);
        for (int i = 0; i < count; ++i) {
            auto result = dirtySets_[idx].insert(positions[i]);
            if (result.second) {
                newlyInserted.push_back(positions[i]);
            }
        }
    }
    
    // 只对真正新插入的执行触发器
    for (int64_t pos : newlyInserted) {
        executeTriggers(type, pos);
    }
}

void GlobalDirtyTracker::markClean(DirtyType type, int64_t packedPos) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].erase(packedPos);
}

// ============================================================================
// 查询操作
// ============================================================================

bool GlobalDirtyTracker::isDirty(DirtyType type, int64_t packedPos) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return dirtySets_[idx].contains(packedPos);
}

size_t GlobalDirtyTracker::getDirtyCount(DirtyType type) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return dirtySets_[idx].size();
}

int GlobalDirtyTracker::getDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) const {
    if (!outPositions || maxCount <= 0) return 0;
    
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    
    const auto& set = dirtySets_[idx];
    int count = 0;
    for (auto it = set.begin(); it != set.end() && count < maxCount; ++it) {
        outPositions[count++] = *it;
    }
    return count;
}

int GlobalDirtyTracker::consumeDirtyPositions(DirtyType type, int64_t* outPositions, int maxCount) {
    if (!outPositions || maxCount <= 0) return 0;
    
    size_t idx = typeIndex(type);
    
    // 使用 swap 将整个 set 换出，避免 erase 的 O(N²) 灾难
    ankerl::unordered_dense::set<int64_t> swappedOut;
    {
        SpinLockGuard guard(locks_[idx]);
        std::swap(swappedOut, dirtySets_[idx]);
    }
    
    // 从换出的 set 拷贝到输出数组
    int count = 0;
    for (auto it = swappedOut.begin(); it != swappedOut.end() && count < maxCount; ++it) {
        outPositions[count++] = *it;
    }
    
    // 如果有超出 maxCount 的元素，放回原 set
    if (count < static_cast<int>(swappedOut.size())) {
        SpinLockGuard guard(locks_[idx]);
        int skipped = 0;
        for (const auto& pos : swappedOut) {
            if (skipped++ >= count) {
                dirtySets_[idx].insert(pos);
            }
        }
    }
    
    return count;
}

void GlobalDirtyTracker::clear(DirtyType type) {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].clear();
}

void GlobalDirtyTracker::clearAll() {
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        dirtySets_[i].clear();
    }
}

} // namespace crust
