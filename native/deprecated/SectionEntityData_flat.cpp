/**
 * SectionEntityData 实现
 */

#include "memory/SectionEntityData.h"
#include "memory/Allocator.h"
#include <algorithm>

namespace crust {

// ============================================================================
// SectionEntityData 实现
// ============================================================================

SectionEntityData::SectionEntityData()
    : count_(0)
    , flags_(0)
    , reserved_(0)
    , overflow_(nullptr)
    , scratchpad_used_(0)
    , fragmented_bytes_(0)
{
}

SectionEntityData::~SectionEntityData() {
    if (overflow_) {
        releaseEntityOverflow(overflow_);
    }
}

SectionEntityData::SectionEntityData(SectionEntityData&& other) noexcept
    : count_(other.count_)
    , flags_(other.flags_)
    , reserved_(other.reserved_)
    , overflow_(other.overflow_)
    , nbt_data_(std::move(other.nbt_data_))
    , scratchpad_(std::move(other.scratchpad_))
    , scratchpad_used_(other.scratchpad_used_)
    , fragmented_bytes_(other.fragmented_bytes_)
    , mutex_()  // SpinLock 禁止拷贝/移动，需要默认构造新锁
{
    std::memcpy(inline_, other.inline_, sizeof(EntityIndex) * INLINE_ENTITY_CAPACITY);
    other.count_ = 0;
    other.flags_ = 0;
    other.overflow_ = nullptr;
    other.scratchpad_used_ = 0;
    other.fragmented_bytes_ = 0;
}

SectionEntityData& SectionEntityData::operator=(SectionEntityData&& other) noexcept {
    if (this != &other) {
        // 归还旧的 overflow 到池
        if (overflow_) {
            releaseEntityOverflow(overflow_);
        }
        
        count_ = other.count_;
        flags_ = other.flags_;
        reserved_ = other.reserved_;
        overflow_ = other.overflow_;
        nbt_data_ = std::move(other.nbt_data_);
        scratchpad_ = std::move(other.scratchpad_);
        scratchpad_used_ = other.scratchpad_used_;
        fragmented_bytes_ = other.fragmented_bytes_;
        std::memcpy(inline_, other.inline_, sizeof(EntityIndex) * INLINE_ENTITY_CAPACITY);
        
        other.count_ = 0;
        other.flags_ = 0;
        other.overflow_ = nullptr;
        other.scratchpad_used_ = 0;
        other.fragmented_bytes_ = 0;
    }
    return *this;
}

// ============================================================================
// 内部方法
// ============================================================================

int SectionEntityData::findEntity(uint64_t uuidHigh, uint64_t uuidLow) const {
    for (int i = 0; i < count_; ++i) {
        const EntityIndex* idx = getIndexPtr(i);
        if (idx && idx->uuid_high == uuidHigh && idx->uuid_low == uuidLow) {
            return i;
        }
    }
    return -1;
}

EntityIndex* SectionEntityData::getIndexPtr(int index) {
    if (index < 0 || index >= count_) return nullptr;
    if (index < INLINE_ENTITY_CAPACITY) {
        return &inline_[index];
    }
    if (overflow_) {
        int overflowIdx = index - INLINE_ENTITY_CAPACITY;
        if (overflowIdx < static_cast<int>(overflow_->size())) {
            return &(*overflow_)[overflowIdx];
        }
    }
    return nullptr;
}

const EntityIndex* SectionEntityData::getIndexPtr(int index) const {
    if (index < 0 || index >= count_) return nullptr;
    if (index < INLINE_ENTITY_CAPACITY) {
        return &inline_[index];
    }
    if (overflow_) {
        int overflowIdx = index - INLINE_ENTITY_CAPACITY;
        if (overflowIdx < static_cast<int>(overflow_->size())) {
            return &(*overflow_)[overflowIdx];
        }
    }
    return nullptr;
}

bool SectionEntityData::appendIndex(const EntityIndex& index) {
    if (count_ < INLINE_ENTITY_CAPACITY) {
        inline_[count_++] = index;
        return true;
    }
    
    if (!overflow_) {
        overflow_ = allocateEntityOverflow(16);
    }
    overflow_->push_back(index);
    count_++;
    return true;
}

void SectionEntityData::removeIndexAt(int index) {
    if (index < 0 || index >= count_) return;
    
    int lastIdx = count_ - 1;
    
    if (index != lastIdx) {
        EntityIndex* target = getIndexPtr(index);
        const EntityIndex* last = getIndexPtr(lastIdx);
        if (target && last) {
            *target = *last;
        }
    }
    
    if (lastIdx >= INLINE_ENTITY_CAPACITY && overflow_ && !overflow_->empty()) {
        overflow_->pop_back();
    }
    count_--;
}

uint32_t SectionEntityData::appendNbtData(const void* data, uint32_t size) {
    uint32_t offset = static_cast<uint32_t>(nbt_data_.size());
    nbt_data_.insert(nbt_data_.end(),
                     static_cast<const uint8_t*>(data),
                     static_cast<const uint8_t*>(data) + size);
    return offset;
}

// ============================================================================
// 实体操作
// ============================================================================

bool SectionEntityData::addEntity(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId,
                                   const void* nbtData, uint32_t nbtSize) {
    SpinLockGuard lock(mutex_);
    
    if (nbtSize > 65535) return false;
    
    if (findEntity(uuidHigh, uuidLow) >= 0) {
        return false;  // 已存在
    }
    
    uint32_t offset = appendNbtData(nbtData, nbtSize);
    
    EntityIndex idx;
    idx.uuid_high = uuidHigh;
    idx.uuid_low = uuidLow;
    idx.nbt_offset = offset;
    idx.nbt_size = static_cast<uint16_t>(nbtSize);
    idx.type_id = typeId;
    idx.flags = 0;
    idx.container_page_id = 0xFFFFFFFF;  // 无容器
    idx.bb_width = 0;
    idx.bb_height = 0;
    idx.flags2 = 0;
    idx.reserved1 = 0;
    idx.pos_x = 0;
    idx.pos_y = 0;
    idx.pos_z = 0;
    idx.motion_x = 0;
    idx.motion_y = 0;
    idx.motion_z = 0;
    idx.health = 0;
    idx.on_ground = 0;
    idx.fall_flying = 0;
    idx.fire = -1;
    
    return appendIndex(idx);
}

bool SectionEntityData::updateEntity(uint64_t uuidHigh, uint64_t uuidLow,
                                      const void* nbtData, uint32_t nbtSize) {
    SpinLockGuard lock(mutex_);
    
    if (nbtSize > 65535) return false;
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return false;
    
    EntityIndex* entry = getIndexPtr(idx);
    if (!entry) return false;
    
    uint32_t oldSize = entry->nbt_size;
    
    if (nbtSize <= oldSize) {
        // 原地更新
        std::memcpy(nbt_data_.data() + entry->nbt_offset, nbtData, nbtSize);
        entry->nbt_size = static_cast<uint16_t>(nbtSize);
        fragmented_bytes_ += (oldSize - nbtSize);
    } else {
        // 追加到末尾
        fragmented_bytes_ += oldSize;
        entry->nbt_offset = appendNbtData(nbtData, nbtSize);
        entry->nbt_size = static_cast<uint16_t>(nbtSize);
    }
    
    return true;
}

bool SectionEntityData::removeEntity(uint64_t uuidHigh, uint64_t uuidLow) {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return false;
    
    EntityIndex* entry = getIndexPtr(idx);
    if (entry) {
        fragmented_bytes_ += entry->nbt_size;
    }
    
    removeIndexAt(idx);
    return true;
}

bool SectionEntityData::hasEntity(uint64_t uuidHigh, uint64_t uuidLow) const {
    SpinLockGuard lock(mutex_);
    return findEntity(uuidHigh, uuidLow) >= 0;
}

const void* SectionEntityData::getEntityNbt(uint64_t uuidHigh, uint64_t uuidLow, uint32_t* outSize) const {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const EntityIndex* entry = getIndexPtr(idx);
    if (!entry) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    if (outSize) *outSize = entry->nbt_size;
    return nbt_data_.data() + entry->nbt_offset;
}

bool SectionEntityData::setEntityContainer(uint64_t uuidHigh, uint64_t uuidLow, uint32_t containerPageId) {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return false;
    
    EntityIndex* entry = getIndexPtr(idx);
    if (!entry) return false;
    
    entry->container_page_id = containerPageId;
    return true;
}

uint32_t SectionEntityData::getEntityContainer(uint64_t uuidHigh, uint64_t uuidLow) const {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return 0xFFFFFFFF;
    
    const EntityIndex* entry = getIndexPtr(idx);
    if (!entry) return 0xFFFFFFFF;
    
    return entry->container_page_id;
}

EntityIndex* SectionEntityData::getEntityMutable(uint64_t uuidHigh, uint64_t uuidLow) {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return nullptr;
    
    return getIndexPtr(idx);
}

const EntityIndex* SectionEntityData::getEntity(uint64_t uuidHigh, uint64_t uuidLow) const {
    SpinLockGuard lock(mutex_);
    
    int idx = findEntity(uuidHigh, uuidLow);
    if (idx < 0) return nullptr;
    
    return getIndexPtr(idx);
}

// ============================================================================
// 批量操作
// ============================================================================

const EntityIndex* SectionEntityData::getEntityAt(int index) const {
    SpinLockGuard lock(mutex_);
    return getIndexPtr(index);
}

const void* SectionEntityData::getEntityNbtAt(int index, uint32_t* outSize) const {
    SpinLockGuard lock(mutex_);
    
    const EntityIndex* entry = getIndexPtr(index);
    if (!entry) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    if (outSize) *outSize = entry->nbt_size;
    return nbt_data_.data() + entry->nbt_offset;
}

int SectionEntityData::enumerateEntities(EntityIndex* outEntries, int maxCount) const {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    for (int i = 0; i < count_ && result < maxCount; ++i) {
        const EntityIndex* entry = getIndexPtr(i);
        if (entry) {
            outEntries[result++] = *entry;
        }
    }
    return result;
}

int SectionEntityData::enumerateEntitiesByType(uint8_t typeId, 
                                                EntityIndex* outEntries, 
                                                int maxCount) const {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    for (int i = 0; i < count_ && result < maxCount; ++i) {
        const EntityIndex* entry = getIndexPtr(i);
        if (entry && entry->type_id == typeId) {
            outEntries[result++] = *entry;
        }
    }
    return result;
}

void SectionEntityData::clear() {
    SpinLockGuard lock(mutex_);
    
    count_ = 0;
    flags_ = 0;
    // 释放 overflow 回池 (不仅仅是 clear)
    if (overflow_) {
        releaseEntityOverflow(overflow_);
        overflow_ = nullptr;
    }
    nbt_data_.clear();
    fragmented_bytes_ = 0;
}

bool SectionEntityData::needsCompaction() const {
    // 碎片 > 4KB 或 碎片 > 有效数据的 50%
    if (fragmented_bytes_ > 4096) {
        return true;
    }
    size_t validBytes = nbt_data_.size() - fragmented_bytes_;
    if (validBytes > 0 && fragmented_bytes_ > validBytes) {
        return true;
    }
    return false;
}

void SectionEntityData::compact() {
    SpinLockGuard lock(mutex_);
    
    if (fragmented_bytes_ == 0 || count_ == 0) {
        return;  // 无需整理
    }
    
    // 计算有效数据大小
    size_t validBytes = 0;
    for (int i = 0; i < count_; ++i) {
        const EntityIndex* entry = getIndexPtr(i);
        if (entry) {
            validBytes += entry->nbt_size;
        }
    }
    
    // 分配新 buffer
    std::vector<uint8_t> newNbtData;
    newNbtData.reserve(validBytes + 1024);  // 预留一点空间
    
    // 紧凑拷贝有效数据并更新偏移
    for (int i = 0; i < count_; ++i) {
        EntityIndex* entry = getIndexPtr(i);
        if (entry && entry->nbt_size > 0) {
            uint32_t oldOffset = entry->nbt_offset;
            uint32_t newOffset = static_cast<uint32_t>(newNbtData.size());
            
            // 拷贝 NBT 数据
            if (oldOffset + entry->nbt_size <= nbt_data_.size()) {
                newNbtData.insert(newNbtData.end(),
                    nbt_data_.begin() + oldOffset,
                    nbt_data_.begin() + oldOffset + entry->nbt_size);
                
                // 更新偏移
                entry->nbt_offset = newOffset;
            }
        }
    }
    
    // 交换 buffer
    nbt_data_ = std::move(newNbtData);
    fragmented_bytes_ = 0;
}

// ============================================================================
// Scratchpad API
// ============================================================================

void* SectionEntityData::allocateScratchpad(uint32_t size) {
    SpinLockGuard lock(mutex_);
    
    if (scratchpad_.size() < size) {
        scratchpad_.resize(std::max(size, 64u * 1024u));  // è‡³å°‘ 64KB
    }
    scratchpad_used_ = size;
    return scratchpad_.data();
}

bool SectionEntityData::commitScratchpad(uint64_t uuidHigh, uint64_t uuidLow, uint8_t typeId, 
                                          uint32_t actualSize) {
    // addEntity 会加锁
    if (actualSize > scratchpad_.size()) return false;
    
    bool result = addEntity(uuidHigh, uuidLow, typeId, scratchpad_.data(), actualSize);
    scratchpad_used_ = 0;
    return result;
}

void SectionEntityData::discardScratchpad() {
    SpinLockGuard lock(mutex_);
    scratchpad_used_ = 0;
}

// ============================================================================
// 内存和序列化
// ============================================================================

size_t SectionEntityData::getMemoryUsage() const {
    SpinLockGuard lock(mutex_);
    
    size_t usage = sizeof(SectionEntityData);
    if (overflow_) {
        usage += sizeof(std::vector<EntityIndex>);
        usage += overflow_->capacity() * sizeof(EntityIndex);
    }
    usage += nbt_data_.capacity();
    usage += scratchpad_.capacity();
    return usage;
}

size_t SectionEntityData::getSerializedSize() const {
    SpinLockGuard lock(mutex_);
    // 4 å­—èŠ‚ header + count * sizeof(EntityIndex) + nbt_data_size
    return 4 + count_ * sizeof(EntityIndex) + 4 + nbt_data_.size();
}

size_t SectionEntityData::serialize(void* buffer, size_t bufferSize) const {
    SpinLockGuard lock(mutex_);
    
    size_t needed = getSerializedSize();
    if (bufferSize < needed) return 0;
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    
    // Header: count + flags
    *ptr++ = count_;
    *ptr++ = flags_;
    *reinterpret_cast<uint16_t*>(ptr) = reserved_;
    ptr += 2;
    
    // Indices
    for (int i = 0; i < count_; ++i) {
        const EntityIndex* entry = getIndexPtr(i);
        if (entry) {
            std::memcpy(ptr, entry, sizeof(EntityIndex));
            ptr += sizeof(EntityIndex);
        }
    }
    
    // NBT data size + data
    uint32_t nbtSize = static_cast<uint32_t>(nbt_data_.size());
    *reinterpret_cast<uint32_t*>(ptr) = nbtSize;
    ptr += 4;
    std::memcpy(ptr, nbt_data_.data(), nbtSize);
    
    return needed;
}

bool SectionEntityData::deserialize(const void* buffer, size_t bufferSize) {
    SpinLockGuard lock(mutex_);
    
    if (bufferSize < 4) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(buffer);
    
    uint8_t newCount = *ptr++;
    uint8_t newFlags = *ptr++;
    ptr += 2;  // reserved
    
    size_t indexSize = newCount * sizeof(EntityIndex);
    if (bufferSize < 4 + indexSize + 4) return false;
    
    // Clear
    count_ = 0;
    flags_ = newFlags;
    if (overflow_) overflow_->clear();
    nbt_data_.clear();
    
    // Read indices
    for (int i = 0; i < newCount; ++i) {
        EntityIndex entry;
        std::memcpy(&entry, ptr, sizeof(EntityIndex));
        ptr += sizeof(EntityIndex);
        appendIndex(entry);
    }
    
    // Read NBT data
    uint32_t nbtSize = *reinterpret_cast<const uint32_t*>(ptr);
    ptr += 4;
    
    if (bufferSize < 4 + indexSize + 4 + nbtSize) return false;
    
    nbt_data_.insert(nbt_data_.end(), ptr, ptr + nbtSize);
    
    return true;
}

void SectionEntityData::remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping) {
    if (idMapping.empty()) return;
    
    SpinLockGuard lock(mutex_);
    
    for (int i = 0; i < count_; ++i) {
        EntityIndex* entry = getIndexPtr(i);
        if (entry && entry->hasContainer()) {
            auto it = idMapping.find(entry->container_page_id);
            if (it != idMapping.end()) {
                entry->container_page_id = it->second;
            }
        }
    }
}

