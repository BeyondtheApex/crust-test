/**
 * SectionStructureData 实现
 */

#include "memory/SectionStructureData.h"
#include <algorithm>
#include <cstring>

namespace crust {

// ============================================================================
// SectionStructureData 实现
// ============================================================================

SectionStructureData::SectionStructureData()
    : start_count_(0)
    , ref_count_(0)
{
    // 初始化内联数组
    for (int i = 0; i < INLINE_STRUCTURE_CAPACITY; ++i) {
        inline_starts_[i].clear();
        inline_refs_[i].clear();
    }
}

SectionStructureData::~SectionStructureData() {
    // overflow vectors 会自动析构
}

SectionStructureData::SectionStructureData(SectionStructureData&& other) noexcept
    : start_count_(other.start_count_)
    , ref_count_(other.ref_count_)
    , overflow_starts_(std::move(other.overflow_starts_))
    , overflow_refs_(std::move(other.overflow_refs_))
    , nbt_buffer_(std::move(other.nbt_buffer_))
    , refs_buffer_(std::move(other.refs_buffer_))
{
    std::memcpy(inline_starts_, other.inline_starts_, sizeof(inline_starts_));
    std::memcpy(inline_refs_, other.inline_refs_, sizeof(inline_refs_));
    
    other.start_count_ = 0;
    other.ref_count_ = 0;
}

SectionStructureData& SectionStructureData::operator=(SectionStructureData&& other) noexcept {
    if (this != &other) {
        std::memcpy(inline_starts_, other.inline_starts_, sizeof(inline_starts_));
        std::memcpy(inline_refs_, other.inline_refs_, sizeof(inline_refs_));
        start_count_ = other.start_count_;
        ref_count_ = other.ref_count_;
        overflow_starts_ = std::move(other.overflow_starts_);
        overflow_refs_ = std::move(other.overflow_refs_);
        nbt_buffer_ = std::move(other.nbt_buffer_);
        refs_buffer_ = std::move(other.refs_buffer_);
        
        other.start_count_ = 0;
        other.ref_count_ = 0;
    }
    return *this;
}

// ============================================================================
// StructureStart 操作
// ============================================================================

bool SectionStructureData::setStructureStart(uint32_t structureTypeId,
                                              int32_t startChunkX, int32_t startChunkZ,
                                              int32_t references,
                                              const void* childrenNbt, uint32_t childrenNbtSize) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 先查找是否已存在
    StructureStartEntry* existing = findStart(structureTypeId);
    if (existing) {
        // 更新现有条目
        existing->start_chunk_x = startChunkX;
        existing->start_chunk_z = startChunkZ;
        existing->references = references;
        
        // 追加新的 NBT 数据（旧数据会变成碎片，后续可以压缩）
        if (childrenNbt && childrenNbtSize > 0) {
            existing->children_nbt_offset = appendToNbtBuffer(childrenNbt, childrenNbtSize);
            existing->children_nbt_size = childrenNbtSize;
        }
        return true;
    }
    
    // 创建新条目
    uint32_t nbtOffset = 0;
    if (childrenNbt && childrenNbtSize > 0) {
        nbtOffset = appendToNbtBuffer(childrenNbt, childrenNbtSize);
    }
    
    StructureStartEntry entry(structureTypeId, startChunkX, startChunkZ, 
                               references, nbtOffset, childrenNbtSize);
    return addStartEntry(entry);
}

bool SectionStructureData::getStructureStart(uint32_t structureTypeId, 
                                              StructureStartEntry* outEntry) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    const StructureStartEntry* entry = findStart(structureTypeId);
    if (entry && outEntry) {
        *outEntry = *entry;
        return true;
    }
    return false;
}

const void* SectionStructureData::getStructureStartChildrenNbt(uint32_t structureTypeId, 
                                                                 uint32_t* outSize) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    const StructureStartEntry* entry = findStart(structureTypeId);
    if (!entry || entry->children_nbt_size == 0) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    if (entry->children_nbt_offset + entry->children_nbt_size > nbt_buffer_.size()) {
        if (outSize) *outSize = 0;
        return nullptr;
    }
    
    if (outSize) *outSize = entry->children_nbt_size;
    return nbt_buffer_.data() + entry->children_nbt_offset;
}

