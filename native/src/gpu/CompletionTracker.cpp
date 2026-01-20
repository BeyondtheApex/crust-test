/**
 * @file CompletionTracker.cpp
 * @brief 完成标记追踪器实现
 */

#include "gpu/CompletionTracker.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include <chrono>
#include <algorithm>

namespace crust {
namespace gpu {

// ============================================================================
// 生命周期
// ============================================================================

CompletionTracker::~CompletionTracker() {
    if (m_initialized) {
        shutdown();
    }
}

GpuResult CompletionTracker::initialize(const CompletionTrackerConfig& config) {
    if (m_initialized) {
        GPU_LOG_WARN("[CompletionTracker] Already initialized");
        return GpuResult::Success;
    }
    
    m_config = config;
    
    GPU_LOG_INFO("[CompletionTracker] Initializing: maxTasks=%u, timeout=%llu ns",
        config.maxConcurrentTasks,
        static_cast<unsigned long long>(config.timeoutNs));
    
    // 创建 Host Visible Buffer 用于完成标记
    VkDeviceSize bufferSize = config.maxConcurrentTasks * sizeof(uint32_t);
    
    GpuResult result = ResourceSystem::instance().createBuffer(
        bufferSize,
        BufferUsage::StorageBuffer | BufferUsage::HostVisible | BufferUsage::HostCached,
        &m_completionBuffer
    );
    
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[CompletionTracker] Failed to create completion buffer");
        return result;
    }
    
    // 持久映射
    m_mappedFlags = static_cast<uint32_t*>(
        ResourceSystem::instance().mapBuffer(m_completionBuffer)
    );
    
    if (!m_mappedFlags) {
        GPU_LOG_ERROR("[CompletionTracker] Failed to map completion buffer");
        ResourceSystem::instance().destroyBuffer(m_completionBuffer);
        return GpuResult::ErrorOutOfHostMemory;
    }
    
    // 初始化为 0
    std::memset(m_mappedFlags, 0, bufferSize);
    
    // 初始化槽位状态
    m_slotInUse.resize(config.maxConcurrentTasks, false);
    
    m_initialized = true;
    GPU_LOG_INFO("[CompletionTracker] Initialized successfully");
    return GpuResult::Success;
}

void CompletionTracker::shutdown() {
    if (!m_initialized) return;
    
    std::lock_guard<std::mutex> lock(m_mutex);
    
    GPU_LOG_INFO("[CompletionTracker] Shutting down...");
    
    if (m_completionBuffer.isValid()) {
        if (m_mappedFlags) {
            ResourceSystem::instance().unmapBuffer(m_completionBuffer);
            m_mappedFlags = nullptr;
        }
        ResourceSystem::instance().destroyBuffer(m_completionBuffer);
    }
    
    m_pendingTasks.clear();
    m_slotInUse.clear();
    m_callbacks.clear();
    
    m_initialized = false;
    GPU_LOG_INFO("[CompletionTracker] Shutdown complete");
}

void CompletionTracker::reset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    // 清空所有待处理任务
    m_pendingTasks.clear();
    
    // 重置槽位
    std::fill(m_slotInUse.begin(), m_slotInUse.end(), false);
    m_nextSlotIndex = 0;
    
    // 清零完成标记
    if (m_mappedFlags) {
        std::memset(m_mappedFlags, 0, m_config.maxConcurrentTasks * sizeof(uint32_t));
    }
    
    GPU_LOG_DEBUG("[CompletionTracker] Reset complete");
}

// ============================================================================
// 任务注册
// ============================================================================

std::pair<uint64_t, uint32_t> CompletionTracker::registerTask(
    GpuTaskType type, 
    uint64_t userData
) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    uint32_t slotIndex = allocateSlot();
    if (slotIndex == UINT32_MAX) {
        GPU_LOG_ERROR("[CompletionTracker] No available slots");
        return {0, UINT32_MAX};
    }
    
    uint64_t taskId = m_nextTaskId.fetch_add(1);
    
    TrackedTask task{};
    task.taskId = taskId;
    task.type = type;
    task.flagOffset = slotIndex;
    task.submitTime = getCurrentTimeNs();
    task.userData = userData;
    
    m_pendingTasks[taskId] = task;
    
    // 确保标记为 0
    m_mappedFlags[slotIndex] = 0;
    
    GPU_LOG_DEBUG("[CompletionTracker] Registered task %llu, slot=%u, type=%d",
        static_cast<unsigned long long>(taskId),
        slotIndex,
        static_cast<int>(type));
    
    return {taskId, slotIndex};
}

std::pair<uint64_t, uint32_t> CompletionTracker::registerTasks(
    GpuTaskType type,
    uint32_t count,
    const uint64_t* userDataArray
) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    uint32_t firstSlot = allocateSlots(count);
    if (firstSlot == UINT32_MAX) {
        GPU_LOG_ERROR("[CompletionTracker] Not enough slots for %u tasks", count);
        return {0, UINT32_MAX};
    }
    
    uint64_t firstTaskId = m_nextTaskId.fetch_add(count);
    uint64_t currentTime = getCurrentTimeNs();
    
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t taskId = firstTaskId + i;
        uint32_t slotIndex = firstSlot + i;
        
        TrackedTask task{};
        task.taskId = taskId;
        task.type = type;
        task.flagOffset = slotIndex;
        task.submitTime = currentTime;
        task.userData = userDataArray ? userDataArray[i] : 0;
        
        m_pendingTasks[taskId] = task;
        m_mappedFlags[slotIndex] = 0;
    }
    
    GPU_LOG_DEBUG("[CompletionTracker] Registered %u tasks, first=%llu, slot=%u",
        count,
        static_cast<unsigned long long>(firstTaskId),
        firstSlot);
    
    return {firstTaskId, firstSlot};
}

