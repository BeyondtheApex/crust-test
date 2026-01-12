/**
 * BitStorage.cpp - Minecraft 兼容的位存储实现
 * 
 * 与 Java SimpleBitStorage 完全兼容
 */

#include "io/BitStorage.h"
#include <algorithm>
#include <stdexcept>

namespace crust {
namespace io {

// ============================================================================
// 构造函数
// ============================================================================

BitStorage::BitStorage()
    : bits_(0)
    , size_(0)
    , mask_(0)
    , valuesPerLong_(0)
{
}

BitStorage::BitStorage(int bits, int size)
    : bits_(bits)
    , size_(size)
    , mask_((1LL << bits) - 1)
    , valuesPerLong_(64 / bits)
{
    if (bits < 1 || bits > 32) {
        throw std::invalid_argument("BitStorage bits must be 1-32");
    }
    
    size_t dataSize = calculateDataSize(bits, size);
    data_.resize(dataSize, 0);
}

BitStorage::BitStorage(int bits, int size, const int64_t* data, size_t dataSize)
    : bits_(bits)
    , size_(size)
    , mask_((1LL << bits) - 1)
    , valuesPerLong_(64 / bits)
{
    if (bits < 1 || bits > 32) {
        throw std::invalid_argument("BitStorage bits must be 1-32");
    }
    
    size_t expectedSize = calculateDataSize(bits, size);
    if (dataSize != expectedSize) {
        throw std::invalid_argument("BitStorage data size mismatch");
    }
    
    data_.assign(data, data + dataSize);
}

BitStorage::BitStorage(BitStorage&& other) noexcept
    : bits_(other.bits_)
    , size_(other.size_)
    , mask_(other.mask_)
    , valuesPerLong_(other.valuesPerLong_)
    , data_(std::move(other.data_))
{
    other.bits_ = 0;
    other.size_ = 0;
    other.mask_ = 0;
    other.valuesPerLong_ = 0;
}

BitStorage& BitStorage::operator=(BitStorage&& other) noexcept {
    if (this != &other) {
        bits_ = other.bits_;
        size_ = other.size_;
        mask_ = other.mask_;
        valuesPerLong_ = other.valuesPerLong_;
        data_ = std::move(other.data_);
        
        other.bits_ = 0;
        other.size_ = 0;
        other.mask_ = 0;
        other.valuesPerLong_ = 0;
    }
    return *this;
}

// ============================================================================
// 值操作
// ============================================================================

int BitStorage::cellIndex(int index) const {
    // 使用整数除法计算 long 索引
    return index / valuesPerLong_;
}

int32_t BitStorage::get(int index) const {
    if (index < 0 || index >= size_) {
        return 0;
    }
    
    int cellIdx = cellIndex(index);
    int64_t cell = data_[cellIdx];
    
    // 计算在 long 内的位偏移
    int offsetInCell = (index % valuesPerLong_) * bits_;
    
    return static_cast<int32_t>((cell >> offsetInCell) & mask_);
}

void BitStorage::set(int index, int32_t value) {
    if (index < 0 || index >= size_) {
        return;
    }
    
    int cellIdx = cellIndex(index);
    int offsetInCell = (index % valuesPerLong_) * bits_;
    
    // 清除旧值并设置新值
    data_[cellIdx] = (data_[cellIdx] & ~(mask_ << offsetInCell)) 
                   | ((static_cast<int64_t>(value) & mask_) << offsetInCell);
}

int32_t BitStorage::getAndSet(int index, int32_t value) {
    if (index < 0 || index >= size_) {
        return 0;
    }
    
    int cellIdx = cellIndex(index);
    int offsetInCell = (index % valuesPerLong_) * bits_;
    
    int64_t cell = data_[cellIdx];
    int32_t oldValue = static_cast<int32_t>((cell >> offsetInCell) & mask_);
    
    data_[cellIdx] = (cell & ~(mask_ << offsetInCell)) 
                   | ((static_cast<int64_t>(value) & mask_) << offsetInCell);
    
    return oldValue;
}

// ============================================================================
// 批量操作
// ============================================================================

void BitStorage::fill(const int32_t* values) {
    // 按 long 为单位填充，效率更高
    int valueIndex = 0;
    size_t cellCount = data_.size();
    
    for (size_t cellIdx = 0; cellIdx < cellCount && valueIndex < size_; ++cellIdx) {
        int64_t cell = 0;
        
        for (int i = 0; i < valuesPerLong_ && valueIndex < size_; ++i) {
            cell |= (static_cast<int64_t>(values[valueIndex++]) & mask_) << (i * bits_);
        }
        
        data_[cellIdx] = cell;
    }
}

void BitStorage::extract(int32_t* values) const {
    // 按 long 为单位提取，效率更高
    int valueIndex = 0;
    size_t cellCount = data_.size();
    
    for (size_t cellIdx = 0; cellIdx < cellCount && valueIndex < size_; ++cellIdx) {
        int64_t cell = data_[cellIdx];
        
        for (int i = 0; i < valuesPerLong_ && valueIndex < size_; ++i) {
            values[valueIndex++] = static_cast<int32_t>((cell >> (i * bits_)) & mask_);
        }
    }
}

// ============================================================================
// 工具方法
// ============================================================================

size_t BitStorage::calculateDataSize(int bits, int size) {
    if (bits <= 0 || size <= 0) return 0;
    int valuesPerLong = 64 / bits;
    return static_cast<size_t>((size + valuesPerLong - 1) / valuesPerLong);
}

} // namespace io
} // namespace crust
