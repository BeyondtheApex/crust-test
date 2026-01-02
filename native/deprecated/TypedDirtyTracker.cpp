/**
 * TypedDirtyTracker 实现
 * 
 * 直接使用 Section* 指针追踪脏 Section
 * 标记时自动同步更新 Section::flags_ 内存
 */

#include "sync/TypedDirtyTracker.h"
#include "section/Section.h"
#include <algorithm>

namespace crust {

// ============================================================================
// 类型与 Flag 映射
// ============================================================================

uint8_t TypedDirtyTracker::typeToFlag(DirtyType type) {
    switch (type) {
        case DirtyType::UNSAVED:            return Section::FLAG_UNSAVED;
        default:                            return 0;
    }
}

bool TypedDirtyTracker::hasCorrespondingFlag(DirtyType type) {
    // UNSAVED 类型有对应的 Section flag
    return type == DirtyType::UNSAVED;
}

// ============================================================================
// 构造函数
// ============================================================================

TypedDirtyTracker::TypedDirtyTracker() 
    : triggersEnabled_(true) 
{
    // 不再需要默认触发规则
    // LIGHT_AFFECTED 已移至临时状态追踪器，使用独立的 API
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

void TypedDirtyTracker::markDirtyInternal(DirtyType type, Section* section) {
    if (!section) return;
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    dirtySets_[idx].insert(section);
}

void TypedDirtyTracker::updateSectionFlag(Section* section, DirtyType type, bool setFlag) {
    // 只有有对应 flag 的类型才更新
    uint8_t flag = typeToFlag(type);
    if (flag == 0) return;
    if (!section) return;
    
    // 直接操作 flags_ (原子位操作)
    if (setFlag) {
        section->setFlag(flag);
    } else {
        section->clearFlag(flag);
    }
}

void TypedDirtyTracker::executeTriggers(DirtyType type, Section* section) {
    if (!triggersEnabled_) return;
    if (!section) return;
    
    size_t triggerIdx = typeIndex(type);
    const auto& triggerBits = triggers_[triggerIdx];
    
    // 遍历所有可能触发的目标类型
    for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
        if (triggerBits.test(targetIdx)) {
            DirtyType targetType = static_cast<DirtyType>(targetIdx);
            // 直接调用内部方法，避免递归触发
            markDirtyInternal(targetType, section);
            // 同步更新 Section flags
            updateSectionFlag(section, targetType, true);
        }
    }
}

// ============================================================================
// 标记操作
// ============================================================================

void TypedDirtyTracker::markDirty(DirtyType type, Section* section) {
    if (!section) return;
    // 先标记原始类型
    markDirtyInternal(type, section);
    // 同步更新 Section flags
    updateSectionFlag(section, type, true);
    // 然后执行触发器
    executeTriggers(type, section);
}

void TypedDirtyTracker::markDirtyBulk(DirtyType type, Section** sections, int count) {
    if (!sections || count <= 0) return;
    size_t idx = typeIndex(type);
    
    // 批量标记原始类型并更新 flags
    {
        SpinLockGuard guard(locks_[idx]);
        for (int i = 0; i < count; ++i) {
            if (sections[i]) {
                dirtySets_[idx].insert(sections[i]);
            }
        }
    }
    
    // 更新所有 Section 的 flags
    for (int i = 0; i < count; ++i) {
        updateSectionFlag(sections[i], type, true);
    }
    
    // 批量执行触发器
    if (triggersEnabled_) {
        size_t triggerIdx = typeIndex(type);
        const auto& triggerBits = triggers_[triggerIdx];
        
        for (size_t targetIdx = 0; targetIdx < static_cast<size_t>(DirtyType::COUNT); ++targetIdx) {
            if (triggerBits.test(targetIdx)) {
                DirtyType targetType = static_cast<DirtyType>(targetIdx);
                SpinLockGuard guard(locks_[targetIdx]);
                for (int i = 0; i < count; ++i) {
                    if (sections[i]) {
                        dirtySets_[targetIdx].insert(sections[i]);
                    }
                }
                // 更新 flags
                for (int i = 0; i < count; ++i) {
                    updateSectionFlag(sections[i], targetType, true);
                }
            }
        }
    }
}

void TypedDirtyTracker::markClean(DirtyType type, Section* section) {
    if (!section) return;
    size_t idx = typeIndex(type);
    {
        SpinLockGuard guard(locks_[idx]);
        dirtySets_[idx].erase(section);
    }
    // 同步更新 Section flags
    updateSectionFlag(section, type, false);
}

void TypedDirtyTracker::markCleanBulk(DirtyType type, Section** sections, int count) {
    if (!sections || count <= 0) return;
    size_t idx = typeIndex(type);
    {
        SpinLockGuard guard(locks_[idx]);
        for (int i = 0; i < count; ++i) {
            if (sections[i]) {
                dirtySets_[idx].erase(sections[i]);
            }
        }
    }
    // 更新所有 Section 的 flags
    for (int i = 0; i < count; ++i) {
        updateSectionFlag(sections[i], type, false);
    }
}

void TypedDirtyTracker::markCleanAll(Section* section) {
    if (!section) return;
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        {
            SpinLockGuard guard(locks_[i]);
            dirtySets_[i].erase(section);
        }
        // 同步更新 Section flags
        updateSectionFlag(section, static_cast<DirtyType>(i), false);
    }
}