// ============================================================================
// 完成轮询
// ============================================================================

size_t CompletionTracker::pollCompletions(std::vector<CompletedTask>& outCompleted) {
    std::lock_guard<std::mutex> lock(m_mutex);
    
    outCompleted.clear();
    
    if (m_pendingTasks.empty()) {
        return 0;
    }
    
    uint64_t currentTime = getCurrentTimeNs();
    std::vector<uint64_t> completedIds;
    std::vector<uint64_t> timedOutIds;
    
    for (auto& [taskId, task] : m_pendingTasks) {
        uint32_t flag = m_mappedFlags[task.flagOffset];
        
        if (flag != 0) {
            // 任务完成
            CompletedTask completed{};
            completed.taskId = taskId;
            completed.type = task.type;
            completed.userData = task.userData;
            completed.resultFlags = flag;
            completed.completionTime = currentTime;
            
            outCompleted.push_back(completed);
            completedIds.push_back(taskId);
            
            // 触发回调
            auto callbackIt = m_callbacks.find(task.type);
            if (callbackIt != m_callbacks.end() && callbackIt->second) {
                callbackIt->second(completed);
            }
        } else if (m_config.enableTimeoutDetection) {
            // 检查超时
            if (currentTime - task.submitTime > m_config.timeoutNs) {
                GPU_LOG_WARN("[CompletionTracker] Task %llu timed out",
                    static_cast<unsigned long long>(taskId));
                timedOutIds.push_back(taskId);
            }
        }
    }
    
    // 清理已完成的任务
    for (uint64_t taskId : completedIds) {
        auto it = m_pendingTasks.find(taskId);
        if (it != m_pendingTasks.end()) {
            freeSlot(it->second.flagOffset);
            m_pendingTasks.erase(it);
        }
    }
    
    // 清理超时任务
    for (uint64_t taskId : timedOutIds) {
        auto it = m_pendingTasks.find(taskId);
        if (it != m_pendingTasks.end()) {
            freeSlot(it->second.flagOffset);
            m_pendingTasks.erase(it);
        }
    }
    
    return outCompleted.size();
}

size_t CompletionTracker::pollCompletions(
    GpuTaskType type, 
    std::vector<CompletedTask>& outCompleted
) {
    std::vector<CompletedTask> allCompleted;
    pollCompletions(allCompleted);
    
    outCompleted.clear();
    for (const auto& task : allCompleted) {
        if (task.type == type) {
            outCompleted.push_back(task);
        }
    }
    
    return outCompleted.size();
}

void CompletionTracker::setCompletionCallback(
    GpuTaskType type, 
    CompletionCallback callback
) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_callbacks[type] = std::move(callback);
}

// ============================================================================
// Buffer 访问
// ============================================================================

VkBuffer CompletionTracker::getCompletionBuffer() const {
    return m_completionBuffer.buffer;
}

VkDeviceSize CompletionTracker::getBufferSize() const {
    return m_completionBuffer.size;
}

// ============================================================================
// 状态查询
// ============================================================================

size_t CompletionTracker::getPendingCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pendingTasks.size();
}

size_t CompletionTracker::getPendingCount(GpuTaskType type) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t count = 0;
    for (const auto& [taskId, task] : m_pendingTasks) {
        if (task.type == type) {
            ++count;
        }
    }
    return count;
}

bool CompletionTracker::hasAvailableSlots(uint32_t count) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    uint32_t available = 0;
    for (bool inUse : m_slotInUse) {
        if (!inUse) {
            ++available;
            if (available >= count) {
                return true;
            }
        }
    }
    return false;
}

// ============================================================================
// 内部方法
// ============================================================================

uint32_t CompletionTracker::allocateSlot() {
    // 从上次分配位置开始查找
    for (uint32_t i = 0; i < m_config.maxConcurrentTasks; ++i) {
        uint32_t idx = (m_nextSlotIndex + i) % m_config.maxConcurrentTasks;
        if (!m_slotInUse[idx]) {
            m_slotInUse[idx] = true;
            m_nextSlotIndex = (idx + 1) % m_config.maxConcurrentTasks;
            return idx;
        }
    }
    return UINT32_MAX;
}

uint32_t CompletionTracker::allocateSlots(uint32_t count) {
    if (count == 0) return UINT32_MAX;
    
    // 寻找连续的空闲槽位
    uint32_t consecutiveCount = 0;
    uint32_t startIndex = 0;
    
    for (uint32_t i = 0; i < m_config.maxConcurrentTasks; ++i) {
        if (!m_slotInUse[i]) {
            if (consecutiveCount == 0) {
                startIndex = i;
            }
            ++consecutiveCount;
            if (consecutiveCount >= count) {
                // 找到足够的连续槽位
                for (uint32_t j = 0; j < count; ++j) {
                    m_slotInUse[startIndex + j] = true;
                }
                m_nextSlotIndex = (startIndex + count) % m_config.maxConcurrentTasks;
                return startIndex;
            }
        } else {
            consecutiveCount = 0;
        }
    }
    
    return UINT32_MAX;
}

void CompletionTracker::freeSlot(uint32_t slotIndex) {
    if (slotIndex < m_slotInUse.size()) {
        m_slotInUse[slotIndex] = false;
        m_mappedFlags[slotIndex] = 0;
    }
}

uint64_t CompletionTracker::getCurrentTimeNs() const {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(
        steady_clock::now().time_since_epoch()
    ).count();
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
