/**
 * UnifiedComplexData - 统一的 Section 复杂数据容器实现
 */

#include "memory/UnifiedComplexData.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"
#include <cstring>

namespace crust {

// ============================================================================
// 构造/析构
// ============================================================================

UnifiedComplexData::UnifiedComplexData() = default;

UnifiedComplexData::~UnifiedComplexData() = default;

UnifiedComplexData::UnifiedComplexData(UnifiedComplexData&& other) noexcept
    : blockEntityData_(std::move(other.blockEntityData_))
    , structureData_(std::move(other.structureData_))
    , entityData_(std::move(other.entityData_))
    , tickData_(std::move(other.tickData_))
    , flags_(other.flags_.load(std::memory_order_relaxed))
{
    other.flags_.store(0, std::memory_order_relaxed);
}

UnifiedComplexData& UnifiedComplexData::operator=(UnifiedComplexData&& other) noexcept {
    if (this != &other) {
        blockEntityData_ = std::move(other.blockEntityData_);
        structureData_ = std::move(other.structureData_);
        entityData_ = std::move(other.entityData_);
        tickData_ = std::move(other.tickData_);
        flags_.store(other.flags_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        other.flags_.store(0, std::memory_order_relaxed);
    }
    return *this;
}

// ============================================================================
// 数据访问 - 按需创建
// ============================================================================

SectionComplexData* UnifiedComplexData::getOrCreateBlockEntityData() {
    // 快速路径 - 已存在
    if (blockEntityData_) {
        return blockEntityData_.get();
    }
    
    // 慢速路径 - 加锁创建
    std::lock_guard<std::mutex> lock(mutex_);
    if (!blockEntityData_) {
        blockEntityData_ = std::make_unique<SectionComplexData>();
        setFlag(ComplexDataFlags::HAS_BLOCK_ENTITY);
    }
    return blockEntityData_.get();
}

SectionStructureData* UnifiedComplexData::getOrCreateStructureData() {
    if (structureData_) {
        return structureData_.get();
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    if (!structureData_) {
        structureData_ = std::make_unique<SectionStructureData>();
        setFlag(ComplexDataFlags::HAS_STRUCTURE);
    }
    return structureData_.get();
}

SectionEntityData* UnifiedComplexData::getOrCreateEntityData() {
    if (entityData_) {
        return entityData_.get();
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    if (!entityData_) {
        entityData_ = std::make_unique<SectionEntityData>();
        setFlag(ComplexDataFlags::HAS_ENTITY);
    }
    return entityData_.get();
}

SectionTickData* UnifiedComplexData::getOrCreateTickData() {
    if (tickData_) {
        return tickData_.get();
    }
    
    std::lock_guard<std::mutex> lock(mutex_);
    if (!tickData_) {
        tickData_ = std::make_unique<SectionTickData>();
        setFlag(ComplexDataFlags::HAS_TICK);
    }
    return tickData_.get();
}

// ============================================================================
// 清理
// ============================================================================

void UnifiedComplexData::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    blockEntityData_.reset();
    structureData_.reset();
    entityData_.reset();
    tickData_.reset();
    flags_.store(0, std::memory_order_release);
}

void UnifiedComplexData::clearBlockEntityData() {
    std::lock_guard<std::mutex> lock(mutex_);
    blockEntityData_.reset();
    clearFlag(ComplexDataFlags::HAS_BLOCK_ENTITY);
}

void UnifiedComplexData::clearStructureData() {
    std::lock_guard<std::mutex> lock(mutex_);
    structureData_.reset();
    clearFlag(ComplexDataFlags::HAS_STRUCTURE);
}

void UnifiedComplexData::clearEntityData() {
    std::lock_guard<std::mutex> lock(mutex_);
    entityData_.reset();
    clearFlag(ComplexDataFlags::HAS_ENTITY);
}

void UnifiedComplexData::clearTickData() {
    std::lock_guard<std::mutex> lock(mutex_);
    tickData_.reset();
    clearFlag(ComplexDataFlags::HAS_TICK);
}

// ============================================================================
// 序列化
// ============================================================================

size_t UnifiedComplexData::getSerializedSize(EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return getSerializedSizeUnlocked(entityRegistry, blockEntityRegistry, blobStore);
}

size_t UnifiedComplexData::getSerializedSizeUnlocked(EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const {
    // 注意: 调用者必须持有 mutex_
    size_t size = sizeof(UnifiedComplexDataHeader);
    
    if (blockEntityData_) {
        size += 4;  // size prefix
        size += blockEntityData_->getSerializedSize(blockEntityRegistry, blobStore);
    }
    
    if (structureData_) {
        size += 4;  // size prefix
        size += structureData_->getSerializedSize();
    }
    
    if (entityData_) {
        size += 4;  // size prefix
        size += entityData_->getSerializedSize(entityRegistry, blobStore);
    }
    
    if (tickData_) {
        size += 4;  // size prefix
        size += tickData_->getSerializedSize();
    }
    
    return size;
}

size_t UnifiedComplexData::serialize(uint8_t* buffer, size_t maxSize, EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) const {
    // 加锁保护整个序列化过程，避免 TOCTOU 问题
    // (getSerializedSize 和实际写入之间数据被修改)
    std::lock_guard<std::mutex> lock(mutex_);
    
    size_t totalSize = getSerializedSizeUnlocked(entityRegistry, blockEntityRegistry, blobStore);
    if (totalSize > maxSize) {
        return 0;
    }
    
    uint8_t* ptr = buffer;
    
    // 写入头部
    UnifiedComplexDataHeader header;
    header.flags = flags_.load(std::memory_order_acquire) & ~ComplexDataFlags::DIRTY;  // 不序列化 DIRTY 标志
    header.total_size = static_cast<uint32_t>(totalSize);
    std::memcpy(ptr, &header, sizeof(header));
    ptr += sizeof(header);
    
    // 写入 BlockEntity 数据
    if (blockEntityData_) {
        uint32_t dataSize = static_cast<uint32_t>(blockEntityData_->getSerializedSize(blockEntityRegistry, blobStore));
        std::memcpy(ptr, &dataSize, 4);
        ptr += 4;
        
        size_t written = blockEntityData_->serialize(static_cast<void*>(ptr), dataSize, blockEntityRegistry, blobStore);
        if (written != dataSize) {
            return 0;
        }
        ptr += dataSize;
    }
    
    // 写入 Structure 数据
    if (structureData_) {
        uint32_t dataSize = static_cast<uint32_t>(structureData_->getSerializedSize());
        std::memcpy(ptr, &dataSize, 4);
        ptr += 4;
        
        size_t written = structureData_->serialize(static_cast<void*>(ptr), dataSize);
        if (written != dataSize) {
            return 0;
        }
        ptr += dataSize;
    }
    
    // 写入 Entity 数据
    if (entityData_) {
        uint32_t dataSize = static_cast<uint32_t>(entityData_->getSerializedSize(entityRegistry, blobStore));
        std::memcpy(ptr, &dataSize, 4);
        ptr += 4;
        
        size_t written = entityData_->serialize(static_cast<void*>(ptr), dataSize, entityRegistry, blobStore);
        if (written != dataSize) {
            return 0;
        }
        ptr += dataSize;
    }
    
    // 写入 Tick 数据
    if (tickData_) {
        uint32_t dataSize = static_cast<uint32_t>(tickData_->getSerializedSize());
        std::memcpy(ptr, &dataSize, 4);
        ptr += 4;
        
        size_t written = tickData_->serialize(static_cast<void*>(ptr), dataSize);
        if (written != dataSize) {
            return 0;
        }
        ptr += dataSize;
    }
    
    return static_cast<size_t>(ptr - buffer);
}

bool UnifiedComplexData::deserialize(const uint8_t* buffer, size_t size, EntityRegistry& entityRegistry, BlockEntityRegistry& blockEntityRegistry, BlobStore& blobStore) {
    if (size < sizeof(UnifiedComplexDataHeader)) {
        return false;
    }
    
    const uint8_t* ptr = buffer;
    const uint8_t* end = buffer + size;
    
    // 读取头部
    UnifiedComplexDataHeader header;
    std::memcpy(&header, ptr, sizeof(header));
    ptr += sizeof(header);
    
    // 验证魔数和版本
    if (header.magic != UNIFIED_COMPLEX_DATA_MAGIC) {
        return false;
    }
    if (header.version > UNIFIED_COMPLEX_DATA_VERSION) {
        return false;  // 不支持更高版本
    }
    
    // 清除现有数据
    clear();
    
    // 按顺序读取各类型数据
    if (header.flags & ComplexDataFlags::HAS_BLOCK_ENTITY) {
        if (ptr + 4 > end) return false;
        uint32_t dataSize;
        std::memcpy(&dataSize, ptr, 4);
        ptr += 4;
        
        if (ptr + dataSize > end) return false;
        blockEntityData_ = std::make_unique<SectionComplexData>();
        if (!blockEntityData_->deserialize(static_cast<const void*>(ptr), dataSize, blockEntityRegistry, blobStore)) {
            return false;
        }
        ptr += dataSize;
        setFlag(ComplexDataFlags::HAS_BLOCK_ENTITY);
    }
    
    if (header.flags & ComplexDataFlags::HAS_STRUCTURE) {
        if (ptr + 4 > end) return false;
        uint32_t dataSize;
        std::memcpy(&dataSize, ptr, 4);
        ptr += 4;
        
        if (ptr + dataSize > end) return false;
        structureData_ = std::make_unique<SectionStructureData>();
        if (!structureData_->deserialize(static_cast<const void*>(ptr), dataSize)) {
            return false;
        }
        ptr += dataSize;
        setFlag(ComplexDataFlags::HAS_STRUCTURE);
    }
    
    if (header.flags & ComplexDataFlags::HAS_ENTITY) {
        if (ptr + 4 > end) return false;
        uint32_t dataSize;
        std::memcpy(&dataSize, ptr, 4);
        ptr += 4;
        
        if (ptr + dataSize > end) return false;
        entityData_ = std::make_unique<SectionEntityData>();
        if (!entityData_->deserialize(static_cast<const void*>(ptr), dataSize, entityRegistry, blobStore)) {
            return false;
        }
        ptr += dataSize;
        setFlag(ComplexDataFlags::HAS_ENTITY);
    }
    
    if (header.flags & ComplexDataFlags::HAS_TICK) {
        if (ptr + 4 > end) return false;
        uint32_t dataSize;
        std::memcpy(&dataSize, ptr, 4);
        ptr += 4;
        
        if (ptr + dataSize > end) return false;
        tickData_ = std::make_unique<SectionTickData>();
        if (!tickData_->deserialize(static_cast<const void*>(ptr), dataSize)) {
            return false;
        }
        ptr += dataSize;
        setFlag(ComplexDataFlags::HAS_TICK);
    }
    
    return true;
}

} // namespace crust