// ============================================================================
// 查询操作
// ============================================================================

bool TypedDirtyTracker::isDirty(DirtyType type, Section* section) const {
    if (!section) return false;
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return dirtySets_[idx].find(section) != dirtySets_[idx].end();
}

bool TypedDirtyTracker::isAnyDirty(Section* section) const {
    if (!section) return false;
    for (size_t i = 0; i < static_cast<size_t>(DirtyType::COUNT); ++i) {
        SpinLockGuard guard(locks_[i]);
        if (dirtySets_[i].find(section) != dirtySets_[i].end()) {
            return true;
        }
    }
    return false;
}

std::vector<Section*> TypedDirtyTracker::getDirtySections(DirtyType type) const {
    size_t idx = typeIndex(type);
    SpinLockGuard guard(locks_[idx]);
    return std::vector<Section*>(dirtySets_[idx].begin(), dirtySets_[idx].end());
}

int TypedDirtyTracker::getDirtySections(DirtyType type, Section** outSections, int maxCount) const {
    if (!outSections || maxCount <= 0) return 0;
    size_t idx = typeIndex(type);
    
    SpinLockGuard guard(locks_[idx]);
    const auto& dirtySet = dirtySets_[idx];
    
    int count = 0;
    for (auto it = dirtySet.begin(); it != dirtySet.end() && count < maxCount; ++it) {
        outSections[count++] = *it;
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

// ============================================================================
// 临时状态追踪 (使用坐标存储)
// ============================================================================

void TypedDirtyTracker::markTempState(TempStateType type, int64_t packedSectionPos) {
    size_t idx = tempTypeIndex(type);
    SpinLockGuard guard(tempStateLocks_[idx]);
    tempStateSets_[idx].insert(packedSectionPos);
}

void TypedDirtyTracker::markTempState(TempStateType type, int sx, int sy, int sz) {
    markTempState(type, packSectionPos(sx, sy, sz));
}

void TypedDirtyTracker::markTempStateBulk(TempStateType type, const int64_t* positions, int count) {
    if (!positions || count <= 0) return;
    size_t idx = tempTypeIndex(type);
    SpinLockGuard guard(tempStateLocks_[idx]);
    for (int i = 0; i < count; ++i) {
        tempStateSets_[idx].insert(positions[i]);
    }
}

bool TypedDirtyTracker::isTempState(TempStateType type, int64_t packedSectionPos) const {
    size_t idx = tempTypeIndex(type);
    SpinLockGuard guard(tempStateLocks_[idx]);
    return tempStateSets_[idx].find(packedSectionPos) != tempStateSets_[idx].end();
}

int TypedDirtyTracker::consumeTempStateCoords(TempStateType type, int64_t* outPositions, int maxCount) {
    if (!outPositions || maxCount <= 0) return 0;
    size_t idx = tempTypeIndex(type);
    
    SpinLockGuard guard(tempStateLocks_[idx]);
    auto& stateSet = tempStateSets_[idx];
    
    int count = 0;
    auto it = stateSet.begin();
    while (it != stateSet.end() && count < maxCount) {
        outPositions[count++] = *it;
        it = stateSet.erase(it);  // 消费：从集合中移除
    }
    
    return count;
}

size_t TypedDirtyTracker::getTempStateCount(TempStateType type) const {
    size_t idx = tempTypeIndex(type);
    SpinLockGuard guard(tempStateLocks_[idx]);
    return tempStateSets_[idx].size();
}

void TypedDirtyTracker::clearTempState(TempStateType type) {
    size_t idx = tempTypeIndex(type);
    SpinLockGuard guard(tempStateLocks_[idx]);
    tempStateSets_[idx].clear();
}

void TypedDirtyTracker::clearAllTempStates() {
    for (size_t i = 0; i < static_cast<size_t>(TempStateType::COUNT); ++i) {
        SpinLockGuard guard(tempStateLocks_[i]);
        tempStateSets_[i].clear();
    }
}

} // namespace crust
