/**
 * SectionTickData 实现
 */

#include "memory/SectionTickData.h"
#include "memory/Allocator.h"
#include <algorithm>
#include <limits>

namespace crust {

// ============================================================================
// SectionTickData å®žçŽ°
// ============================================================================

SectionTickData::SectionTickData()
    : count_(0)
    , flags_(0)
    , overflow_(nullptr)
{
    // å†…è”æ•°ç»„ä¸éœ€è¦åˆå§‹åŒ–ï¼Œç”± count_ æŽ§åˆ¶æœ‰æ•ˆèŒƒå›´
}

SectionTickData::~SectionTickData() {
    if (overflow_) {
        releaseTickOverflow(overflow_);
        overflow_ = nullptr;
    }
}

SectionTickData::SectionTickData(SectionTickData&& other) noexcept
    : count_(other.count_)
    , flags_(other.flags_)
    , overflow_(other.overflow_)
    , mutex_()  // SpinLock 禁止拷贝/移动，需要默认构造新锁
{
    std::memcpy(inline_, other.inline_, sizeof(TickEntry) * std::min(count_, INLINE_TICK_CAPACITY));
    other.count_ = 0;
    other.flags_ = 0;
    other.overflow_ = nullptr;
}

SectionTickData& SectionTickData::operator=(SectionTickData&& other) noexcept {
    if (this != &other) {
        // å½’è¿˜æ—§çš„ overflow åˆ°æ± 
        if (overflow_) {
            releaseTickOverflow(overflow_);
        }
        
        count_ = other.count_;
        flags_ = other.flags_;
        overflow_ = other.overflow_;
        std::memcpy(inline_, other.inline_, sizeof(TickEntry) * std::min(count_, INLINE_TICK_CAPACITY));
        
        other.count_ = 0;
        other.flags_ = 0;
        other.overflow_ = nullptr;
    }
    return *this;
}

// ============================================================================
// å†…éƒ¨æ–¹æ³•
// ============================================================================

int SectionTickData::findEntry(uint16_t packedPos, uint16_t targetId, TickType type) const {
    for (int i = 0; i < count_; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry->matches(packedPos, targetId, type)) {
            return i;
        }
    }
    return -1;
}

int SectionTickData::findEntryByPosAndType(uint16_t packedPos, TickType type) const {
    for (int i = 0; i < count_; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry->matchesPosAndType(packedPos, type)) {
            return i;
        }
    }
    return -1;
}

TickEntry* SectionTickData::getEntryPtr(int index) {
    if (index < 0 || index >= count_) return nullptr;
    if (index < INLINE_TICK_CAPACITY) {
        return &inline_[index];
    }
    if (overflow_) {
        int overflowIdx = index - INLINE_TICK_CAPACITY;
        if (overflowIdx < static_cast<int>(overflow_->size())) {
            return &(*overflow_)[overflowIdx];
        }
    }
    return nullptr;
}

const TickEntry* SectionTickData::getEntryPtr(int index) const {
    if (index < 0 || index >= count_) return nullptr;
    if (index < INLINE_TICK_CAPACITY) {
        return &inline_[index];
    }
    if (overflow_) {
        int overflowIdx = index - INLINE_TICK_CAPACITY;
        if (overflowIdx < static_cast<int>(overflow_->size())) {
            return &(*overflow_)[overflowIdx];
        }
    }
    return nullptr;
}

bool SectionTickData::appendEntry(const TickEntry& entry) {
    if (count_ < INLINE_TICK_CAPACITY) {
        inline_[count_++] = entry;
        flags_ &= ~FLAG_SORTED;
        return true;
    }
    
    // éœ€è¦æº¢å‡ºå­˜å‚¨ - ä»Žæ± åˆ†é…
    if (!overflow_) {
        overflow_ = allocateTickOverflow(64);
    }
    overflow_->push_back(entry);
    count_++;
    flags_ &= ~FLAG_SORTED;
    return true;
}

void SectionTickData::removeEntryAt(int index) {
    if (index < 0 || index >= count_) return;
    
    int lastIdx = count_ - 1;
    
    if (index != lastIdx) {
        // Swap with last
        TickEntry* target = getEntryPtr(index);
        const TickEntry* last = getEntryPtr(lastIdx);
        if (target && last) {
            *target = *last;
        }
    }
    
    // Pop last
    if (lastIdx >= INLINE_TICK_CAPACITY && overflow_ && !overflow_->empty()) {
        overflow_->pop_back();
    }
    count_--;
    flags_ &= ~FLAG_SORTED;
}

// ============================================================================
// Tick æ“ä½œ
// ============================================================================

