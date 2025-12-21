/**
 * SectionComplexData 实现
 */

#include "memory/SectionComplexData.h"
#include "memory/Allocator.h"
#include <algorithm>

namespace crust {

// ============================================================================
// SectionComplexData 实现
// ============================================================================

SectionComplexData::SectionComplexData() {
    header_.entry_count = 0;
    header_.entry_capacity = 0;
    header_.data_size = 0;
    header_.data_capacity = 0;
    header_.reserved = 0;
}

SectionComplexData::~SectionComplexData() {
    clear();
}

SectionComplexData::SectionComplexData(SectionComplexData&& other) noexcept
    : header_(other.header_)
    , entries_(std::move(other.entries_))
    , data_(std::move(other.data_))
    , scratchpad_(std::move(other.scratchpad_))
    , scratchpad_used_(other.scratchpad_used_)
    , fragmented_bytes_(other.fragmented_bytes_) {
    other.header_ = SectionComplexDataHeader{};
    other.scratchpad_used_ = 0;
    other.fragmented_bytes_ = 0;
}

SectionComplexData& SectionComplexData::operator=(SectionComplexData&& other) noexcept {
    if (this != &other) {
        header_ = other.header_;
        entries_ = std::move(other.entries_);
        data_ = std::move(other.data_);
        scratchpad_ = std::move(other.scratchpad_);
        scratchpad_used_ = other.scratchpad_used_;
        fragmented_bytes_ = other.fragmented_bytes_;
        
        other.header_ = SectionComplexDataHeader{};
        other.scratchpad_used_ = 0;
        other.fragmented_bytes_ = 0;
    }
    return *this;
}

int SectionComplexData::findEntry(int localX, int localY, int localZ) const {
    uint16_t packed = (static_cast<uint16_t>(localY & 0xF) << 8) | 
                      (static_cast<uint16_t>(localZ & 0xF) << 4) | 
                      static_cast<uint16_t>(localX & 0xF);
    
    for (int i = 0; i < header_.entry_count; ++i) {
        if (entries_[i].getPackedPos() == packed) {
            return i;
        }
    }
    return -1;
}

void SectionComplexData::ensureEntryCapacity(uint16_t needed) {
    if (entries_.capacity() < needed) {
        entries_.reserve(std::max(static_cast<size_t>(needed), entries_.capacity() * 2));
    }
}

void SectionComplexData::ensureDataCapacity(uint32_t needed) {
    if (data_.capacity() < needed) {
        data_.reserve(std::max(static_cast<size_t>(needed), data_.capacity() * 2));
    }
}

bool SectionComplexData::setBlockEntity(int localX, int localY, int localZ,
                                         const void* nbtData, uint32_t nbtSize) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (nbtSize > 65535) return false;  // 超过 uint16 最大值
    
    int idx = findEntry(localX, localY, localZ);
    
    if (idx >= 0) {
        // 更新现有条目
        auto& entry = entries_[idx];
        uint32_t oldSize = entry.nbt_size;
        
        if (nbtSize <= oldSize) {
            // 原地更新
            std::memcpy(data_.data() + entry.nbt_offset, nbtData, nbtSize);
            entry.nbt_size = static_cast<uint16_t>(nbtSize);
            fragmented_bytes_ += (oldSize - nbtSize);
        } else {
            // 追加到末尾，旧位置变碎片
            fragmented_bytes_ += oldSize;
            entry.nbt_offset = static_cast<uint32_t>(data_.size());
            entry.nbt_size = static_cast<uint16_t>(nbtSize);
            
            ensureDataCapacity(static_cast<uint32_t>(data_.size() + nbtSize));
            data_.insert(data_.end(), 
                        static_cast<const uint8_t*>(nbtData),
                        static_cast<const uint8_t*>(nbtData) + nbtSize);
            header_.data_size = static_cast<uint32_t>(data_.size());
        }
    } else {
        // 新增条目
        if (header_.entry_count >= MAX_BLOCK_ENTITIES_PER_SECTION) {
            return false;
        }
        
        BlockEntityEntry entry;
        entry.setPos(localX, localY, localZ);
        entry.nbt_offset = static_cast<uint32_t>(data_.size());
        entry.nbt_size = static_cast<uint16_t>(nbtSize);
        
        ensureEntryCapacity(header_.entry_count + 1);
        entries_.push_back(entry);
        header_.entry_count++;
        
        ensureDataCapacity(static_cast<uint32_t>(data_.size() + nbtSize));
        data_.insert(data_.end(),
                    static_cast<const uint8_t*>(nbtData),
                    static_cast<const uint8_t*>(nbtData) + nbtSize);
        header_.data_size = static_cast<uint32_t>(data_.size());
    }
    
