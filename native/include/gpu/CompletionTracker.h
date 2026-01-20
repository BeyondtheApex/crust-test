/**
 * @file CompletionTracker.h
 * @brief 完成标记追踪器 - 管理 GPU 任务完成状态的轮询
 * 
 * CompletionTracker 负责：
 * 1. 管理 GPU 端写入的完成标记 Buffer
 * 2. 每 tick 轮询完成状态 (非阻塞)
 * 3. 触发回调通知 Java 端
 * 
 * 设计原则：
 * - 零阻塞：CPU 永不等待 GPU
 * - 批量轮询：一次检查多个任务
 * - 低开销：使用 Host Visible Buffer 直接读取
 */

#pragma once

#include "GpuCommon.h"
#include "ResourceSystem.h"

#ifdef CRUST_USE_VULKAN

#include <vector>
#include <queue>
#include <functional>
#include <unordered_map>
#include <atomic>
#include <mutex>

namespace crust {
namespace gpu {

// ============================================================================
// 任务类型
// ============================================================================

/**
 * @brief GPU 任务类型
 */
enum class GpuTaskType : uint8_t {
    VE_PRECOMPUTE = 0,      // VE 预计算
    SECTION_GENERATE = 1,   // Section 生成
    BIOME_COMPUTE = 2,      // Biome 计算
};

// ============================================================================
// 任务信息
// ============================================================================

/**
 * @brief 追踪的任务信息
 */
struct TrackedTask {
    uint64_t taskId;            // 唯一任务 ID
    GpuTaskType type;           // 任务类型
    uint32_t flagOffset;        // 完成标记在 Buffer 中的偏移 (in uint32_t)
    uint64_t submitTime;        // 提交时间戳 (用于超时检测)
    uint64_t userData;          // 用户数据 (如 batch ID)
};

/**
 * @brief 完成的任务结果
 */
struct CompletedTask {
    uint64_t taskId;
    GpuTaskType type;
    uint64_t userData;
    uint32_t resultFlags;       // GPU 写入的结果标记
    uint64_t completionTime;    // 完成时间戳
};

// ============================================================================
// 完成追踪器配置
// ============================================================================

/**
 * @brief 追踪器配置
 */
struct CompletionTrackerConfig {
    uint32_t maxConcurrentTasks = 256;  // 最大并发任务数
    uint64_t timeoutNs = 5000000000;    // 超时时间 (5秒)
    bool enableTimeoutDetection = true; // 是否启用超时检测
};

// ============================================================================
// 完成追踪器
// ============================================================================

/**
 * @brief 完成标记追踪器
 * 
 * 使用 Host Visible Buffer 存储 GPU 写入的完成标记。
 * 每个任务占用一个 uint32_t 槽位：
 * - 0: 未完成
 * - 非0: 已完成 (值可携带附加信息)
 * 
 * 使用流程：
 * 1. registerTask() - 注册新任务，获取标记槽位
 * 2. GPU Shader 写入完成标记到 Buffer
 * 3. pollCompletions() - 每 tick 轮询
 * 4. 处理完成的任务
 */
class CompletionTracker {
public:
    // 回调类型
    using CompletionCallback = std::function<void(const CompletedTask&)>;
    
    CompletionTracker() = default;
    ~CompletionTracker();
    
    // 禁止拷贝
    CompletionTracker(const CompletionTracker&) = delete;
    CompletionTracker& operator=(const CompletionTracker&) = delete;
    
    /**
     * @brief 初始化追踪器
     * @param config 配置
     * @return 操作结果
     */
    GpuResult initialize(const CompletionTrackerConfig& config = {});
    
    /**
     * @brief 关闭并释放资源
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    // ========================================================================
    // 任务注册
    // ========================================================================
    
    /**
     * @brief 注册新任务
     * 
     * @param type 任务类型
     * @param userData 用户数据
     * @return 任务 ID 和标记槽位索引 (pair)
     */
    std::pair<uint64_t, uint32_t> registerTask(GpuTaskType type, uint64_t userData = 0);
    
    /**
     * @brief 批量注册任务
     * 
     * @param type 任务类型
     * @param count 任务数量
     * @param userDataArray 用户数据数组 (可选)
     * @return 第一个任务 ID 和第一个槽位索引
     */
    std::pair<uint64_t, uint32_t> registerTasks(
        GpuTaskType type, 
        uint32_t count,
        const uint64_t* userDataArray = nullptr);
    
    // ========================================================================
    // 完成轮询
    // ========================================================================
    
    /**
     * @brief 轮询完成的任务 (非阻塞)
     * 
     * 检查所有待处理任务的完成标记，返回已完成的任务列表。
     * 
     * @param outCompleted 输出已完成任务列表
     * @return 完成的任务数量
     */
    size_t pollCompletions(std::vector<CompletedTask>& outCompleted);
    
    /**
     * @brief 轮询指定类型的完成任务
     * 
     * @param type 任务类型
     * @param outCompleted 输出已完成任务列表
     * @return 完成的任务数量
     */
    size_t pollCompletions(GpuTaskType type, std::vector<CompletedTask>& outCompleted);
    
    /**
     * @brief 设置完成回调
     * 
     * @param type 任务类型
     * @param callback 回调函数
     */
    void setCompletionCallback(GpuTaskType type, CompletionCallback callback);
    
    // ========================================================================
    // Buffer 访问 (供 Shader 绑定)
    // ========================================================================
    
    /**
     * @brief 获取完成标记 Buffer
     */
    VkBuffer getCompletionBuffer() const;
    
    /**
     * @brief 获取 Buffer 大小
     */
    VkDeviceSize getBufferSize() const;
    
    /**
     * @brief 获取指定槽位的 Buffer 偏移 (字节)
     */
    VkDeviceSize getSlotOffset(uint32_t slotIndex) const {
        return slotIndex * sizeof(uint32_t);
    }
    
    // ========================================================================
    // 状态查询
    // ========================================================================
    
    /**
     * @brief 获取待处理任务数量
     */
    size_t getPendingCount() const;
    
    /**
     * @brief 获取指定类型的待处理任务数量
     */
    size_t getPendingCount(GpuTaskType type) const;
    
    /**
     * @brief 检查是否有空闲槽位
     */
    bool hasAvailableSlots(uint32_t count = 1) const;
    
    /**
     * @brief 重置所有任务 (丢弃待处理)
     */
    void reset();
    
private:
    bool m_initialized = false;
    CompletionTrackerConfig m_config;
    
    // 完成标记 Buffer (Host Visible)
    GpuBuffer m_completionBuffer;
    uint32_t* m_mappedFlags = nullptr;
    
    // 槽位管理
    std::vector<bool> m_slotInUse;          // 槽位使用状态
    uint32_t m_nextSlotIndex = 0;           // 下一个分配的槽位
    
    // 任务追踪
    std::unordered_map<uint64_t, TrackedTask> m_pendingTasks;
    std::atomic<uint64_t> m_nextTaskId{1};
    
    // 回调
    std::unordered_map<GpuTaskType, CompletionCallback> m_callbacks;
    
    mutable std::mutex m_mutex;
    
    // 内部方法
    uint32_t allocateSlot();
    uint32_t allocateSlots(uint32_t count);
    void freeSlot(uint32_t slotIndex);
    uint64_t getCurrentTimeNs() const;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
