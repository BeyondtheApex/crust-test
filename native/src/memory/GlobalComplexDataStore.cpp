/**
 * GlobalComplexDataStore 实现
 */

#include "memory/GlobalComplexDataStore.h"
#include "memory/Allocator.h"

namespace crust {

GlobalComplexDataStore& GlobalComplexDataStore::instance() {
    static GlobalComplexDataStore inst;
    return inst;
}

GlobalComplexDataStore::GlobalComplexDataStore() {
    // 16-shard 初始化，每个 shard 独立管理
}

GlobalComplexDataStore::~GlobalComplexDataStore() {
    clear();
}

uint32_t GlobalComplexDataStore::allocate(ComplexDataType type) {
    // 生成全局唯一 ID
    uint32_t raw_id = next_id_.fetch_add(1, std::memory_order_relaxed);
    size_t shardIdx = getShardIndex(raw_id);
    size_t localIdx = getLocalIndex(raw_id);
    
    uint32_t id = makeId(shardIdx, localIdx);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    // 确保容量足够
    if (localIdx >= shard.entries.size()) {
        shard.entries.resize(localIdx + 1);
    }
    
    shard.entries[localIdx].type = type;
    shard.entries[localIdx].flags = 0;
    
    return id;
}

void GlobalComplexDataStore::release(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return;
    
    auto& entry = shard.entries[localIdx];
    if (entry.data) {
        memory::deallocate(entry.data);
        entry.data = nullptr;
    }
    entry.type = ComplexDataType::NONE;
    entry.data_size = 0;
    
    shard.free_list.push_back(id);
}

ComplexDataEntry* GlobalComplexDataStore::get(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return nullptr;
    return &shard.entries[localIdx];
}

const ComplexDataEntry* GlobalComplexDataStore::get(uint32_t id) const {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    const Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return nullptr;
    return &shard.entries[localIdx];
}

void GlobalComplexDataStore::setData(uint32_t id, void* data, uint32_t size) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return;
    
    shard.entries[localIdx].data = data;
    shard.entries[localIdx].data_size = size;
}

size_t GlobalComplexDataStore::getUsedCount() const {
    size_t total = 0;
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        const Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        total += shard.entries.size() - shard.free_list.size();
    }
    return total;
}

void GlobalComplexDataStore::clear() {
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        
        for (auto& entry : shard.entries) {
            if (entry.data) {
                memory::deallocate(entry.data);
            }
        }
        shard.entries.clear();
        shard.free_list.clear();
    }
    
    next_id_.store(0, std::memory_order_relaxed);
}

} // namespace crust
