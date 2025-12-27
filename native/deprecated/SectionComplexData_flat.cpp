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
    , fragmented_bytes_(other.fragmented_bytes_) {
    other.header_ = SectionComplexDataHeader{};
    other.fragmented_bytes_ = 0;
}

SectionComplexData& SectionComplexData::operator=(SectionComplexData&& other) noexcept {
    if (this != &other) {
        header_ = other.header_;
        entries_ = std::move(other.entries_);
        data_ = std::move(other.data_);
        fragmented_bytes_ = other.fragmented_bytes_;
        
        other.header_ = SectionComplexDataHeader{};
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
    std::lock_guard<SpinLock> lock(mutex_);
    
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
    std::lock_guard<SpinLock> lock(mutex_);
    
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    const auto& entry = entries_[idx];
    if (outSize) *outSize = entry.nbt_size;
    return data_.data() + entry.nbt_offset;
}

bool SectionComplexData::copyBlockEntityNbt(int localX, int localY, int localZ,
                                             uint8_t* outBuffer, uint32_t maxSize,
                                             uint32_t* outActualSize) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) {
        if (outActualSize) *outActualSize = 0;
        return false;
    }
    
    const auto& entry = entries_[idx];
    if (outActualSize) *outActualSize = entry.nbt_size;
    
    if (!outBuffer || maxSize < entry.nbt_size) {
        return false;  // 缓冲区太小
    }
    
    std::memcpy(outBuffer, data_.data() + entry.nbt_offset, entry.nbt_size);
    return true;
}

bool SectionComplexData::removeBlockEntity(int localX, int localY, int localZ) {
    std::lock_guard<SpinLock> lock(mutex_);
    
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
    std::lock_guard<SpinLock> lock(mutex_);
    return findEntry(localX, localY, localZ) >= 0;
}

const BlockEntityEntry* SectionComplexData::getEntry(int localX, int localY, int localZ) const {
    std::lock_guard<SpinLock> lock(mutex_);
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) return nullptr;
    return &entries_[idx];
}

BlockEntityEntry* SectionComplexData::getEntryMutable(int localX, int localY, int localZ) {
    std::lock_guard<SpinLock> lock(mutex_);
    int idx = findEntry(localX, localY, localZ);
    if (idx < 0) return nullptr;
    return &entries_[idx];
}

// ============================================================================
// Thread-Local Scratchpad 实现
// ============================================================================

namespace {
    // Thread-local scratchpad 存储
    thread_local std::vector<uint8_t> t_scratchpad;
    thread_local uint32_t t_scratchpad_used = 0;
}

void* SectionComplexData::allocateScratchpad(uint32_t size) {
    if (size > DEFAULT_SCRATCHPAD_SIZE) {
        t_scratchpad.resize(size);
    } else if (t_scratchpad.size() < DEFAULT_SCRATCHPAD_SIZE) {
        t_scratchpad.resize(DEFAULT_SCRATCHPAD_SIZE);
    }
    
    t_scratchpad_used = size;
    return t_scratchpad.data();
}

void* SectionComplexData::getScratchpadPtr() {
    return t_scratchpad.data();
}

uint32_t SectionComplexData::getScratchpadUsed() {
    return t_scratchpad_used;
}

bool SectionComplexData::commitScratchpad(int localX, int localY, int localZ, 
                                           uint32_t actualSize) {
    if (actualSize > t_scratchpad.size()) return false;
    
    bool result = setBlockEntity(localX, localY, localZ, 
                                  t_scratchpad.data(), actualSize);
    t_scratchpad_used = 0;
    return result;
}

void SectionComplexData::discardScratchpad() {
    t_scratchpad_used = 0;
}

size_t SectionComplexData::getMemoryUsage() const {
    std::lock_guard<SpinLock> lock(mutex_);
    return sizeof(SectionComplexData) + 
           entries_.capacity() * sizeof(BlockEntityEntry) +
           data_.capacity();
}

void SectionComplexData::compact() {
    std::lock_guard<SpinLock> lock(mutex_);
    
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
    std::lock_guard<SpinLock> lock(mutex_);
    
    entries_.clear();
    data_.clear();
    header_.entry_count = 0;
    header_.data_size = 0;
    fragmented_bytes_ = 0;
}

size_t SectionComplexData::getSerializedSize() const {
    std::lock_guard<SpinLock> lock(mutex_);
    return sizeof(SectionComplexDataHeader) +
           header_.entry_count * sizeof(BlockEntityEntry) +
           header_.data_size;
}

size_t SectionComplexData::serialize(void* buffer, size_t bufferSize) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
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
    std::lock_guard<SpinLock> lock(mutex_);
    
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

void SectionComplexData::remapContainerIds(const std::unordered_map<uint32_t, uint32_t>& idMapping) {
    if (idMapping.empty()) return;
    
    std::lock_guard<SpinLock> lock(mutex_);
    
    for (auto& entry : entries_) {
        if (entry.hasContainer()) {
            auto it = idMapping.find(entry.container_page_id);
            if (it != idMapping.end()) {
                entry.container_page_id = it->second;
            }
        }
    }
}

// ============================================================================
// [废弃] SectionComplexDataPool 实现 - 已被 UnifiedComplexDataStore 替代
// ============================================================================

} // namespace crust