    return true;
}

const void* SectionComplexData::getBlockEntity(int localX, int localY, int localZ,
                                                uint32_t* outSize) const {
    std::lock_guard<std::mutex> lock(mutex_);
    
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const auto& entry = entries_[idx];
    if (outSize) *outSize = entry.nbt_size;
    return data_.data() + entry.nbt_offset;
}

bool SectionComplexData::removeBlockEntity(int localX, int localY, int localZ) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) return false;
    
    // 记录碎片
    fragmented_bytes_ += entries_[idx].nbt_size;
    
    // 移除条目（交换删除）
    if (idx < header_.entry_count - 1) {
        entries_[idx] = entries_[header_.entry_count - 1];
    }
    entries_.pop_back();
    header_.entry_count--;
    
    return true;
}

bool SectionComplexData::hasBlockEntity(int localX, int localY, int localZ) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return findEntry(localX, localY, localZ) >= 0;
}

void* SectionComplexData::allocateScratchpad(uint32_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (size > DEFAULT_SCRATCHPAD_SIZE) {
        scratchpad_.resize(size);
    } else if (scratchpad_.size() < DEFAULT_SCRATCHPAD_SIZE) {
        scratchpad_.resize(DEFAULT_SCRATCHPAD_SIZE);
    }
    
    scratchpad_used_ = size;
    return scratchpad_.data();
}

bool SectionComplexData::commitScratchpad(int localX, int localY, int localZ, 
                                           uint32_t actualSize) {
    // 不加锁，因为 setBlockEntity 会加锁
    if (actualSize > scratchpad_.size()) return false;
    
    bool result = setBlockEntity(localX, localY, localZ, 
                                  scratchpad_.data(), actualSize);
    scratchpad_used_ = 0;
    return result;
}

void SectionComplexData::discardScratchpad() {
    std::lock_guard<std::mutex> lock(mutex_);
    scratchpad_used_ = 0;
}

size_t SectionComplexData::getMemoryUsage() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sizeof(SectionComplexData) + 
           entries_.capacity() * sizeof(BlockEntityEntry) +
           data_.capacity() +
           scratchpad_.capacity();
}

void SectionComplexData::compact() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (fragmented_bytes_ == 0 || header_.entry_count == 0) return;
    
    // 创建新的紧凑数据区
    std::vector<uint8_t> newData;
    newData.reserve(header_.data_size - fragmented_bytes_);
    
    for (auto& entry : entries_) {
        uint32_t newOffset = static_cast<uint32_t>(newData.size());
        newData.insert(newData.end(),
                      data_.begin() + entry.nbt_offset,
                      data_.begin() + entry.nbt_offset + entry.nbt_size);
        entry.nbt_offset = newOffset;
    }
    
    data_ = std::move(newData);
    header_.data_size = static_cast<uint32_t>(data_.size());
    fragmented_bytes_ = 0;
}

void SectionComplexData::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    entries_.clear();
    data_.clear();
    scratchpad_.clear();
    header_.entry_count = 0;
    header_.data_size = 0;
    scratchpad_used_ = 0;
    fragmented_bytes_ = 0;
}

size_t SectionComplexData::getSerializedSize() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sizeof(SectionComplexDataHeader) +
           header_.entry_count * sizeof(BlockEntityEntry) +
           header_.data_size;
}

size_t SectionComplexData::serialize(void* buffer, size_t bufferSize) const {
    std::lock_guard<std::mutex> lock(mutex_);
    
    size_t needed = getSerializedSize();
    if (bufferSize < needed) return 0;
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    
    // 写入 header
    std::memcpy(ptr, &header_, sizeof(header_));
    ptr += sizeof(header_);
    
    // 写入 entries
    if (header_.entry_count > 0) {
        std::memcpy(ptr, entries_.data(), 
                   header_.entry_count * sizeof(BlockEntityEntry));
        ptr += header_.entry_count * sizeof(BlockEntityEntry);
    }
    
    // 写入 data
    if (header_.data_size > 0) {
        std::memcpy(ptr, data_.data(), header_.data_size);
    }
    
    return needed;
}

