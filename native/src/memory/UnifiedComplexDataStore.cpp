/**
 * UnifiedComplexDataStore 实现
 * 
 * Per-World 存储，由 WorldContext 管理生命周期
 */

#include "memory/UnifiedComplexDataStore.h"
#include "memory/UnifiedComplexData.h"  // for INVALID_COMPLEX_ID

namespace crust {

// 移除全局单例 - 现在由 WorldContext 创建和管理
// UnifiedComplexDataStore& UnifiedComplexDataStore::instance() { ... }

UnifiedComplexDataStore::UnifiedComplexDataStore() = default;

UnifiedComplexDataStore::~UnifiedComplexDataStore() {
    clear();
}

uint32_t UnifiedComplexDataStore::allocate() {
    // 尝试从 free_list 分配
    // 使用轮询方式选择 shard 以平衡负载
    uint32_t raw_id = next_id_.fetch_add(1, std::memory_order_relaxed);
    size_t shardIdx = raw_id & SHARD_MASK;
    
    Shard& shard = shards_[shardIdx];
    SpinLockGuard guard(shard.spinlock);
    
    size_t localIdx;
    
    // 优先使用 free_list
    if (!shard.free_list.empty()) {
        localIdx = shard.free_list.back();
        shard.free_list.pop_back();
        
        // 优化：重用已存在的对象，避免反复 new/delete
        if (!shard.slots[localIdx].data) {
            shard.slots[localIdx].data = std::make_unique<UnifiedComplexData>();
        } else {
            // 对象已存在，确保数据是干净的（release 时应该已清理）
            shard.slots[localIdx].data->clear();
        }
        shard.slots[localIdx].used.store(true, std::memory_order_release);
    } else {
        // 分配新槽位
        localIdx = shard.slots.size();
        shard.slots.emplace_back();
        shard.slots[localIdx].data = std::make_unique<UnifiedComplexData>();
        shard.slots[localIdx].used.store(true, std::memory_order_release);
    }
    
    return makeId(shardIdx, localIdx);
}

void UnifiedComplexDataStore::release(uint32_t id) {
    if (id == INVALID_COMPLEX_ID) return;
    
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    SpinLockGuard guard(shard.spinlock);
    
    if (localIdx >= shard.slots.size()) return;
    
    Slot& slot = shard.slots[localIdx];
    if (!slot.used.load(std::memory_order_acquire)) return;
    
    // 优化：保留对象，仅清理数据（避免反复 new/delete）
    if (slot.data) {
        slot.data->clear();
    }
    slot.used.store(false, std::memory_order_release);
    // 不再调用 slot.data.reset() - 保留对象以复用
    
    // 加入 free_list
    shard.free_list.push_back(localIdx);
}

UnifiedComplexData* UnifiedComplexDataStore::get(uint32_t id) {
    if (id == INVALID_COMPLEX_ID) return nullptr;
    
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    // 无锁读取：调用者需保证 ID 生命周期安全
    
    if (localIdx >= shard.slots.size()) return nullptr;
    
    Slot& slot = shard.slots[localIdx];
    if (!slot.used.load(std::memory_order_acquire)) return nullptr;
    
    return slot.data.get();
}

const UnifiedComplexData* UnifiedComplexDataStore::get(uint32_t id) const {
    if (id == INVALID_COMPLEX_ID) return nullptr;
    
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    const Shard& shard = shards_[shardIdx];
    // 无锁读取：调用者需保证 ID 生命周期安全
    
    if (localIdx >= shard.slots.size()) return nullptr;
    
    const Slot& slot = shard.slots[localIdx];
    if (!slot.used.load(std::memory_order_acquire)) return nullptr;
    
    return slot.data.get();
}

UnifiedComplexData* UnifiedComplexDataStore::getOrCreate(uint32_t& id) {
    if (id != INVALID_COMPLEX_ID) {
        UnifiedComplexData* existing = get(id);
        if (existing) return existing;
    }
    
    // 分配新的
    id = allocate();
    return get(id);
}

size_t UnifiedComplexDataStore::getUsedCount() const {
    size_t total = 0;
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        const Shard& shard = shards_[i];
        SpinLockGuard guard(shard.spinlock);
        total += shard.slots.size() - shard.free_list.size();
    }
    return total;
}

size_t UnifiedComplexDataStore::getCapacity() const {
    size_t total = 0;
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        const Shard& shard = shards_[i];
        SpinLockGuard guard(shard.spinlock);
        total += shard.slots.size();
    }
    return total;
}

void UnifiedComplexDataStore::clear() {
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        Shard& shard = shards_[i];
        SpinLockGuard guard(shard.spinlock);
        
        shard.slots.clear();
        shard.free_list.clear();
    }
    
    next_id_.store(0, std::memory_order_relaxed);
}

void UnifiedComplexDataStore::compact() {
    // 压缩：移除尾部的空闲槽位
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        Shard& shard = shards_[i];
        SpinLockGuard guard(shard.spinlock);
        
        // 从尾部移除未使用的槽位
        while (!shard.slots.empty() && !shard.slots.back().used.load(std::memory_order_acquire)) {
            shard.slots.pop_back();
        }
        
        // 重建 free_list (只保留有效的)
        std::vector<size_t> new_free_list;
        for (size_t j = 0; j < shard.slots.size(); ++j) {
            if (!shard.slots[j].used.load(std::memory_order_acquire)) {
                new_free_list.push_back(j);
            }
        }
        shard.free_list = std::move(new_free_list);
    }
}

} // namespace crust
