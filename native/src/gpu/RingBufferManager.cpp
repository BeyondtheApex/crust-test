/**
 * @file RingBufferManager.cpp
 * @brief Ring Buffer 管理器实现
 */

#include "gpu/RingBufferManager.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include <algorithm>

namespace crust {
namespace gpu {

// ============================================================================
// 生命周期
// ============================================================================

RingBufferManager::~RingBufferManager() {
    if (m_initialized) {
        shutdown();
    }
}

GpuResult RingBufferManager::initialize(const RingBufferConfig& config) {
    if (m_initialized) {
        GPU_LOG_WARN("[RingBufferManager] Already initialized");
        return GpuResult::Success;
    }
    
    if (config.ringSize == 0 || config.bufferSize == 0) {
        GPU_LOG_ERROR("[RingBufferManager] Invalid config: ringSize=%u, bufferSize=%llu",
            config.ringSize, static_cast<unsigned long long>(config.bufferSize));
        return GpuResult::ErrorInvalidParameter;
    }
    
    m_config = config;
    
    GPU_LOG_INFO("[RingBufferManager] Initializing: ringSize=%u, bufferSize=%llu, name=%s",
        config.ringSize, 
        static_cast<unsigned long long>(config.bufferSize),
        config.debugName ? config.debugName : "unnamed");
    
    // 创建槽位
    GpuResult result = createSlots();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[RingBufferManager] Failed to create slots");
        return result;
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[RingBufferManager] Initialized successfully");
    return GpuResult::Success;
}

void RingBufferManager::shutdown() {
    if (!m_initialized) return;
    
    std::lock_guard<std::mutex> lock(m_mutex);
    
    GPU_LOG_INFO("[RingBufferManager] Shutting down...");
    
    destroySlots();
    
    // 清空队列
    while (!m_pendingBatches.empty()) {
        m_pendingBatches.pop();
    }
    m_completedBatches.clear();
    
    m_initialized = false;
    GPU_LOG_INFO("[RingBufferManager] Shutdown complete");
}

// ============================================================================
// 槽位创建与销毁
// ============================================================================

GpuResult RingBufferManager::createSlots() {
    auto& resources = ResourceSystem::instance();
    
    m_slots.resize(m_config.ringSize);
    
    for (uint32_t i = 0; i < m_config.ringSize; ++i) {
        auto& slot = m_slots[i];
        
        // 创建 Host Visible Buffer
        GpuResult result = resources.createBuffer(
            m_config.bufferSize,
            m_config.usage,
            &slot.buffer
        );
        
        if (result != GpuResult::Success) {
            GPU_LOG_ERROR("[RingBufferManager] Failed to create buffer for slot %u", i);
            destroySlots();
            return result;
        }
        
        // 持久映射
        slot.mappedPtr = resources.mapBuffer(slot.buffer);
        if (!slot.mappedPtr) {
            GPU_LOG_ERROR("[RingBufferManager] Failed to map buffer for slot %u", i);
            destroySlots();
            return GpuResult::ErrorOutOfHostMemory;
        }
        
        slot.inUse = false;
        slot.submittedTimeline = 0;
        
        GPU_LOG_DEBUG("[RingBufferManager] Created slot %u: buffer=%p, mapped=%p",
            i, (void*)slot.buffer.buffer, slot.mappedPtr);
    }
    
    return GpuResult::Success;
}

void RingBufferManager::destroySlots() {
    auto& resources = ResourceSystem::instance();
    
    for (auto& slot : m_slots) {
        if (slot.buffer.isValid()) {
            if (slot.mappedPtr) {
                resources.unmapBuffer(slot.buffer);
                slot.mappedPtr = nullptr;
            }
            resources.destroyBuffer(slot.buffer);
        }
    }
    
    m_slots.clear();
}

// ============================================================================
// 槽位管理
// ============================================================================

std::optional<uint32_t> RingBufferManager::acquireSlot() {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    uint32_t slotIndex = findAvailableSlot();
    if (slotIndex == UINT32_MAX) {
        return std::nullopt;
    }
    
    m_slots[slotIndex].inUse = true;
    return slotIndex;
}

std::optional<uint32_t> RingBufferManager::acquireSlotBlocking(
    VkSemaphore timelineSemaphore,
    uint64_t timeoutNs
) {
    // 首先尝试非阻塞获取
    auto slot = acquireSlot();
    if (slot.has_value()) {
        return slot;
    }
    
    // 没有可用槽位，需要等待最老的批次完成
    std::lock_guard<std::mutex> lock(m_mutex);
    
    if (m_pendingBatches.empty()) {
        GPU_LOG_WARN("[RingBufferManager] No available slots and no pending batches");
        return std::nullopt;
    }
    
    // 等待最老的批次
    const auto& oldestBatch = m_pendingBatches.front();
    uint64_t waitValue = oldestBatch.timelineValue;
    
    VkSemaphoreWaitInfo waitInfo{};
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    waitInfo.semaphoreCount = 1;
    waitInfo.pSemaphores = &timelineSemaphore;
    waitInfo.pValues = &waitValue;
    
    VkResult vkResult = vkWaitSemaphores(
        VulkanCore::instance().getDevice(),
        &waitInfo,
        timeoutNs
    );
    
    if (vkResult == VK_TIMEOUT) {
        GPU_LOG_WARN("[RingBufferManager] Timeout waiting for slot");
        return std::nullopt;
    }
    
    if (vkResult != VK_SUCCESS) {
        GPU_LOG_ERROR("[RingBufferManager] Failed to wait for semaphore: %d", vkResult);
        return std::nullopt;
    }
    
    // 更新完成状态
    updateCompletions(waitValue);
    
    // 释放最老的批次对应的槽位
    uint32_t freedSlot = oldestBatch.slotIndex;
    m_slots[freedSlot].inUse = false;
    m_pendingBatches.pop();
    
    m_slots[freedSlot].inUse = true;
    return freedSlot;
}

uint64_t RingBufferManager::submitSlot(uint32_t slotIndex, uint64_t timelineValue) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    if (slotIndex >= m_slots.size()) {
        GPU_LOG_ERROR("[RingBufferManager] Invalid slot index: %u", slotIndex);
        return 0;
    }
    