bool SectionComplexData::deserialize(const void* buffer, size_t bufferSize) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (bufferSize < sizeof(SectionComplexDataHeader)) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(buffer);
    
    // 读取 header
    std::memcpy(&header_, ptr, sizeof(header_));
    ptr += sizeof(header_);
    
    size_t entriesSize = header_.entry_count * sizeof(BlockEntityEntry);
    if (bufferSize < sizeof(header_) + entriesSize + header_.data_size) {
        return false;
    }
    
    // 读取 entries
    entries_.resize(header_.entry_count);
    if (header_.entry_count > 0) {
        std::memcpy(entries_.data(), ptr, entriesSize);
        ptr += entriesSize;
    }
    
    // 读取 data
    data_.resize(header_.data_size);
    if (header_.data_size > 0) {
        std::memcpy(data_.data(), ptr, header_.data_size);
    }
    
    fragmented_bytes_ = 0;
    return true;
}

// ============================================================================
// SectionComplexDataPool 实现（分片锁优化版）
// ============================================================================

SectionComplexDataPool& SectionComplexDataPool::instance() {
    static SectionComplexDataPool inst;
    return inst;
}

SectionComplexDataPool::SectionComplexDataPool() {
    // 每个分片预分配一些容量
    for (auto& shard : shards_) {
        shard.entries.reserve(16);
    }
}

SectionComplexDataPool::~SectionComplexDataPool() {
    clear();
}

uint32_t SectionComplexDataPool::allocate() {
    // 轮询选择一个分片（基于原子计数器实现负载均衡）
    uint32_t shardIdx = next_id_.fetch_add(1, std::memory_order_relaxed) & SHARD_MASK;
    Shard& shard = shards_[shardIdx];
    
    std::unique_lock<std::shared_mutex> lock(shard.mutex);
    
    size_t localIdx;
    if (!shard.free_list.empty()) {
        // 复用已释放的槽位
        localIdx = shard.free_list.back();
        shard.free_list.pop_back();
        shard.entries[localIdx] = std::make_unique<SectionComplexData>();
    } else {
        // 分配新槽位
        localIdx = shard.entries.size();
        shard.entries.push_back(std::make_unique<SectionComplexData>());
    }
    
    return makeId(shardIdx, localIdx);
}

void SectionComplexDataPool::release(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    
    std::unique_lock<std::shared_mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size() || !shard.entries[localIdx]) return;
    
    shard.entries[localIdx]->clear();
    shard.entries[localIdx].reset();
    shard.free_list.push_back(static_cast<uint32_t>(localIdx));
}

SectionComplexData* SectionComplexDataPool::get(uint32_t id) {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    Shard& shard = shards_[shardIdx];
    
    // 读锁：允许并发读取
    std::shared_lock<std::shared_mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return nullptr;
    return shard.entries[localIdx].get();
}

const SectionComplexData* SectionComplexDataPool::get(uint32_t id) const {
    size_t shardIdx = getShardIndex(id);
    size_t localIdx = getLocalIndex(id);
    
    const Shard& shard = shards_[shardIdx];
    
    // 读锁：允许并发读取
    std::shared_lock<std::shared_mutex> lock(shard.mutex);
    
    if (localIdx >= shard.entries.size()) return nullptr;
    return shard.entries[localIdx].get();
}

size_t SectionComplexDataPool::getUsedCount() const {
    size_t total = 0;
    for (const auto& shard : shards_) {
        std::shared_lock<std::shared_mutex> lock(shard.mutex);
        total += shard.entries.size() - shard.free_list.size();
    }
    return total;
}

void SectionComplexDataPool::clear() {
    for (auto& shard : shards_) {
        std::unique_lock<std::shared_mutex> lock(shard.mutex);
        shard.entries.clear();
        shard.free_list.clear();
    }
}

} // namespace crust