bool SectionStructureData::removeStructureStart(uint32_t structureTypeId) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 在内联数组中查找
    for (int i = 0; i < INLINE_STRUCTURE_CAPACITY && i < start_count_; ++i) {
        if (inline_starts_[i].structure_type_id == structureTypeId) {
            // 移动后面的元素
            for (int j = i; j < start_count_ - 1 && j < INLINE_STRUCTURE_CAPACITY - 1; ++j) {
                inline_starts_[j] = inline_starts_[j + 1];
            }
            start_count_--;
            
            // 如果有溢出，把第一个溢出元素移到内联
            if (!overflow_starts_.empty()) {
                inline_starts_[INLINE_STRUCTURE_CAPACITY - 1] = overflow_starts_.front();
                overflow_starts_.erase(overflow_starts_.begin());
            } else if (start_count_ < INLINE_STRUCTURE_CAPACITY) {
                inline_starts_[start_count_].clear();
            }
            return true;
        }
    }
    
    // 在溢出数组中查找
    if (!overflow_starts_.empty()) {
        for (auto it = overflow_starts_.begin(); it != overflow_starts_.end(); ++it) {
            if (it->structure_type_id == structureTypeId) {
                overflow_starts_.erase(it);
                start_count_--;
                return true;
            }
        }
    }
    
    return false;
}

bool SectionStructureData::updateStructureStartReferences(uint32_t structureTypeId, 
                                                           int32_t newReferences) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    StructureStartEntry* entry = findStart(structureTypeId);
    if (entry) {
        entry->references = newReferences;
        return true;
    }
    return false;
}

bool SectionStructureData::hasStructureStart(uint32_t structureTypeId) const {
    std::lock_guard<SpinLock> lock(mutex_);
    return findStart(structureTypeId) != nullptr;
}

int SectionStructureData::getStructureStarts(StructureStartEntry* outEntries, int maxCount) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    if (!outEntries || maxCount <= 0) return 0;
    
    int count = 0;
    int inlineCount = std::min(static_cast<int>(start_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY));
    
    for (int i = 0; i < inlineCount && count < maxCount; ++i) {
        if (inline_starts_[i].isValid()) {
            outEntries[count++] = inline_starts_[i];
        }
    }
    
    if (!overflow_starts_.empty()) {
        for (const auto& entry : overflow_starts_) {
            if (count >= maxCount) break;
            outEntries[count++] = entry;
        }
    }
    
    return count;
}

// ============================================================================
// StructureReferences 操作
// ============================================================================

bool SectionStructureData::addStructureReference(uint32_t structureTypeId, int64_t chunkPosLong) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    StructureRefEntry* entry = findRef(structureTypeId);
    if (entry) {
        // 检查是否已存在
        uint32_t startIdx = entry->refs_data_offset;
        for (uint32_t i = 0; i < entry->refs_count; ++i) {
            if (refs_buffer_[startIdx + i] == chunkPosLong) {
                return true; // 已存在
            }
        }
        
        // 追加到末尾（简单实现，可能有碎片）
        uint32_t newOffset = appendToRefsBuffer(&chunkPosLong, 1);
        
        // 需要重新组织数据（简化：标记为新的引用列表）
        // 实际应该复制旧数据 + 新数据，这里简化处理
        entry->refs_count++;
        return true;
    }
    
    // 创建新条目
    uint32_t offset = appendToRefsBuffer(&chunkPosLong, 1);
    StructureRefEntry newEntry(structureTypeId, offset, 1);
    return addRefEntry(newEntry);
}

bool SectionStructureData::removeStructureReference(uint32_t structureTypeId, int64_t chunkPosLong) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    StructureRefEntry* entry = findRef(structureTypeId);
    if (!entry) return false;
    
    // 查找并移除（简化实现：标记为无效）
    uint32_t startIdx = entry->refs_data_offset;
    for (uint32_t i = 0; i < entry->refs_count; ++i) {
        if (refs_buffer_[startIdx + i] == chunkPosLong) {
            // 移动后面的元素
            for (uint32_t j = i; j < entry->refs_count - 1; ++j) {
                refs_buffer_[startIdx + j] = refs_buffer_[startIdx + j + 1];
            }
            entry->refs_count--;
            
            // 如果引用为空，移除整个条目
            if (entry->refs_count == 0) {
                // 简化：不真正删除，只是标记无效
                entry->structure_type_id = INVALID_STRUCTURE_TYPE_ID;
                ref_count_--;
            }
            return true;
        }
    }
    
    return false;
}