// ============================================================================
// SectionEntityDataPool 实现
// ============================================================================

SectionEntityDataPool& SectionEntityDataPool::instance() {
    static SectionEntityDataPool pool;
    return pool;
}

SectionEntityDataPool::SectionEntityDataPool() = default;
SectionEntityDataPool::~SectionEntityDataPool() = default;

uint32_t SectionEntityDataPool::allocate() {
    uint32_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
    size_t shardIdx = getShardIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (!shard.free_list.empty()) {
        uint32_t localIdx = shard.free_list.back();
        shard.free_list.pop_back();
        shard.entries[localIdx] = std::make_unique<SectionEntityData>();
        return makeId(shardIdx, localIdx);
    }
    
    size_t localIdx = shard.entries.size();
    shard.entries.push_back(std::make_unique<SectionEntityData>());
    return makeId(shardIdx, localIdx);
}

void SectionEntityDataPool::release(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx < shard.entries.size() && shard.entries[localIdx]) {
        shard.entries[localIdx]->clear();
        shard.free_list.push_back(static_cast<uint32_t>(localIdx));
    }
}

SectionEntityData* SectionEntityDataPool::get(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx < shard.entries.size()) {
        return shard.entries[localIdx].get();
    }
    return nullptr;
}

const SectionEntityData* SectionEntityDataPool::get(uint32_t id) const {
    return const_cast<SectionEntityDataPool*>(this)->get(id);
}

size_t SectionEntityDataPool::getUsedCount() const {
    size_t count = 0;
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        const Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        count += shard.entries.size() - shard.free_list.size();
    }
    return count;
}

void SectionEntityDataPool::clear() {
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        shard.entries.clear();
        shard.free_list.clear();
    }
    next_id_.store(0, std::memory_order_relaxed);
}

} // namespace crust
