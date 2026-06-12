/**
 * @file ComputeEngine.h
 * @brief 计算引擎 - 命令录制与调度
 * 
 * ComputeEngine 负责：
 * 1. 命令缓冲区录制
 * 2. Push Constants 管理
 * 3. Dispatch 批量处理
 * 4. 结果回读
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "PipelineSystem.h"

#ifdef CRUST_USE_VULKAN

#include <queue>
#include <functional>

namespace crust {
namespace gpu {

// ============================================================================
// Push Constants 相关
// ============================================================================

/**
 * @brief Section 计算的 Push Constants
 * 
 * 用于传递每个 Section 的坐标信息。
 * 大小必须是 4 的倍数，且不超过 128 字节（大多数 GPU 限制）。
 */
struct SectionPushConstants {
    int32_t sectionX;       // Section X 坐标
    int32_t sectionY;       // Section Y 坐标
    int32_t sectionZ;       // Section Z 坐标
    int32_t padding;        // 填充到 16 字节
};

static_assert(sizeof(SectionPushConstants) == 16, "SectionPushConstants must be 16 bytes");

// ============================================================================
// 计算任务
// ============================================================================

/**
 * @brief 计算任务状态
 */
enum class ComputeTaskState {
    Pending,        // 等待执行
    Recording,      // 正在录制
    Submitted,      // 已提交
    Completed,      // 已完成
    Failed          // 失败
};

/**
 * @brief 计算任务
 */
struct ComputeTask {
    uint64_t taskId = 0;                    // 任务 ID
    ComputeTaskState state = ComputeTaskState::Pending;
    
    VkPipeline pipeline = VK_NULL_HANDLE;   // 使用的 Pipeline
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    
    SectionPushConstants pushConstants;      // Push Constants
    
    uint32_t groupCountX = 1;               // 工作组数量 X
    uint32_t groupCountY = 1;               // 工作组数量 Y
    uint32_t groupCountZ = 1;               // 工作组数量 Z
    
    GpuBuffer* outputBuffer = nullptr;      // 输出 Buffer
    VkDeviceSize outputOffset = 0;          // 输出偏移
    VkDeviceSize outputSize = 0;            // 输出大小
};

/**
 * @brief 任务完成回调
 */
using TaskCompletionCallback = std::function<void(uint64_t taskId, GpuResult result)>;

// ============================================================================
// 命令录制器
// ============================================================================

/**
 * @brief 命令缓冲区录制器
 * 
 * 封装命令缓冲区的分配和录制。
 */
class CommandRecorder {
public:
    CommandRecorder() = default;
    ~CommandRecorder();
    
    /**
     * @brief 初始化录制器
     * @return 操作结果
     */
    GpuResult initialize();
    
    /**
     * @brief 开始录制
     * @return 操作结果
     */
    GpuResult begin();
    
    /**
     * @brief 结束录制
     * @return 操作结果
     */
    GpuResult end();
    
    /**
     * @brief 重置命令缓冲区
     * @return 操作结果
     */
    GpuResult reset();
    
    /**
     * @brief 绑定 Compute Pipeline
     */
    void bindPipeline(VkPipeline pipeline);
    
    /**
     * @brief 绑定描述符集
     */
    void bindDescriptorSet(VkPipelineLayout layout, VkDescriptorSet set);
    
    /**
     * @brief 推送常量
     */
    void pushConstants(VkPipelineLayout layout, uint32_t offset, uint32_t size, const void* data);
    
    /**
     * @brief 调度计算
     */
    void dispatch(uint32_t groupCountX, uint32_t groupCountY, uint32_t groupCountZ);
    
    /**
     * @brief 插入内存屏障
     */
    void memoryBarrier(VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                       VkAccessFlags srcAccess, VkAccessFlags dstAccess);
    
    /**
     * @brief 插入 Buffer 屏障
     */
    void bufferBarrier(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                       VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                       VkAccessFlags srcAccess, VkAccessFlags dstAccess);
    
    /**
     * @brief 获取命令缓冲区
     */
    VkCommandBuffer getCommandBuffer() const { return m_commandBuffer; }
    
    /**
     * @brief 关闭录制器
     */
    void shutdown();
    
private:
    VkCommandPool m_commandPool = VK_NULL_HANDLE;
    VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
    bool m_recording = false;
};

// ============================================================================
// 计算引擎主类
// ============================================================================

/**
 * @brief 计算引擎
 * 
 * 管理 GPU 计算任务的录制、提交和同步。
 */
class ComputeEngine {
public:
    /**
     * @brief 获取单例实例
     */
    static ComputeEngine& instance();
    