bool SectionTickData::addTick(int localX, int localY, int localZ,
                              uint16_t targetId, int32_t delay, int64_t gameTime,
                              int64_t subTickOrder, TickPriority priority, TickType type) {
    SpinLockGuard lock(mutex_);
    
    uint16_t packedPos = TickEntry::packPos(localX, localY, localZ);
    
    // æ£€æŸ¥æ˜¯å¦å·²å­˜åœ¨ç›¸åŒçš„ tick
    if (findEntry(packedPos, targetId, type) >= 0) {
        return false;  // å·²å­˜åœ¨
    }
    
    TickEntry entry;
    entry.packed_pos = packedPos;
    entry.target_id = targetId;
    entry.trigger_tick = gameTime + static_cast<int64_t>(delay);
    entry.sub_tick_order = subTickOrder;
    entry.priority = static_cast<int8_t>(priority);
    entry.setType(type);
    
    return appendEntry(entry);
}

bool SectionTickData::removeTick(int localX, int localY, int localZ, TickType type) {
    SpinLockGuard lock(mutex_);
    
    uint16_t packedPos = TickEntry::packPos(localX, localY, localZ);
    int idx = findEntryByPosAndType(packedPos, type);
    
    if (idx < 0) return false;
    
    removeEntryAt(idx);
    return true;
}

bool SectionTickData::removeTickExact(int localX, int localY, int localZ,
                                       uint16_t targetId, TickType type) {
    SpinLockGuard lock(mutex_);
    
    uint16_t packedPos = TickEntry::packPos(localX, localY, localZ);
    int idx = findEntry(packedPos, targetId, type);
    
    if (idx < 0) return false;
    
    removeEntryAt(idx);
    return true;
}

bool SectionTickData::hasScheduledTick(int localX, int localY, int localZ,
                                        uint16_t targetId, TickType type) const {
    SpinLockGuard lock(mutex_);
    
    uint16_t packedPos = TickEntry::packPos(localX, localY, localZ);
    return findEntry(packedPos, targetId, type) >= 0;
}

// ============================================================================
// æ‰¹é‡æ“ä½œ
// ============================================================================

uint16_t SectionTickData::getCount(TickType type) const {
    SpinLockGuard lock(mutex_);
    
    uint16_t result = 0;
    for (int i = 0; i < count_; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->getType() == type) {
            result++;
        }
    }
    return result;
}

int SectionTickData::getExpiredTicks(int64_t gameTime, TickType type,
                                      TickEntry* outEntries, int maxCount) const {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    int32_t gt = static_cast<int32_t>(gameTime);
    
    for (int i = 0; i < count_ && result < maxCount; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->getType() == type && entry->trigger_tick <= gt) {
            outEntries[result++] = *entry;
        }
    }
    return result;
}

int SectionTickData::removeExpiredTicks(int64_t gameTime, TickType type) {
    SpinLockGuard lock(mutex_);
    
    int removed = 0;
    int32_t gt = static_cast<int32_t>(gameTime);
    
    // ä»ŽåŽå¾€å‰éåŽ†ï¼Œé¿å…ç´¢å¼•æ··ä¹±
    for (int i = count_ - 1; i >= 0; --i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->getType() == type && entry->trigger_tick <= gt) {
            removeEntryAt(i);
            removed++;
        }
    }
    return removed;
}

int SectionTickData::enumerateTicks(const TickType* type, TickEntry* outEntries, int maxCount) const {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    for (int i = 0; i < count_ && result < maxCount; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry) {
            if (type == nullptr || entry->getType() == *type) {
                outEntries[result++] = *entry;
            }
        }
    }
    return result;
}

int64_t SectionTickData::getMinTriggerTick() const {
    SpinLockGuard lock(mutex_);
    
    if (count_ == 0) {
        return std::numeric_limits<int64_t>::max();
    }
    
    int64_t minTick = std::numeric_limits<int64_t>::max();
    for (int i = 0; i < count_; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->trigger_tick < minTick) {
            minTick = entry->trigger_tick;
        }
    }
    return minTick;
}

int SectionTickData::getExpiredTicks(int64_t gameTime, TickEntry* outEntries, int maxCount) const {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    for (int i = 0; i < count_ && result < maxCount; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->trigger_tick <= gameTime) {
            outEntries[result++] = *entry;
        }
    }
    return result;
}

int SectionTickData::pollExpiredTicks(int64_t gameTime, TickEntry* outEntries, int maxCount) {
    SpinLockGuard lock(mutex_);
    
    int result = 0;
    
    // 从后往前遍历，这样删除不会影响前面的索引
    for (int i = count_ - 1; i >= 0 && result < maxCount; --i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->trigger_tick <= gameTime) {
            outEntries[result++] = *entry;
            removeEntryAt(i);
        }
    }
    
    return result;
}