    auto& slot = m_slots[slotIndex];
    slot.submittedTimeline = timelineValue;
    
    RingBatchInfo batch{};
    batch.batchId = m_nextBatchId.fetch_add(1);
    batch.slotIndex = slotIndex;
    batch.timelineValue = timelineValue;
    batch.dataOffset = 0;
    batch.dataSize = m_config.bufferSize;
    
    m_pendingBatches.push(batch);
    
    GPU_LOG_DEBUG("[RingBufferManager] Submitted batch %llu on slot %u, timeline=%llu",
        static_cast<unsigned long long>(batch.batchId),
        slotIndex,
        static_cast<unsigned long long>(timelineValue));
    
    return batch.batchId;
}

size_t RingBufferManager::updateCompletions(uint64_t currentTimelineValue) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    size_t completedCount = 0;
    
    // 将所有 timeline <= currentTimelineValue 的批次标记为完成
    while (!m_pendingBatches.empty()) {
        const auto& batch = m_pendingBatches.front();
        if (batch.timelineValue > currentTimelineValue) {
            break;  // 还没完成
        }
        
        m_completedBatches.push_back(batch);
        m_pendingBatches.pop();
        completedCount++;
        
        GPU_LOG_DEBUG("[RingBufferManager] Batch %llu completed",
            static_cast<unsigned long long>(batch.batchId));
    }
    
    return completedCount;
}

void RingBufferManager::releaseSlot(uint32_t slotIndex) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    if (slotIndex >= m_slots.size()) {
        GPU_LOG_ERROR("[RingBufferManager] Invalid slot index: %u", slotIndex);
        return;
    }
    
    m_slots[slotIndex].inUse = false;
    m_slots[slotIndex].submittedTimeline = 0;
    
    // 从 completedBatches 中移除该槽位的批次
    auto it = std::remove_if(m_completedBatches.begin(), m_completedBatches.end(),
        [slotIndex](const RingBatchInfo& b) { return b.slotIndex == slotIndex; });
    m_completedBatches.erase(it, m_completedBatches.end());
    
    GPU_LOG_DEBUG("[RingBufferManager] Released slot %u", slotIndex);
}

uint32_t RingBufferManager::findAvailableSlot() const {
    // 从上次使用的槽位开始查找
    for (uint32_t i = 0; i < m_config.ringSize; ++i) {
        uint32_t idx = (m_nextSlotIndex + i) % m_config.ringSize;
        if (!m_slots[idx].inUse) {
            return idx;
        }
    }
    return UINT32_MAX;
}

// ============================================================================
// 数据访问
// ============================================================================

VkBuffer RingBufferManager::getBuffer(uint32_t slotIndex) const {
    if (slotIndex >= m_slots.size()) {
        return VK_NULL_HANDLE;
    }
    return m_slots[slotIndex].buffer.buffer;
}

void* RingBufferManager::getMappedPtr(uint32_t slotIndex) const {
    if (slotIndex >= m_slots.size()) {
        return nullptr;
    }
    return m_slots[slotIndex].mappedPtr;
}

void* RingBufferManager::getMappedPtr(uint32_t slotIndex, VkDeviceSize offset) const {
    void* base = getMappedPtr(slotIndex);
    if (!base || offset >= m_config.bufferSize) {
        return nullptr;
    }
    return static_cast<uint8_t*>(base) + offset;
}

// ============================================================================
// 批次追踪
// ============================================================================

size_t RingBufferManager::getPendingBatchCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pendingBatches.size();
}

std::vector<RingBatchInfo> RingBufferManager::getCompletedBatches() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_completedBatches;
}

std::optional<RingBatchInfo> RingBufferManager::getBatchInfo(uint64_t batchId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    // 在已完成批次中查找
    for (const auto& batch : m_completedBatches) {
        if (batch.batchId == batchId) {
            return batch;
        }
    }
    
    // 在待处理批次中查找 (需要复制队列)
    std::queue<RingBatchInfo> tempQueue = m_pendingBatches;
    while (!tempQueue.empty()) {
        if (tempQueue.front().batchId == batchId) {
            return tempQueue.front();
        }
        tempQueue.pop();
    }
    
    return std::nullopt;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