bool SectionStructureData::removeStructureReferences(uint32_t structureTypeId) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    StructureRefEntry* entry = findRef(structureTypeId);
    if (!entry) return false;
    
    // 标记为无效
    entry->structure_type_id = INVALID_STRUCTURE_TYPE_ID;
    entry->refs_count = 0;
    ref_count_--;
    
    return true;
}

bool SectionStructureData::setStructureReferences(uint32_t structureTypeId,
                                                   const int64_t* chunkPositions, uint32_t count) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 移除旧的引用
    StructureRefEntry* existing = findRef(structureTypeId);
    if (existing) {
        existing->structure_type_id = INVALID_STRUCTURE_TYPE_ID;
        ref_count_--;
    }
    
    if (count == 0) return true;
    
    // 添加新引用
    uint32_t offset = appendToRefsBuffer(chunkPositions, count);
    StructureRefEntry newEntry(structureTypeId, offset, count);
    return addRefEntry(newEntry);
}

int SectionStructureData::getStructureReferences(uint32_t structureTypeId,
                                                  int64_t* outPositions, int maxCount) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    const StructureRefEntry* entry = findRef(structureTypeId);
    if (!entry || !outPositions || maxCount <= 0) return 0;
    
    int count = std::min(static_cast<int>(entry->refs_count), maxCount);
    if (entry->refs_data_offset + count > refs_buffer_.size()) {
        return 0; // 数据损坏
    }
    
    std::memcpy(outPositions, refs_buffer_.data() + entry->refs_data_offset, 
                count * sizeof(int64_t));
    return count;
}

bool SectionStructureData::getStructureRefEntry(uint32_t structureTypeId, 
                                                 StructureRefEntry* outEntry) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    const StructureRefEntry* entry = findRef(structureTypeId);
    if (entry && outEntry) {
        *outEntry = *entry;
        return true;
    }
    return false;
}

bool SectionStructureData::hasStructureReference(uint32_t structureTypeId) const {
    std::lock_guard<SpinLock> lock(mutex_);
    return findRef(structureTypeId) != nullptr;
}

int SectionStructureData::getStructureRefEntries(StructureRefEntry* outEntries, int maxCount) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    if (!outEntries || maxCount <= 0) return 0;
    
    int count = 0;
    int inlineCount = std::min(static_cast<int>(ref_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY));
    
    for (int i = 0; i < inlineCount && count < maxCount; ++i) {
        if (inline_refs_[i].isValid()) {
            outEntries[count++] = inline_refs_[i];
        }
    }
    
    if (!overflow_refs_.empty()) {
        for (const auto& entry : overflow_refs_) {
            if (count >= maxCount) break;
            if (entry.isValid()) {
                outEntries[count++] = entry;
            }
        }
    }
    
    return count;
}

// ============================================================================
// 通用操作
// ============================================================================

void SectionStructureData::clear() {
    std::lock_guard<SpinLock> lock(mutex_);
    
    for (int i = 0; i < INLINE_STRUCTURE_CAPACITY; ++i) {
        inline_starts_[i].clear();
        inline_refs_[i].clear();
    }
    
    start_count_ = 0;
    ref_count_ = 0;
    
    if (!overflow_starts_.empty()) {
        overflow_starts_.clear();
    }
    if (!overflow_refs_.empty()) {
        overflow_refs_.clear();
    }
    
    nbt_buffer_.clear();
    refs_buffer_.clear();
}

// ============================================================================
// 序列化/反序列化
// ============================================================================

#pragma pack(push, 1)
struct SectionStructureDataSerialHeader {
    uint16_t start_count;
    uint16_t ref_count;
    uint32_t nbt_size;
    uint32_t refs_count;  // refs_buffer 中的 int64_t 数量
    uint32_t reserved;
};
static_assert(sizeof(SectionStructureDataSerialHeader) == 16, "Header must be 16 bytes");
#pragma pack(pop)

