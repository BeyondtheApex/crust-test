/**
 * SWMRNibbleArray 实现
 */

#include "memory/SWMRNibbleArray.h"
#include "memory/Allocator.h"
#include <algorithm>

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

SWMRNibbleArray::SWMRNibbleArray()
    : updating_(nullptr)
    , visible_(nullptr)
    , updatingState_(NibbleState::UNINIT)
    , state_(NibbleState::UNINIT)
    , dirty_(false)
{
}

SWMRNibbleArray::SWMRNibbleArray(const uint8_t* data, bool nullNibble)
    : updating_(nullptr)
    , visible_(nullptr)
    , updatingState_(NibbleState::UNINIT)
    , state_(NibbleState::UNINIT)
    , dirty_(false)
{
    if (data) {
        updating_ = std::make_unique<uint8_t[]>(ARRAY_SIZE);
        visible_ = std::make_unique<uint8_t[]>(ARRAY_SIZE);
        std::memcpy(updating_.get(), data, ARRAY_SIZE);
        std::memcpy(visible_.get(), data, ARRAY_SIZE);
        updatingState_ = NibbleState::INIT;
        state_ = NibbleState::INIT;
    } else if (nullNibble) {
        // null nibble - 逻辑上全为 0，但不分配内存
        updatingState_ = NibbleState::UNINIT;
        state_ = NibbleState::UNINIT;
    }
}

SWMRNibbleArray::~SWMRNibbleArray() {
    // unique_ptr 自动清理
}

SWMRNibbleArray::SWMRNibbleArray(SWMRNibbleArray&& other) noexcept
    : updating_(std::move(other.updating_))
    , visible_(std::move(other.visible_))
    , updatingState_(other.updatingState_)
    , state_(other.state_)
    , dirty_(other.dirty_.load())
{
    other.updatingState_ = NibbleState::UNINIT;
    other.state_ = NibbleState::UNINIT;
    other.dirty_.store(false);
}

SWMRNibbleArray& SWMRNibbleArray::operator=(SWMRNibbleArray&& other) noexcept {
    if (this != &other) {
        updating_ = std::move(other.updating_);
        visible_ = std::move(other.visible_);
        updatingState_ = other.updatingState_;
        state_ = other.state_;
        dirty_.store(other.dirty_.load());
        
        other.updatingState_ = NibbleState::UNINIT;
        other.state_ = NibbleState::UNINIT;
        other.dirty_.store(false);
    }
    return *this;
}

// ============================================================================
// 读取操作
// ============================================================================

uint8_t SWMRNibbleArray::getVisible(int index) const {
    if (state_ != NibbleState::INIT || !visible_) {
        return 0;
    }
    return getNibble(visible_.get(), index);
}

uint8_t SWMRNibbleArray::getUpdating(int index) const {
    if (updatingState_ != NibbleState::INIT || !updating_) {
        return 0;
    }
    return getNibble(updating_.get(), index);
}

// ============================================================================
// 写入操作
// ============================================================================

void SWMRNibbleArray::set(int index, int value) {
    ensureInitialised();
    setNibble(updating_.get(), index, value);
    dirty_.store(true, std::memory_order_relaxed);
}

bool SWMRNibbleArray::updateVisible() {
    if (!dirty_.load(std::memory_order_relaxed)) {
        return false;
    }
    
    // 确保可见缓冲区存在
    if (!visible_) {
        visible_ = std::make_unique<uint8_t[]>(ARRAY_SIZE);
        std::memset(visible_.get(), 0, ARRAY_SIZE);
    }
    
    // 复制更新中的数据到可见缓冲区
    if (updating_) {
        std::memcpy(visible_.get(), updating_.get(), ARRAY_SIZE);
    }
    
    state_ = updatingState_;
    dirty_.store(false, std::memory_order_relaxed);
    
    return true;
}

// ============================================================================
// 状态管理
// ============================================================================

void SWMRNibbleArray::ensureInitialised() {
    if (updatingState_ == NibbleState::INIT && updating_) {
        return;
    }
    
    if (!updating_) {
        updating_ = std::make_unique<uint8_t[]>(ARRAY_SIZE);
        std::memset(updating_.get(), 0, ARRAY_SIZE);
    }
    
    updatingState_ = NibbleState::INIT;
}

// ============================================================================
// 数据转换
// ============================================================================

SWMRNibbleArray SWMRNibbleArray::fromVanilla(const uint8_t* vanillaData) {
    return SWMRNibbleArray(vanillaData, true);
}

uint8_t* SWMRNibbleArray::toVanillaNibble() const {
    if (state_ != NibbleState::INIT || !visible_) {
        return nullptr;
    }
    
    uint8_t* result = static_cast<uint8_t*>(memory::allocate(ARRAY_SIZE));
    std::memcpy(result, visible_.get(), ARRAY_SIZE);
    return result;
}

} // namespace crust
