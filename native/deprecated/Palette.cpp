/**
 * Palette 实现
 */

#include "section/Palette.h"
#include <algorithm>
#include <cstring>

namespace crust {

// ============================================================================
// Palette
// ============================================================================

Palette::Palette() {
    // 预留空间
    palette_.reserve(16);
}

Palette::~Palette() = default;

int Palette::getOrAddIndex(uint16_t blockId) {
    auto it = idToIndex_.find(blockId);
    if (it != idToIndex_.end()) {
        return it->second;
    }
    
    int index = static_cast<int>(palette_.size());
    palette_.push_back(blockId);
    idToIndex_[blockId] = index;
    return index;
}

uint16_t Palette::getBlockId(int index) const {
    if (index < 0 || index >= static_cast<int>(palette_.size())) {
        return AIR_BLOCK_ID;
    }
    return palette_[index];
}

void Palette::clear() {
    palette_.clear();
    idToIndex_.clear();
}

bool Palette::contains(uint16_t blockId) const {
    return idToIndex_.find(blockId) != idToIndex_.end();
}

int Palette::getBitsPerEntry() const {
    return calculateBits(palette_.size());
}

int Palette::calculateBits(size_t paletteSize) {
    if (paletteSize <= 2) return 1;
    if (paletteSize <= 4) return 2;
    if (paletteSize <= 16) return 4;
    if (paletteSize <= 256) return 8;
    return 16; // 直接存储
}

void Palette::setData(const std::vector<uint16_t>& data) {
    palette_ = data;
    idToIndex_.clear();
    for (size_t i = 0; i < palette_.size(); ++i) {
        idToIndex_[palette_[i]] = static_cast<int>(i);
    }
}

// ============================================================================
// CompressedBlockStorage
// ============================================================================

CompressedBlockStorage::CompressedBlockStorage()
    : bitsPerEntry_(0)
{
}

CompressedBlockStorage::~CompressedBlockStorage() = default;

bool CompressedBlockStorage::compress(const uint16_t* blocks) {
    palette_.clear();
    
    // 构建调色板
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        palette_.getOrAddIndex(blocks[i]);
    }
    
    bitsPerEntry_ = palette_.getBitsPerEntry();
    
    if (bitsPerEntry_ >= 16) {
        // 不压缩，直接存储
        bitsPerEntry_ = 16;
        data_.resize((SECTION_VOLUME * 16 + 63) / 64);
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            setBits(i, blocks[i]);
        }
    } else {
        // 使用调色板压缩
        int totalBits = SECTION_VOLUME * bitsPerEntry_;
        data_.resize((totalBits + 63) / 64);
        std::memset(data_.data(), 0, data_.size() * sizeof(uint64_t));
        
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            int index = palette_.getOrAddIndex(blocks[i]);
            setBits(i, static_cast<uint16_t>(index));
        }
    }
    
    return true;
}

void CompressedBlockStorage::decompress(uint16_t* blocks) const {
    if (bitsPerEntry_ >= 16) {
        // 直接存储的情况
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            blocks[i] = getBits(i);
        }
    } else {
        // 使用调色板
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            int index = getBits(i);
            blocks[i] = palette_.getBlockId(index);
        }
    }
}

uint16_t CompressedBlockStorage::get(int index) const {
    if (index < 0 || index >= SECTION_VOLUME) {
        return AIR_BLOCK_ID;
    }
    
    uint16_t value = getBits(index);
    if (bitsPerEntry_ >= 16) {
        return value;
    }
    return palette_.getBlockId(value);
}

bool CompressedBlockStorage::set(int index, uint16_t blockId) {
    if (index < 0 || index >= SECTION_VOLUME) {
        return false;
    }
    
    if (bitsPerEntry_ >= 16) {
        // 直接存储
        setBits(index, blockId);
        return false;
    }
    
    // 检查是否需要扩展调色板
    if (!palette_.contains(blockId)) {
        int newIndex = const_cast<Palette&>(palette_).getOrAddIndex(blockId);
        int newBits = palette_.getBitsPerEntry();
        
        if (newBits > bitsPerEntry_) {
            // 需要重新分配
            reallocate(newBits);
        }
        
        setBits(index, static_cast<uint16_t>(newIndex));
        return newBits > bitsPerEntry_;
    }
    
    int paletteIndex = const_cast<Palette&>(palette_).getOrAddIndex(blockId);
    setBits(index, static_cast<uint16_t>(paletteIndex));
    return false;
}

size_t CompressedBlockStorage::getMemoryUsage() const {
    return data_.size() * sizeof(uint64_t) + 
           palette_.getData().size() * sizeof(uint16_t);
}

uint16_t CompressedBlockStorage::getBits(int index) const {
    if (data_.empty()) return 0;
    
    int64_t bitIndex = static_cast<int64_t>(index) * bitsPerEntry_;
    int64_t wordIndex = bitIndex / 64;
    int bitOffset = static_cast<int>(bitIndex % 64);
    
    if (wordIndex >= static_cast<int64_t>(data_.size())) return 0;
    
    uint64_t mask = (1ULL << bitsPerEntry_) - 1;
    uint64_t value = (data_[wordIndex] >> bitOffset) & mask;
    
    // 处理跨字边界的情况
    if (bitOffset + bitsPerEntry_ > 64 && wordIndex + 1 < static_cast<int64_t>(data_.size())) {
        int remainingBits = bitOffset + bitsPerEntry_ - 64;
        uint64_t highBits = data_[wordIndex + 1] & ((1ULL << remainingBits) - 1);
        value |= highBits << (bitsPerEntry_ - remainingBits);
    }
    
    return static_cast<uint16_t>(value);
}

void CompressedBlockStorage::setBits(int index, uint16_t value) {
    if (data_.empty()) return;
    
    int64_t bitIndex = static_cast<int64_t>(index) * bitsPerEntry_;
    int64_t wordIndex = bitIndex / 64;
    int bitOffset = static_cast<int>(bitIndex % 64);
    
    if (wordIndex >= static_cast<int64_t>(data_.size())) return;
    
    uint64_t mask = (1ULL << bitsPerEntry_) - 1;
    
    // 清除旧值
    data_[wordIndex] &= ~(mask << bitOffset);
    // 设置新值
    data_[wordIndex] |= (static_cast<uint64_t>(value) & mask) << bitOffset;
    
    // 处理跨字边界的情况
    if (bitOffset + bitsPerEntry_ > 64 && wordIndex + 1 < static_cast<int64_t>(data_.size())) {
        int remainingBits = bitOffset + bitsPerEntry_ - 64;
        uint64_t highMask = (1ULL << remainingBits) - 1;
        data_[wordIndex + 1] &= ~highMask;
        data_[wordIndex + 1] |= (value >> (bitsPerEntry_ - remainingBits)) & highMask;
    }
}

void CompressedBlockStorage::reallocate(int newBits) {
    // 先解压到临时缓冲区
    std::vector<uint16_t> temp(SECTION_VOLUME);
    decompress(temp.data());
    
    // 重新分配
    bitsPerEntry_ = newBits;
    int totalBits = SECTION_VOLUME * bitsPerEntry_;
    data_.resize((totalBits + 63) / 64);
    std::memset(data_.data(), 0, data_.size() * sizeof(uint64_t));
    
    // 重新压缩
    if (bitsPerEntry_ >= 16) {
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            setBits(i, temp[i]);
        }
    } else {
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            int index = palette_.getOrAddIndex(temp[i]);
            setBits(i, static_cast<uint16_t>(index));
        }
    }
}

} // namespace crust