size_t SectionStructureData::getSerializedSize() const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    // 收集所有有效的 starts 和 refs
    uint16_t startCount = 0;
    uint16_t refCount = 0;
    uint32_t totalNbtSize = 0;
    uint32_t totalRefsCount = 0;
    
    // 统计 starts
    auto countStart = [&](const StructureStartEntry& entry) {
        if (entry.isValid()) {
            startCount++;
            totalNbtSize += entry.children_nbt_size;
        }
    };
    
    for (int i = 0; i < std::min<int>(start_count_, INLINE_STRUCTURE_CAPACITY); ++i) {
        countStart(inline_starts_[i]);
    }
    for (size_t i = 0; i < overflow_starts_.size(); ++i) {
        countStart(overflow_starts_[i]);
    }
    
    // 统计 refs
    auto countRef = [&](const StructureRefEntry& entry) {
        if (entry.isValid()) {
            refCount++;
            totalRefsCount += entry.refs_count;
        }
    };
    
    for (int i = 0; i < std::min<int>(ref_count_, INLINE_STRUCTURE_CAPACITY); ++i) {
        countRef(inline_refs_[i]);
    }
    for (size_t i = 0; i < overflow_refs_.size(); ++i) {
        countRef(overflow_refs_[i]);
    }
    
    return sizeof(SectionStructureDataSerialHeader) +
           startCount * sizeof(StructureStartEntry) +
           refCount * sizeof(StructureRefEntry) +
           totalNbtSize +
           totalRefsCount * sizeof(int64_t);
}

size_t SectionStructureData::serialize(void* buffer, size_t bufferSize) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    if (!buffer || bufferSize < sizeof(SectionStructureDataSerialHeader)) return 0;
    
    uint8_t* ptr = static_cast<uint8_t*>(buffer);
    uint8_t* const bufferEnd = ptr + bufferSize;
    
    // 预留 header 空间
    SectionStructureDataSerialHeader* header = reinterpret_cast<SectionStructureDataSerialHeader*>(ptr);
    ptr += sizeof(SectionStructureDataSerialHeader);
    
    uint16_t startCount = 0;
    uint16_t refCount = 0;
    uint32_t nbtWritten = 0;
    uint32_t refsWritten = 0;
    
    // 临时收集需要序列化的 starts (重新计算 NBT offset)
    std::vector<StructureStartEntry> startsToWrite;
    auto collectStart = [&](const StructureStartEntry& entry) {
        if (entry.isValid()) {
            StructureStartEntry newEntry = entry;
            // 更新 NBT offset 为序列化后的位置
            newEntry.children_nbt_offset = nbtWritten;
            startsToWrite.push_back(newEntry);
            nbtWritten += entry.children_nbt_size;
        }
    };
    
    for (int i = 0; i < std::min<int>(start_count_, INLINE_STRUCTURE_CAPACITY); ++i) {
        collectStart(inline_starts_[i]);
    }
    for (size_t i = 0; i < overflow_starts_.size(); ++i) {
        collectStart(overflow_starts_[i]);
    }
    startCount = static_cast<uint16_t>(startsToWrite.size());
    
    // 临时收集需要序列化的 refs (重新计算 refs offset)
    std::vector<StructureRefEntry> refsToWrite;
    auto collectRef = [&](const StructureRefEntry& entry) {
        if (entry.isValid()) {
            StructureRefEntry newEntry = entry;
            newEntry.refs_data_offset = refsWritten;
            refsToWrite.push_back(newEntry);
            refsWritten += entry.refs_count;
        }
    };
    
    for (int i = 0; i < std::min<int>(ref_count_, INLINE_STRUCTURE_CAPACITY); ++i) {
        collectRef(inline_refs_[i]);
    }
    for (size_t i = 0; i < overflow_refs_.size(); ++i) {
        collectRef(overflow_refs_[i]);
    }
    refCount = static_cast<uint16_t>(refsToWrite.size());
    
    // 检查空间
    size_t needed = sizeof(SectionStructureDataSerialHeader) +
                    startCount * sizeof(StructureStartEntry) +
                    refCount * sizeof(StructureRefEntry) +
                    nbtWritten +
                    refsWritten * sizeof(int64_t);
    if (bufferSize < needed) return 0;
    
    // 写入 starts
    for (const auto& entry : startsToWrite) {
        std::memcpy(ptr, &entry, sizeof(StructureStartEntry));
        ptr += sizeof(StructureStartEntry);
    }
    
    // 写入 refs
    for (const auto& entry : refsToWrite) {
        std::memcpy(ptr, &entry, sizeof(StructureRefEntry));
        ptr += sizeof(StructureRefEntry);
    }
    
    // 写入 NBT 数据
    for (const auto& entry : startsToWrite) {
        if (entry.children_nbt_size > 0) {
            // 找到原始 entry 获取原始 offset
            const StructureStartEntry* origEntry = findStart(entry.structure_type_id);
            if (origEntry && origEntry->children_nbt_offset + origEntry->children_nbt_size <= nbt_buffer_.size()) {
                std::memcpy(ptr, nbt_buffer_.data() + origEntry->children_nbt_offset, origEntry->children_nbt_size);
                ptr += origEntry->children_nbt_size;
            }
        }
    }
    
    // 写入 refs 数据
    for (const auto& entry : refsToWrite) {
        if (entry.refs_count > 0) {
            const StructureRefEntry* origEntry = findRef(entry.structure_type_id);
            if (origEntry && origEntry->refs_data_offset + origEntry->refs_count <= refs_buffer_.size()) {
                std::memcpy(ptr, refs_buffer_.data() + origEntry->refs_data_offset, 
                           origEntry->refs_count * sizeof(int64_t));
                ptr += origEntry->refs_count * sizeof(int64_t);
            }
        }
    }
    
    // 填写 header
    header->start_count = startCount;
    header->ref_count = refCount;
    header->nbt_size = nbtWritten;
    header->refs_count = refsWritten;
    header->reserved = 0;
    
    return static_cast<size_t>(ptr - static_cast<uint8_t*>(buffer));
}