void SectionTickData::clear() {
    SpinLockGuard lock(mutex_);
    
    count_ = 0;
    flags_ = 0;
    // 释放 overflow 回池 (不仅仅是 clear)
    if (overflow_) {
        releaseTickOverflow(overflow_);
        overflow_ = nullptr;
    }
}

void SectionTickData::clear(TickType type) {
    SpinLockGuard lock(mutex_);
    
    // ä»ŽåŽå¾€å‰ç§»é™¤
    for (int i = count_ - 1; i >= 0; --i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry && entry->getType() == type) {
            removeEntryAt(i);
        }
    }
}

// ============================================================================
// åºåˆ—åŒ–
// ============================================================================

size_t SectionTickData::getSerializedSize() const {
    SpinLockGuard lock(mutex_);
    // 4 å­—èŠ‚ header (count + flags) + count * sizeof(TickEntry)
    return 4 + count_ * sizeof(TickEntry);
}

size_t SectionTickData::serialize(void* buffer, size_t bufferSize) const {
    SpinLockGuard lock(mutex_);
    
    size_t needed = getSerializedSize();
    if (bufferSize < needed) return 0;
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    
    // Header
    *reinterpret_cast<uint16_t*>(ptr) = count_;
    ptr += 2;
    *reinterpret_cast<uint16_t*>(ptr) = flags_;
    ptr += 2;
    
    // Entries
    for (int i = 0; i < count_; ++i) {
        const TickEntry* entry = getEntryPtr(i);
        if (entry) {
            std::memcpy(ptr, entry, sizeof(TickEntry));
            ptr += sizeof(TickEntry);
        }
    }
    
    return needed;
}

bool SectionTickData::deserialize(const void* buffer, size_t bufferSize) {
    SpinLockGuard lock(mutex_);
    
    if (bufferSize < 4) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(buffer);
    
    uint16_t newCount = *reinterpret_cast<const uint16_t*>(ptr);
    ptr += 2;
    uint16_t newFlags = *reinterpret_cast<const uint16_t*>(ptr);
    ptr += 2;
    
    size_t needed = 4 + newCount * sizeof(TickEntry);
    if (bufferSize < needed) return false;
    
    // æ¸…ç©ºçŽ°æœ‰æ•°æ®
    count_ = 0;
    flags_ = newFlags;
    if (overflow_) {
        overflow_->clear();
    }
    
    // è¯»å– entries
    for (int i = 0; i < newCount; ++i) {
        TickEntry entry;
        std::memcpy(&entry, ptr, sizeof(TickEntry));
        ptr += sizeof(TickEntry);
        appendEntry(entry);
    }
    
    return true;
}

size_t SectionTickData::getMemoryUsage() const {
    SpinLockGuard lock(mutex_);
    
    size_t usage = sizeof(SectionTickData);
    if (overflow_) {
        usage += sizeof(std::vector<TickEntry>);
        usage += overflow_->capacity() * sizeof(TickEntry);
    }
    return usage;
}

// ============================================================================
// SectionTickDataPool å®žçŽ°
// ============================================================================

SectionTickDataPool& SectionTickDataPool::instance() {
    static SectionTickDataPool pool;
    return pool;
}

SectionTickDataPool::SectionTickDataPool() = default;
SectionTickDataPool::~SectionTickDataPool() = default;

uint32_t SectionTickDataPool::allocate() {
    uint32_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
    size_t shardIdx = getShardIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (!shard.free_list.empty()) {
        uint32_t localIdx = shard.free_list.back();
        shard.free_list.pop_back();
        shard.entries[localIdx] = std::make_unique<SectionTickData>();
        return makeId(shardIdx, localIdx);
    }
    
    size_t localIdx = shard.entries.size();
    shard.entries.push_back(std::make_unique<SectionTickData>());
    return makeId(shardIdx, localIdx);
}

void SectionTickDataPool::release(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx < shard.entries.size() && shard.entries[localIdx]) {
        shard.entries[localIdx]->clear();
        shard.free_list.push_back(static_cast<uint32_t>(localIdx));
    }
}

SectionTickData* SectionTickDataPool::get(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    std::lock_guard<std::mutex> lock(shard.mutex);
    
    if (localIdx < shard.entries.size()) {
        return shard.entries[localIdx].get();
    }
    return nullptr;
}

const SectionTickData* SectionTickDataPool::get(uint32_t id) const {
    return const_cast<SectionTickDataPool*>(this)->get(id);
}

size_t SectionTickDataPool::getUsedCount() const {
    size_t count = 0;
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        const Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        count += shard.entries.size() - shard.free_list.size();
    }
    return count;
}

void SectionTickDataPool::clear() {
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        Shard& shard = shards_[i];
        std::lock_guard<std::mutex> lock(shard.mutex);
        shard.entries.clear();
        shard.free_list.clear();
    }
    next_id_.store(0, std::memory_order_relaxed);
}

} // namespace crust