    /**
     * @brief 初始化计算引擎
     * @param maxConcurrentTasks 最大并发任务数
     * @return 操作结果
     */
    GpuResult initialize(uint32_t maxConcurrentTasks = 4);
    
    /**
     * @brief 关闭计算引擎
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    // ========================================================================
    // 任务管理
    // ========================================================================
    
    /**
     * @brief 创建计算任务
     * @param outTaskId 输出任务 ID
     * @return 操作结果
     */
    GpuResult createTask(uint64_t* outTaskId);
    
    /**
     * @brief 配置任务
     * @param taskId 任务 ID
     * @param pipeline Pipeline
     * @param layout Pipeline Layout
     * @param descriptorSet 描述符集
     * @return 操作结果
     */
    GpuResult configureTask(uint64_t taskId,
                            VkPipeline pipeline,
                            VkPipelineLayout layout,
                            VkDescriptorSet descriptorSet);
    
    /**
     * @brief 设置任务的 Push Constants
     * @param taskId 任务 ID
     * @param pushConstants Push Constants
     * @return 操作结果
     */
    GpuResult setTaskPushConstants(uint64_t taskId, const SectionPushConstants& pushConstants);
    
    /**
     * @brief 设置任务的工作组数量
     * @param taskId 任务 ID
     * @param groupCountX X 方向工作组数
     * @param groupCountY Y 方向工作组数
     * @param groupCountZ Z 方向工作组数
     * @return 操作结果
     */
    GpuResult setTaskDispatchSize(uint64_t taskId, 
                                   uint32_t groupCountX,
                                   uint32_t groupCountY = 1,
                                   uint32_t groupCountZ = 1);
    
    /**
     * @brief 设置任务输出
     * @param taskId 任务 ID
     * @param buffer 输出 Buffer
     * @param offset 偏移
     * @param size 大小
     * @return 操作结果
     */
    GpuResult setTaskOutput(uint64_t taskId,
                            GpuBuffer* buffer,
                            VkDeviceSize offset,
                            VkDeviceSize size);
    
    // ========================================================================
    // 执行
    // ========================================================================
    
    /**
     * @brief 提交单个任务
     * @param taskId 任务 ID
     * @param fence 可选的 Fence
     * @return 操作结果
     */
    GpuResult submitTask(uint64_t taskId, VkFence fence = VK_NULL_HANDLE);
    
    /**
     * @brief 批量提交任务
     * @param taskIds 任务 ID 数组
     * @param taskCount 任务数量
     * @param fence 可选的 Fence
     * @return 操作结果
     */
    GpuResult submitTasks(const uint64_t* taskIds, uint32_t taskCount, VkFence fence = VK_NULL_HANDLE);
    
    /**
     * @brief 等待任务完成
     * @param taskId 任务 ID
     * @param timeoutNs 超时时间（纳秒）
     * @return 操作结果
     */
    GpuResult waitForTask(uint64_t taskId, uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 释放任务
     * @param taskId 任务 ID
     */
    void releaseTask(uint64_t taskId);
    
    // ========================================================================
    // 便捷方法
    // ========================================================================
    
    /**
     * @brief 执行同步计算（阻塞直到完成）
     * @param pipeline Pipeline
     * @param layout Pipeline Layout
     * @param descriptorSet 描述符集
     * @param pushConstants Push Constants
     * @param groupCountX 工作组数量 X
     * @param groupCountY 工作组数量 Y
     * @param groupCountZ 工作组数量 Z
     * @return 操作结果
     */
    GpuResult executeSync(VkPipeline pipeline,
                          VkPipelineLayout layout,
                          VkDescriptorSet descriptorSet,
                          const SectionPushConstants& pushConstants,
                          uint32_t groupCountX,
                          uint32_t groupCountY = 1,
                          uint32_t groupCountZ = 1);
    
    /**
     * @brief 获取命令录制器
     */
    CommandRecorder& getCommandRecorder() { return m_recorder; }

private:
    ComputeEngine() = default;
    ~ComputeEngine();
    
    ComputeEngine(const ComputeEngine&) = delete;
    ComputeEngine& operator=(const ComputeEngine&) = delete;
    
    ComputeTask* findTask(uint64_t taskId);
    
    bool m_initialized = false;
    
    CommandRecorder m_recorder;
    VkFence m_syncFence = VK_NULL_HANDLE;       // 同步执行用的 Fence
    
    std::unordered_map<uint64_t, ComputeTask> m_tasks;
    std::mutex m_tasksMutex;
    uint64_t m_nextTaskId = 1;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