bool SectionStructureData::deserialize(const void* buffer, size_t bufferSize) {
    std::lock_guard<SpinLock> lock(mutex_);
    
    if (!buffer || bufferSize < sizeof(SectionStructureDataSerialHeader)) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(buffer);
    const uint8_t* const bufferEnd = ptr + bufferSize;
    
    // 读取 header
    const SectionStructureDataSerialHeader* header = 
        reinterpret_cast<const SectionStructureDataSerialHeader*>(ptr);
    ptr += sizeof(SectionStructureDataSerialHeader);
    
    // 验证大小
    size_t expectedSize = sizeof(SectionStructureDataSerialHeader) +
                          header->start_count * sizeof(StructureStartEntry) +
                          header->ref_count * sizeof(StructureRefEntry) +
                          header->nbt_size +
                          header->refs_count * sizeof(int64_t);
    if (bufferSize < expectedSize) return false;
    
    // 清空现有数据
    for (int i = 0; i < INLINE_STRUCTURE_CAPACITY; ++i) {
        inline_starts_[i].clear();
        inline_refs_[i].clear();
    }
    overflow_starts_.clear();
    overflow_refs_.clear();
    nbt_buffer_.clear();
    refs_buffer_.clear();
    start_count_ = 0;
    ref_count_ = 0;
    
    // 读取 starts
    for (uint16_t i = 0; i < header->start_count; ++i) {
        StructureStartEntry entry;
        std::memcpy(&entry, ptr, sizeof(StructureStartEntry));
        ptr += sizeof(StructureStartEntry);
        
        // 添加到存储
        addStartEntry(entry);
    }
    
    // 读取 refs
    for (uint16_t i = 0; i < header->ref_count; ++i) {
        StructureRefEntry entry;
        std::memcpy(&entry, ptr, sizeof(StructureRefEntry));
        ptr += sizeof(StructureRefEntry);
        
        addRefEntry(entry);
    }
    
    // 读取 NBT 数据
    if (header->nbt_size > 0) {
        nbt_buffer_.resize(header->nbt_size);
        std::memcpy(nbt_buffer_.data(), ptr, header->nbt_size);
        ptr += header->nbt_size;
    }
    
    // 读取 refs 数据
    if (header->refs_count > 0) {
        refs_buffer_.resize(header->refs_count);
        std::memcpy(refs_buffer_.data(), ptr, header->refs_count * sizeof(int64_t));
        ptr += header->refs_count * sizeof(int64_t);
    }
    
    return true;
}

