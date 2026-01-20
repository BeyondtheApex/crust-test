/**
 * @file RingBufferManager.h
 * @brief Ring Buffer 管理器 - GPU 异步输出的多 Buffer 轮转
 * 
 * RingBufferManager 实现：
 * 1. N 个 Buffer 轮转策略 (默认 3 个)
 * 2. Host Visible 持久映射，零拷贝读取
 * 3. Timeline Semaphore 追踪每个 Buffer 的完成状态
 * 
 * 使用场景：
 * - VE 预计算输出: 粗粒度存在性 Bitmask
 * - Section 生成输出: 方块数据 + Biome 数据
 */

#pragma once

#include "GpuCommon.h"
#include "ResourceSystem.h"

#ifdef CRUST_USE_VULKAN

#include <vector>
#include <queue>
#include <atomic>
#include <mutex>
#include <optional>

namespace crust {
namespace gpu {

// ============================================================================
// Ring Buffer 配置
// ============================================================================

/**
 * @brief Ring Buffer 配置
 */
struct RingBufferConfig {
    uint32_t ringSize = 3;              // 轮转的 Buffer 数量
    VkDeviceSize bufferSize = 0;        // 每个 Buffer 的大小
    BufferUsage usage = BufferUsage::StorageBuffer | BufferUsage::HostVisible;
    const char* debugName = nullptr;    // 调试名称
};

// ============================================================================
// Ring Buffer 槽位
// ============================================================================

/**
 * @brief 单个 Ring Buffer 槽位
 */
struct RingBufferSlot {
    GpuBuffer buffer;                   // Vulkan Buffer
    void* mappedPtr = nullptr;          // 持久映射指针
    uint64_t submittedTimeline = 0;     // 提交时的 Timeline 值
    bool inUse = false;                 // 是否正在被 GPU 使用
    
    bool isReady() const { return !inUse; }
};

// ============================================================================
// Ring Buffer 批次信息
// ============================================================================

/**
 * @brief 批次提交信息
 * 
 * 用于追踪每次提交的任务信息
 */
struct RingBatchInfo {
    uint64_t batchId;                   // 唯一批次 ID
    uint32_t slotIndex;                 // 使用的槽位索引
    uint64_t timelineValue;             // 关联的 Timeline Semaphore 值
    VkDeviceSize dataOffset;            // 数据在 Buffer 中的偏移
    VkDeviceSize dataSize;              // 数据大小
};

// ============================================================================
// Ring Buffer 管理器
// ============================================================================

/**
 * @brief Ring Buffer 管理器
 * 
 * 管理一组轮转的 GPU Buffer，用于 GPU 异步输出。
 * 
 * 使用流程：
 * 1. acquireSlot() - 获取下一个可用槽位
 * 2. GPU 写入数据到槽位的 Buffer
 * 3. submitSlot() - 标记槽位已提交，记录 Timeline 值
 * 4. pollCompletions() - 轮询完成的批次
 * 5. releaseSlot() - 处理完成后释放槽位
 */
class RingBufferManager {
public:
    RingBufferManager() = default;
    ~RingBufferManager();
    
    // 禁止拷贝
    RingBufferManager(const RingBufferManager&) = delete;
    RingBufferManager& operator=(const RingBufferManager&) = delete;
    
    /**
     * @brief 初始化 Ring Buffer 管理器
     * @param config 配置
     * @return 操作结果
     */
    GpuResult initialize(const RingBufferConfig& config);
    
    /**
     * @brief 关闭并释放资源
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    // ========================================================================
    // 槽位管理
    // ========================================================================
    
    /**
     * @brief 获取下一个可用槽位
     * 
     * 如果所有槽位都在使用中，返回 nullopt。
     * 调用者应该稍后重试或等待完成。
     * 
     * @return 可用槽位的索引，或 nullopt
     */
    std::optional<uint32_t> acquireSlot();
    
    /**
     * @brief 获取槽位 (阻塞版本)
     * 
     * 如果没有可用槽位，会等待直到有槽位释放。
     * 
     * @param timelineSemaphore 用于等待的 Timeline Semaphore
     * @param timeoutNs 超时时间 (纳秒)
     * @return 槽位索引，超时返回 nullopt
     */
    std::optional<uint32_t> acquireSlotBlocking(
        VkSemaphore timelineSemaphore, 
        uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 提交槽位
     * 
     * 标记槽位已被 GPU 命令使用，记录 Timeline 值。
     * 
     * @param slotIndex 槽位索引
     * @param timelineValue 提交时的 Timeline Semaphore 值
     * @return 批次 ID
     */
    uint64_t submitSlot(uint32_t slotIndex, uint64_t timelineValue);
    
    /**
     * @brief 更新槽位完成状态
     * 
     * 根据 Timeline Semaphore 当前值，标记已完成的槽位。
     * 
     * @param currentTimelineValue Timeline Semaphore 当前值
     * @return 新完成的批次数量
     */
    size_t updateCompletions(uint64_t currentTimelineValue);
    
    /**
     * @brief 释放槽位
     * 
     * 处理完成后调用，使槽位可以被重新使用。
     * 
     * @param slotIndex 槽位索引
     */
    void releaseSlot(uint32_t slotIndex);
    
    // ========================================================================
    // 数据访问
    // ========================================================================
    
    /**
     * @brief 获取槽位的 Buffer
     */
    VkBuffer getBuffer(uint32_t slotIndex) const;
    
    /**
     * @brief 获取槽位的映射指针
     */
    void* getMappedPtr(uint32_t slotIndex) const;
    
    /**
     * @brief 获取槽位的映射指针 (带偏移)
     */
    void* getMappedPtr(uint32_t slotIndex, VkDeviceSize offset) const;
    
    /**
     * @brief 获取每个 Buffer 的大小
     */
    VkDeviceSize getBufferSize() const { return m_config.bufferSize; }
    
    /**
     * @brief 获取 Ring 大小
     */
    uint32_t getRingSize() const { return m_config.ringSize; }
    
    // ========================================================================
    // 批次追踪
    // ========================================================================
    
    /**
     * @brief 获取待处理的批次数量
     */
    size_t getPendingBatchCount() const;
    
    /**
     * @brief 获取已完成但未释放的批次列表
     */
    std::vector<RingBatchInfo> getCompletedBatches() const;
    
    /**
     * @brief 根据批次 ID 获取批次信息
     */
    std::optional<RingBatchInfo> getBatchInfo(uint64_t batchId) const;
    
private:
    bool m_initialized = false;
    RingBufferConfig m_config;
    
    std::vector<RingBufferSlot> m_slots;            // 槽位数组
    std::queue<RingBatchInfo> m_pendingBatches;     // 待完成批次队列
    std::vector<RingBatchInfo> m_completedBatches;  // 已完成批次列表
    
    std::atomic<uint64_t> m_nextBatchId{1};         // 下一个批次 ID
    uint32_t m_nextSlotIndex = 0;                   // 下一个尝试获取的槽位
    
    mutable std::mutex m_mutex;                     // 保护并发访问
    
    // 内部方法
    GpuResult createSlots();
    void destroySlots();
    uint32_t findAvailableSlot() const;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
