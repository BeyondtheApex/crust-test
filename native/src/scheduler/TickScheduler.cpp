/**
 * TickScheduler.cpp - 全局 Tick 调度器实现
 */

#include "scheduler/TickScheduler.h"
#include <algorithm>
#include <limits>

namespace crust {

// ============================================================================
// 内部辅助
// ============================================================================

uint64_t TickScheduler::makeKey(int worldId, int sx, int sy, int sz) const {
    // 位布局: world_id (8 bits) | section_y (8 bits) | section_x (24 bits) | section_z (24 bits)
    constexpr uint64_t MASK_24 = 0xFFFFFF;
    return (static_cast<uint64_t>(worldId & 0xFF) << 56) |
           (static_cast<uint64_t>(sy & 0xFF) << 48) |
           (static_cast<uint64_t>(sx & MASK_24) << 24) |
           (static_cast<uint64_t>(sz & MASK_24));
}

bool TickScheduler::isValidEntry(const SectionTickRef& ref) const {
    // 懒删除验证：检查 Map 中是否存在且时间匹配
    uint64_t key = ref.toKey();
    auto it = next_tick_map_.find(key);
    if (it == next_tick_map_.end()) {
        return false;  // Section 已卸载
    }
    return it->second == ref.trigger_tick;  // 时间匹配
}

// ============================================================================
// Section 生命周期
// ============================================================================

void TickScheduler::onSectionLoad(int worldId, int sx, int sy, int sz, int64_t minTriggerTick) {
    if (minTriggerTick == std::numeric_limits<int64_t>::max()) {
        return;  // 该 Section 没有 Tick，不需要调度
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    uint64_t key = makeKey(worldId, sx, sy, sz);
    
    // 检查是否已存在
    auto it = next_tick_map_.find(key);
    if (it != next_tick_map_.end()) {
        // 已存在，检查是否需要更新
        if (minTriggerTick < it->second) {
            it->second = minTriggerTick;
            // 推入新的堆条目（旧条目会在弹出时被懒删除）
            SectionTickRef ref;
            ref.trigger_tick = minTriggerTick;
            ref.world_id = worldId;
            ref.section_x = sx;
            ref.section_y = sy;
            ref.section_z = sz;
            global_queue_.push(ref);
        }
    } else {
        // 新 Section
        next_tick_map_[key] = minTriggerTick;
        
        SectionTickRef ref;
        ref.trigger_tick = minTriggerTick;
        ref.world_id = worldId;
        ref.section_x = sx;
        ref.section_y = sy;
        ref.section_z = sz;
        global_queue_.push(ref);
    }
}

void TickScheduler::onSectionUnload(int worldId, int sx, int sy, int sz) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    uint64_t key = makeKey(worldId, sx, sy, sz);
    next_tick_map_.erase(key);
    
    // 堆中的条目会在弹出时被懒删除
}

void TickScheduler::updateSectionNextTick(int worldId, int sx, int sy, int sz, int64_t newMinTriggerTick) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    uint64_t key = makeKey(worldId, sx, sy, sz);
    
    if (newMinTriggerTick == std::numeric_limits<int64_t>::max()) {
        // 该 Section 已无 Tick
        next_tick_map_.erase(key);
        return;
    }
    
    auto it = next_tick_map_.find(key);
    if (it == next_tick_map_.end()) {
        // 新条目
        next_tick_map_[key] = newMinTriggerTick;
    } else if (newMinTriggerTick < it->second) {
        // 更早的时间
        it->second = newMinTriggerTick;
    } else if (newMinTriggerTick > it->second) {
        // 更晚的时间（可能是因为最早的 Tick 被执行了）
        it->second = newMinTriggerTick;
    } else {
        return;  // 时间相同，无需更新
    }
    
    // 推入堆（旧条目会被懒删除）
    SectionTickRef ref;
    ref.trigger_tick = newMinTriggerTick;
    ref.world_id = worldId;
    ref.section_x = sx;
    ref.section_y = sy;
    ref.section_z = sz;
    global_queue_.push(ref);
}

// ============================================================================
// Tick 调度
// ============================================================================

std::vector<SectionTickRef> TickScheduler::collectExpiredSections(int64_t gameTime, size_t maxSections) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    std::vector<SectionTickRef> result;
    if (maxSections > 0) {
        result.reserve(maxSections);
    }
    
    while (!global_queue_.empty()) {
        const SectionTickRef& top = global_queue_.top();
        
        // 检查是否到期
        if (top.trigger_tick > gameTime) {
            break;  // 剩余的都是未到期的
        }
        
        // 弹出
        SectionTickRef ref = top;
        global_queue_.pop();
        
        // 懒删除验证
        if (!isValidEntry(ref)) {
            continue;  // 无效条目，跳过
        }
        
        result.push_back(ref);
        
        if (maxSections > 0 && result.size() >= maxSections) {
            break;
        }
    }
    
    return result;
}

size_t TickScheduler::collectExpiredSections(int64_t gameTime, SectionTickRef* outBuffer, size_t bufferSize) {
    if (!outBuffer || bufferSize == 0) {
        return 0;
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    size_t count = 0;
    
    while (!global_queue_.empty() && count < bufferSize) {
        const SectionTickRef& top = global_queue_.top();
        
        // 检查是否到期
        if (top.trigger_tick > gameTime) {
            break;
        }
        
        // 弹出
        SectionTickRef ref = top;
        global_queue_.pop();
        
        // 懒删除验证
        if (!isValidEntry(ref)) {
            continue;
        }
        
        outBuffer[count++] = ref;
    }
    
    return count;
}

size_t TickScheduler::tick(int64_t gameTime, size_t maxTicks, const SectionCallback& callback) {
    auto sections = collectExpiredSections(gameTime, maxTicks);
    
    for (const auto& ref : sections) {
        callback(ref.world_id, ref.section_x, ref.section_y, ref.section_z);
    }
    
    return sections.size();
}

// ============================================================================
// 查询接口
// ============================================================================

size_t TickScheduler::getScheduledSectionCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return next_tick_map_.size();
}

bool TickScheduler::isSectionScheduled(int worldId, int sx, int sy, int sz) const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t key = makeKey(worldId, sx, sy, sz);
    return next_tick_map_.find(key) != next_tick_map_.end();
}

int64_t TickScheduler::getSectionNextTick(int worldId, int sx, int sy, int sz) const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t key = makeKey(worldId, sx, sy, sz);
    auto it = next_tick_map_.find(key);
    if (it != next_tick_map_.end()) {
        return it->second;
    }
    return std::numeric_limits<int64_t>::max();
}

void TickScheduler::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 清空堆
    while (!global_queue_.empty()) {
        global_queue_.pop();
    }
    
    next_tick_map_.clear();
}

} // namespace crust