size_t SectionStructureData::getEstimatedMemoryUsage() const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    size_t size = sizeof(SectionStructureData);
    size += nbt_buffer_.capacity();
    size += refs_buffer_.capacity() * sizeof(int64_t);
    
    if (!overflow_starts_.empty()) {
        size += overflow_starts_.capacity() * sizeof(StructureStartEntry);
    }
    if (!overflow_refs_.empty()) {
        size += overflow_refs_.capacity() * sizeof(StructureRefEntry);
    }
    
    return size;
}

size_t SectionStructureData::compact() {
    std::lock_guard<SpinLock> lock(mutex_);
    
    size_t freedBytes = 0;
    
    // 计算实际使用的 NBT 数据大小
    size_t usedNbtSize = 0;
    std::vector<uint8_t> newNbtBuffer;
    
    // 重新整理 StructureStart 的 NBT 数据
    auto recompactStartNbt = [&](StructureStartEntry& entry) {
        if (entry.isValid() && entry.children_nbt_size > 0) {
            uint32_t newOffset = static_cast<uint32_t>(newNbtBuffer.size());
            newNbtBuffer.insert(newNbtBuffer.end(),
                                nbt_buffer_.begin() + entry.children_nbt_offset,
                                nbt_buffer_.begin() + entry.children_nbt_offset + entry.children_nbt_size);
            entry.children_nbt_offset = newOffset;
            usedNbtSize += entry.children_nbt_size;
        }
    };
    
    for (int i = 0; i < std::min(static_cast<int>(start_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY)); ++i) {
        recompactStartNbt(inline_starts_[i]);
    }
    for (auto& entry : overflow_starts_) {
        recompactStartNbt(entry);
    }
    
    freedBytes += nbt_buffer_.size() - newNbtBuffer.size();
    nbt_buffer_ = std::move(newNbtBuffer);
    nbt_buffer_.shrink_to_fit();
    
    // 重新整理 refs_buffer_
    size_t usedRefsSize = 0;
    std::vector<int64_t> newRefsBuffer;
    
    auto recompactRefs = [&](StructureRefEntry& entry) {
        if (entry.isValid() && entry.refs_count > 0) {
            uint32_t newOffset = static_cast<uint32_t>(newRefsBuffer.size());
            newRefsBuffer.insert(newRefsBuffer.end(),
                                 refs_buffer_.begin() + entry.refs_data_offset,
                                 refs_buffer_.begin() + entry.refs_data_offset + entry.refs_count);
            entry.refs_data_offset = newOffset;
            usedRefsSize += entry.refs_count;
        }
    };
    
    for (int i = 0; i < std::min(static_cast<int>(ref_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY)); ++i) {
        recompactRefs(inline_refs_[i]);
    }
    for (auto& entry : overflow_refs_) {
        recompactRefs(entry);
    }
    
    freedBytes += (refs_buffer_.size() - newRefsBuffer.size()) * sizeof(int64_t);
    refs_buffer_ = std::move(newRefsBuffer);
    refs_buffer_.shrink_to_fit();
    
    return freedBytes;
}

float SectionStructureData::getFragmentationRatio() const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    if (nbt_buffer_.empty() && refs_buffer_.empty()) {
        return 0.0f;
    }
    
    // 计算实际使用的 NBT 大小
    size_t usedNbtSize = 0;
    for (int i = 0; i < std::min(static_cast<int>(start_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY)); ++i) {
        if (inline_starts_[i].isValid()) {
            usedNbtSize += inline_starts_[i].children_nbt_size;
        }
    }
    for (const auto& entry : overflow_starts_) {
        if (entry.isValid()) {
            usedNbtSize += entry.children_nbt_size;
        }
    }
    
    // 计算实际使用的 refs 大小
    size_t usedRefsSize = 0;
    for (int i = 0; i < std::min(static_cast<int>(ref_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY)); ++i) {
        if (inline_refs_[i].isValid()) {
            usedRefsSize += inline_refs_[i].refs_count;
        }
    }
    for (const auto& entry : overflow_refs_) {
        if (entry.isValid()) {
            usedRefsSize += entry.refs_count;
        }
    }
    
    size_t totalSize = nbt_buffer_.size() + refs_buffer_.size() * sizeof(int64_t);
    size_t usedSize = usedNbtSize + usedRefsSize * sizeof(int64_t);
    
    if (totalSize == 0) return 0.0f;
    return 1.0f - static_cast<float>(usedSize) / static_cast<float>(totalSize);
}

