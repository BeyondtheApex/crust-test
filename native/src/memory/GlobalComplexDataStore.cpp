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
    entries_.reserve(1024);  // 预分配
}

GlobalComplexDataStore::~GlobalComplexDataStore() {
    clear();
}

uint32_t GlobalComplexDataStore::allocate(ComplexDataType type) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    uint32_t id;
    if (!free_list_.empty()) {
        id = free_list_.back();
        free_list_.pop_back();
        entries_[id].type = type;
        entries_[id].flags = 0;
    } else {
        id = static_cast<uint32_t>(entries_.size());
        ComplexDataEntry entry;
        entry.type = type;
        entries_.push_back(entry);
    }
    return id;
}

void GlobalComplexDataStore::release(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (id >= entries_.size()) return;
    
    auto& entry = entries_[id];
    if (entry.data) {
        memory::deallocate(entry.data);
        entry.data = nullptr;
    }
    entry.type = ComplexDataType::NONE;
    entry.data_size = 0;
    free_list_.push_back(id);
}

ComplexDataEntry* GlobalComplexDataStore::get(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= entries_.size()) return nullptr;
    return &entries_[id];
}

const ComplexDataEntry* GlobalComplexDataStore::get(uint32_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= entries_.size()) return nullptr;
    return &entries_[id];
}

void GlobalComplexDataStore::setData(uint32_t id, void* data, uint32_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id >= entries_.size()) return;
    
    entries_[id].data = data;
    entries_[id].data_size = size;
}

size_t GlobalComplexDataStore::getUsedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size() - free_list_.size();
}

void GlobalComplexDataStore::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (auto& entry : entries_) {
        if (entry.data) {
            memory::deallocate(entry.data);
        }
    }
    entries_.clear();
    free_list_.clear();
}

} // namespace crust
