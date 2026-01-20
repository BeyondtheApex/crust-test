/**
 * @file SectionBatchQueue.cpp
 * @brief GPU Section 批处理队列实现
 */

#include "gpu/SectionBatchQueue.h"
#include "Logger.h"

#include <cstdlib>
#include <algorithm>

namespace crust {
namespace gpu {

// =============================================================================
// SectionBatchQueue 构造/析构
// =============================================================================

SectionBatchQueue::SectionBatchQueue(int32_t worldId, uint32_t capacity)
    : worldId_(worldId)
    , sharedMemory_(nullptr)
    , sharedMemorySize_(0)
    , header_(nullptr)
    , columnGroups_(nullptr)
    , beardifierBuffer_(nullptr)
    , beardifierBufferSize_(0)
{
    // 计算共享内存大小
    // Layout: Header (64 bytes) + ChunkColumnTaskGroup[capacity] (256 bytes each)
    sharedMemorySize_ = sizeof(SectionBatchQueueHeader) 
                      + capacity * sizeof(ChunkColumnTaskGroup);
    
    // 分配对齐内存 (64 字节对齐)
#ifdef _WIN32
    sharedMemory_ = _aligned_malloc(sharedMemorySize_, 64);
#else
    if (posix_memalign(&sharedMemory_, 64, sharedMemorySize_) != 0) {
        sharedMemory_ = nullptr;
    }
#endif
    
    if (!sharedMemory_) {
        LOG_ERROR("SectionBatchQueue", 
            "Failed to allocate {} bytes for world {}", 
            sharedMemorySize_, worldId);
        return;
    }
    
    // 清零内存
    std::memset(sharedMemory_, 0, sharedMemorySize_);
    
    // 设置指针
    header_ = reinterpret_cast<SectionBatchQueueHeader*>(sharedMemory_);
    columnGroups_ = reinterpret_cast<ChunkColumnTaskGroup*>(
        static_cast<uint8_t*>(sharedMemory_) + sizeof(SectionBatchQueueHeader));
    
    // 初始化 header
    header_->capacity = capacity;
    header_->worldId = worldId;
    header_->flags.store(SectionBatchQueueHeader::FLAG_ACTIVE, std::memory_order_release);
    
    // 分配 Beardifier buffer (1MB 默认)
    beardifierBufferSize_ = 1024 * 1024;
#ifdef _WIN32
    beardifierBuffer_ = _aligned_malloc(beardifierBufferSize_, 64);
#else
    if (posix_memalign(&beardifierBuffer_, 64, beardifierBufferSize_) != 0) {
        beardifierBuffer_ = nullptr;
    }
#endif
    
    if (beardifierBuffer_) {
        std::memset(beardifierBuffer_, 0, beardifierBufferSize_);
        header_->beardifierBufferAddr = reinterpret_cast<uint64_t>(beardifierBuffer_);
        header_->beardifierBufferSize = static_cast<uint32_t>(beardifierBufferSize_);
    }
    
    LOG_INFO("SectionBatchQueue", 
        "Created queue for world {} with capacity {} ({} bytes)", 
        worldId, capacity, sharedMemorySize_);
}

SectionBatchQueue::~SectionBatchQueue() {
    // 标记关闭
    if (header_) {
        header_->flags.store(SectionBatchQueueHeader::FLAG_SHUTDOWN, 
                            std::memory_order_release);
    }
    
    // 释放内存
    if (beardifierBuffer_) {
#ifdef _WIN32
        _aligned_free(beardifierBuffer_);
#else
        free(beardifierBuffer_);
#endif
        beardifierBuffer_ = nullptr;
    }
    
    if (sharedMemory_) {
#ifdef _WIN32
        _aligned_free(sharedMemory_);
#else
        free(sharedMemory_);
#endif
        sharedMemory_ = nullptr;
    }
    
    LOG_INFO("SectionBatchQueue", "Destroyed queue for world {}", worldId_);
}

// =============================================================================
// 队列状态查询
// =============================================================================

bool SectionBatchQueue::hasPending() const {
    if (!header_) return false;
    
    uint32_t write = header_->writeIndex.load(std::memory_order_acquire);
    uint32_t read = header_->readIndex.load(std::memory_order_acquire);
    
    return write != read;
}

uint32_t SectionBatchQueue::getPendingCount() const {
    if (!header_) return 0;
    
    uint32_t write = header_->writeIndex.load(std::memory_order_acquire);
    uint32_t read = header_->readIndex.load(std::memory_order_acquire);
    uint32_t capacity = header_->capacity;
    
    if (write >= read) {
        return write - read;
    } else {
        return capacity - read + write;
    }
}

bool SectionBatchQueue::isActive() const {
    if (!header_) return false;
    
    uint32_t flags = header_->flags.load(std::memory_order_acquire);
    return (flags & SectionBatchQueueHeader::FLAG_ACTIVE) != 0 &&
           (flags & SectionBatchQueueHeader::FLAG_SHUTDOWN) == 0;
}

uint32_t SectionBatchQueue::getCompletedColumnCount() const {
    if (!header_) return 0;
    return header_->completedColumns.load(std::memory_order_acquire);
}

uint32_t SectionBatchQueue::getCompletedSectionCount() const {
    if (!header_) return 0;
    return header_->completedSections.load(std::memory_order_acquire);
}

// =============================================================================
// 批次收集
// =============================================================================

size_t SectionBatchQueue::collectReadyBatch(
    ChunkColumnTaskGroup* outColumns,
    size_t maxColumns,
    uint32_t* totalSectionsOut)
{
    if (!header_ || !columnGroups_ || !outColumns) {
        if (totalSectionsOut) *totalSectionsOut = 0;
        return 0;
    }
    
    uint32_t write = header_->writeIndex.load(std::memory_order_acquire);
    uint32_t read = header_->readIndex.load(std::memory_order_acquire);
    uint32_t capacity = header_->capacity;
    
    if (write == read) {
        // 队列为空
        if (totalSectionsOut) *totalSectionsOut = 0;
        return 0;
    }
    
    size_t collectedColumns = 0;
    uint32_t collectedSections = 0;
    
    while (read != write && collectedColumns < maxColumns) {
        const ChunkColumnTaskGroup& group = columnGroups_[read];
        
        // 只收集有可执行 Section 的 Column
        uint32_t readyMask = group.getReadySectionMask();
        
        if (readyMask != 0) {
            // 复制到输出
            outColumns[collectedColumns] = group;
            
            // 如果有结构依赖，输出的 sectionMask 只包含 ready 部分
            // pending 部分保留在队列中
            outColumns[collectedColumns].sectionMask = readyMask;
            outColumns[collectedColumns].structureMask = 0;  // ready 批次无结构
            
            collectedSections += popcount32(readyMask);
            collectedColumns++;
        }
        
        // 如果没有 pending sections，则完全移除这个 column
        if (group.getPendingSectionMask() == 0) {
            read = (read + 1) % capacity;
        } else {
            // 有 pending sections，暂时跳过（保留在队列中等待 Beardifier）
            // 这里需要更复杂的逻辑来处理部分完成的 Column
            // 简化实现：先处理 ready，后续 Beardifier 到达后再处理 pending
            read = (read + 1) % capacity;
        }
    }
    
    // 更新读取索引
    header_->readIndex.store(read, std::memory_order_release);
    
    if (totalSectionsOut) *totalSectionsOut = collectedSections;
    
    LOG_DEBUG("SectionBatchQueue", 
        "Collected batch: {} columns, {} sections",
        collectedColumns, collectedSections);
    
    return collectedColumns;
}

// =============================================================================
// 完成标记
// =============================================================================

void SectionBatchQueue::markCompleted(int32_t chunkX, int32_t chunkZ, uint32_t completedMask) {
    if (!header_) return;
    
    // 更新统计
    uint32_t sectionCount = popcount32(completedMask);
    header_->completedSections.fetch_add(sectionCount, std::memory_order_relaxed);
    
    // 如果是整个 Column 完成
    if (completedMask == 0xFFFFFF) {  // 24 个 sections
        header_->completedColumns.fetch_add(1, std::memory_order_relaxed);
    }
    
    LOG_DEBUG("SectionBatchQueue", 
        "Marked completed: chunk ({}, {}), {} sections",
        chunkX, chunkZ, sectionCount);
}

// =============================================================================
// Beardifier 上传
// =============================================================================

bool SectionBatchQueue::uploadBeardifier(const BeardifierChunkData* data) {
    if (!header_ || !beardifierBuffer_ || !data) {
        return false;
    }
    
    size_t dataSize = data->getTotalSize();
    
    if (dataSize > beardifierBufferSize_) {
        LOG_ERROR("SectionBatchQueue", 
            "Beardifier data too large: {} bytes (max: {})",
            dataSize, beardifierBufferSize_);
        return false;
    }
    
    // TODO: 实现 Beardifier 数据管理
    // 当前简化实现：直接复制到 buffer
    std::memcpy(beardifierBuffer_, data, dataSize);
    
    // 更新计数
    header_->pendingBeardifiers.fetch_add(1, std::memory_order_relaxed);
    
    LOG_DEBUG("SectionBatchQueue",
        "Uploaded Beardifier for chunk ({}, {}): {} rigids, {} junctions, mask=0x{:06X}",
        data->chunkX, data->chunkZ,
        data->rigidCount, data->junctionCount,
        data->affectedSectionMask);
    
    return true;
}

} // namespace gpu
} // namespace crust