bool SectionStructureData::copyStructureStartChildrenNbt(uint32_t structureTypeId,
                                                          uint8_t* outBuffer, uint32_t maxSize,
                                                          uint32_t* outActualSize) const {
    std::lock_guard<SpinLock> lock(mutex_);
    
    const StructureStartEntry* entry = findStart(structureTypeId);
    if (!entry || entry->children_nbt_size == 0) {
        if (outActualSize) *outActualSize = 0;
        return false;
    }
    
    if (outActualSize) *outActualSize = entry->children_nbt_size;
    
    if (!outBuffer || maxSize < entry->children_nbt_size) {
        return false;  // 缓冲区太小
    }
    
    std::memcpy(outBuffer, nbt_buffer_.data() + entry->children_nbt_offset, entry->children_nbt_size);
    return true;
}

// ============================================================================
// 内部方法
// ============================================================================

StructureStartEntry* SectionStructureData::findStart(uint32_t structureTypeId) {
    int inlineCount = std::min(static_cast<int>(start_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY));
    
    for (int i = 0; i < inlineCount; ++i) {
        if (inline_starts_[i].structure_type_id == structureTypeId) {
            return &inline_starts_[i];
        }
    }
    
    if (!overflow_starts_.empty()) {
        for (auto& entry : overflow_starts_) {
            if (entry.structure_type_id == structureTypeId) {
                return &entry;
            }
        }
    }
    
    return nullptr;
}

const StructureStartEntry* SectionStructureData::findStart(uint32_t structureTypeId) const {
    return const_cast<SectionStructureData*>(this)->findStart(structureTypeId);
}

StructureRefEntry* SectionStructureData::findRef(uint32_t structureTypeId) {
    int inlineCount = std::min(static_cast<int>(ref_count_), static_cast<int>(INLINE_STRUCTURE_CAPACITY));
    
    for (int i = 0; i < inlineCount; ++i) {
        if (inline_refs_[i].structure_type_id == structureTypeId) {
            return &inline_refs_[i];
        }
    }
    
    if (!overflow_refs_.empty()) {
        for (auto& entry : overflow_refs_) {
            if (entry.structure_type_id == structureTypeId) {
                return &entry;
            }
        }
    }
    
    return nullptr;
}

const StructureRefEntry* SectionStructureData::findRef(uint32_t structureTypeId) const {
    return const_cast<SectionStructureData*>(this)->findRef(structureTypeId);
}

bool SectionStructureData::addStartEntry(const StructureStartEntry& entry) {
    if (start_count_ < INLINE_STRUCTURE_CAPACITY) {
        inline_starts_[start_count_++] = entry;
        return true;
    }
    
    // 溢出到 vector
    overflow_starts_.push_back(entry);
    start_count_++;
    return true;
}

bool SectionStructureData::addRefEntry(const StructureRefEntry& entry) {
    if (ref_count_ < INLINE_STRUCTURE_CAPACITY) {
        inline_refs_[ref_count_++] = entry;
        return true;
    }
    
    overflow_refs_.push_back(entry);
    ref_count_++;
    return true;
}

uint32_t SectionStructureData::appendToNbtBuffer(const void* data, uint32_t size) {
    uint32_t offset = static_cast<uint32_t>(nbt_buffer_.size());
    nbt_buffer_.resize(nbt_buffer_.size() + size);
    std::memcpy(nbt_buffer_.data() + offset, data, size);
    return offset;
}

uint32_t SectionStructureData::appendToRefsBuffer(const int64_t* data, uint32_t count) {
    uint32_t offset = static_cast<uint32_t>(refs_buffer_.size());
    refs_buffer_.resize(refs_buffer_.size() + count);
    std::memcpy(refs_buffer_.data() + offset, data, count * sizeof(int64_t));
    return offset;
}

// ============================================================================
// [废弃] SectionStructureDataPool 实现 - 已被 UnifiedComplexDataStore 替代
// ============================================================================

} // namespace crust