/**
 * MemoryPool 实现
 */

#include "memory/MemoryPool.h"
#include <algorithm>

namespace crust {

// ============================================================================
// SectionPool
// ============================================================================

SectionPool::SectionPool(size_t preAllocate)
    : airSection_(nullptr)
    , totalAllocated_(0)
    , deduplicatedCount_(0)
{
    // 预分配
    freeList_.reserve(preAllocate);
    for (size_t i = 0; i < preAllocate; ++i) {
        freeList_.push_back(createNew());
    }
    
    // 创建空气单例
    airSection_ = createNew();
    airSection_->fill(AIR_BLOCK_ID);
    airSection_->updateContentHash();
    // 设置高引用计数防止被回收
    for (int i = 0; i < 1000; ++i) {
        airSection_->addRef();
    }
}

SectionPool::~SectionPool() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 释放空闲列表
    for (Section* section : freeList_) {
        delete section;
    }
    freeList_.clear();
    
    // 释放去重表中的 Section
    // 注意: 这些 Section 可能仍被引用，这里只是清理管理结构
    dedupTable_.clear();
    
    // 释放单例
    if (airSection_) {
        delete airSection_;
        airSection_ = nullptr;
    }
}

Section* SectionPool::createNew() {
    ++totalAllocated_;
    return new Section();
}

Section* SectionPool::allocate() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (!freeList_.empty()) {
        Section* section = freeList_.back();
        freeList_.pop_back();
        // 重置 Section
        section->fill(AIR_BLOCK_ID);
        section->clearDirty();
        section->clearNeedsLightUpdate();
        return section;
    }
    
    return createNew();
}

void SectionPool::release(Section* section) {
    if (!section || isSingleton(section)) {
        return;
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 从去重表移除
    auto it = dedupTable_.find(section->getContentHash());
    if (it != dedupTable_.end() && it->second == section) {
        dedupTable_.erase(it);
    }
    
    // 回收到池中（限制池大小）
    if (freeList_.size() < 256) {
        freeList_.push_back(section);
    } else {
        delete section;
    }
}

Section* SectionPool::getAirSection() {
    return airSection_;
}

bool SectionPool::isSingleton(const Section* section) const {
    return section == airSection_;
}

Section* SectionPool::getWritable(Section* section) {
    if (!section) {
        return allocate();
    }
    
    // 单例不能写，必须复制
    if (isSingleton(section)) {
        return section->clone();
    }
    
    // 如果不是共享的，直接返回
    if (!section->isShared()) {
        return section;
    }
    
    // 共享的需要 COW
    Section* copy = section->clone();
    section->release();
    return copy;
}

Section* SectionPool::deduplicate(Section* section) {
    if (!section || isSingleton(section)) {
        return section;
    }
    
    // 更新哈希
    section->updateContentHash();
    uint64_t hash = section->getContentHash();
    
    Section* toRelease = nullptr;
    Section* result = section;
    
    {
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 检查是否已存在相同内容
        auto it = dedupTable_.find(hash);
        if (it != dedupTable_.end()) {
            Section* existing = it->second;
            
            // 验证内容确实相同（防止哈希冲突）
            if (std::memcmp(existing->getBlockDataPtr(), 
                            section->getBlockDataPtr(), 
                            SECTION_VOLUME * sizeof(uint16_t)) == 0) {
                // 使用已存在的
                existing->addRef();
                toRelease = section;
                ++deduplicatedCount_;
                result = existing;
            }
        }
        
        if (result == section) {
            // 添加到去重表
            dedupTable_[hash] = section;
        }
    }
    
    // 在锁外释放，避免死锁
    if (toRelease) {
        release(toRelease);
    }
    
    return result;
}

void SectionPool::removeFromDedup(Section* section) {
    if (!section) return;
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = dedupTable_.find(section->getContentHash());
    if (it != dedupTable_.end() && it->second == section) {
        dedupTable_.erase(it);
    }
}

size_t SectionPool::getFreeCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return freeList_.size();
}

// ============================================================================
// MemoryManager
// ============================================================================

MemoryManager& MemoryManager::getInstance() {
    static MemoryManager instance;
    return instance;
}

MemoryManager::MemoryManager()
    : sectionPool_(128)  // 预分配 128 个 Section
{
}

MemoryManager::~MemoryManager() = default;

MemoryManager::MemoryStats MemoryManager::getStats() const {
    MemoryStats stats;
    stats.sectionsAllocated = sectionPool_.getTotalAllocated();
    stats.sectionsFree = sectionPool_.getFreeCount();
    stats.sectionsDeduped = sectionPool_.getDeduplicatedCount();
    
    // 估算内存使用 (每个 Section 约 10KB)
    size_t activeSections = stats.sectionsAllocated - stats.sectionsFree;
    stats.estimatedMemoryBytes = activeSections * (
        SECTION_VOLUME * sizeof(uint16_t) +  // blocks
        SECTION_VOLUME / 2 * 2 +              // lights (如果分配)
        BIOME_VOLUME * sizeof(uint16_t) +    // biomes
        64                                    // 元数据开销
    );
    
    return stats;
}

} // namespace crust
