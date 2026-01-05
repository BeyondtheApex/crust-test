/**
 * @file SyncBridge.h
 * @brief 同步桥 - Java/GPU 异步同步
 * 
 * SyncBridge 负责：
 * 1. Timeline Semaphore 封装
 * 2. Frame 资源轮转管理
 * 3. Java FFM 回调通知
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"
#include "ResourceSystem.h"
#include "ComputeEngine.h"

#ifdef CRUST_USE_VULKAN

#include <vector>
#include <queue>
#include <functional>
#include <atomic>

namespace crust {
namespace gpu {

// ============================================================================
// Timeline Semaphore 封装
// ============================================================================

/**
 * @brief Timeline Semaphore 封装类
 * 
 * 使用 64 位整数进行同步，比传统 Fence 更高效。
 * 适合用于 Section 生成的异步通知。
 */
class TimelineSemaphoreWrapper {
public:
    TimelineSemaphoreWrapper() = default;
    ~TimelineSemaphoreWrapper();
    
    /**
     * @brief 初始化 Timeline Semaphore
     * @param initialValue 初始值
     * @return 操作结果
     */
    GpuResult initialize(uint64_t initialValue = 0);
    
    /**
     * @brief 获取当前值
     */
    uint64_t getCurrentValue() const;
    
    /**
     * @brief 等待达到指定值
     * @param value 目标值
     * @param timeoutNs 超时时间
     * @return 操作结果
     */
    GpuResult wait(uint64_t value, uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 发送信号（从 CPU）
     * @param value 信号值
     * @return 操作结果
     */
    GpuResult signal(uint64_t value);
    
    /**
     * @brief 获取下一个可用值并递增
     */
    uint64_t nextValue();
    
    /**
     * @brief 获取 Vulkan 句柄
     */
    VkSemaphore getHandle() const { return m_semaphore; }
    
    /**
     * @brief 关闭
     */
    void shutdown();
    
private:
    VkSemaphore m_semaphore = VK_NULL_HANDLE;
    std::atomic<uint64_t> m_counter{0};
};

// ============================================================================
// Frame 上下文
// ============================================================================

/**
 * @brief 帧资源
 * 
 * 每帧独立的命令缓冲区和同步对象。
 */
struct FrameResources {
    VkCommandPool commandPool = VK_NULL_HANDLE;
    VkCommandBuffer commandBuffer = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    uint64_t frameNumber = 0;
    bool inUse = false;
};

/**
 * @brief 帧上下文管理器
 * 
 * 管理多帧资源轮转，实现 "Frames in Flight"。
 */
class FrameContext {
public:
    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = 3;
    
    FrameContext() = default;
    ~FrameContext();
    
    /**
     * @brief 初始化帧上下文
     * @param frameCount 帧数量（1-3）
     * @return 操作结果
     */
    GpuResult initialize(uint32_t frameCount = 2);
    
    /**
     * @brief 获取当前帧资源
     * @return 当前帧资源指针
     */
    FrameResources* getCurrentFrame();
    
    /**
     * @brief 开始新帧
     * @return 操作结果
     */
    GpuResult beginFrame();
    
    /**
     * @brief 结束当前帧
     * @return 操作结果
     */
    GpuResult endFrame();
    
    /**
     * @brief 等待所有帧完成
     */
    void waitAll();
    
    /**
     * @brief 获取当前帧索引
     */
    uint32_t getCurrentFrameIndex() const { return m_currentFrame; }
    
    /**
     * @brief 获取帧号
     */
    uint64_t getFrameNumber() const { return m_frameNumber; }
    
    /**
     * @brief 关闭
     */
    void shutdown();
    
private:
    std::vector<FrameResources> m_frames;
    uint32_t m_frameCount = 0;
    uint32_t m_currentFrame = 0;
    uint64_t m_frameNumber = 0;
};

// ============================================================================
// 计算请求
// ============================================================================

/**
 * @brief Section 计算请求
 */
struct SectionComputeRequest {
    int32_t sectionX;
    int32_t sectionY;
    int32_t sectionZ;
    uint64_t requestId;             // 请求 ID（用于回调）
    GpuBuffer* outputBuffer;        // 输出 Buffer
};

/**
 * @brief 计算完成回调
 */
using ComputeCompleteCallback = std::function<void(uint64_t requestId, GpuResult result)>;

// ============================================================================
// SyncBridge 主类
// ============================================================================

/**
 * @brief 同步桥
 * 
 * 协调 Java FFM 层和 GPU 计算的同步。
 */
class SyncBridge {
public:
    /**
     * @brief 获取单例实例
     */
    static SyncBridge& instance();
    
    /**
     * @brief 初始化同步桥
     * @param frameCount 帧数量
     * @return 操作结果
     */
    GpuResult initialize(uint32_t frameCount = 2);
    
    /**
     * @brief 关闭同步桥
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    // ========================================================================
    // 帧管理
    // ========================================================================
    
    /**
     * @brief 获取帧上下文
     */
    FrameContext& getFrameContext() { return m_frameContext; }
    
    /**
     * @brief 开始新帧
     */
    GpuResult beginFrame();
    
    /**
     * @brief 结束当前帧
     */
    GpuResult endFrame();
    
    // ========================================================================
    // 同步原语
    // ========================================================================
    
    /**
     * @brief 获取 Timeline Semaphore
     */
    TimelineSemaphoreWrapper& getTimelineSemaphore() { return m_timelineSemaphore; }
    
    /**
     * @brief 提交并获取同步值
     * @param cmdBuffer 命令缓冲区
     * @param outSyncValue 输出同步值
     * @return 操作结果
     */
    GpuResult submitWithTimeline(VkCommandBuffer cmdBuffer, uint64_t* outSyncValue);
    
    /**
     * @brief 等待同步值
     * @param syncValue 同步值
     * @param timeoutNs 超时时间
     * @return 操作结果
     */
    GpuResult waitForValue(uint64_t syncValue, uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 检查是否完成（非阻塞）
     * @param syncValue 同步值
     * @return true 如果已完成
     */
    bool isComplete(uint64_t syncValue);
    
    // ========================================================================
    // 请求队列
    // ========================================================================
    
    /**
     * @brief 提交 Section 计算请求
     * @param request 请求
     * @param outSyncValue 输出同步值
     * @return 操作结果
     */
    GpuResult submitSectionRequest(const SectionComputeRequest& request, uint64_t* outSyncValue);
    
    /**
     * @brief 设置完成回调
     * @param callback 回调函数
     */
    void setCompleteCallback(ComputeCompleteCallback callback);
    
    /**
     * @brief 轮询完成状态并调用回调
     */
    void pollCompletions();

private:
    SyncBridge() = default;
    ~SyncBridge();
    
    SyncBridge(const SyncBridge&) = delete;
    SyncBridge& operator=(const SyncBridge&) = delete;
    
    bool m_initialized = false;
    
    FrameContext m_frameContext;
    TimelineSemaphoreWrapper m_timelineSemaphore;
    
    // 待处理的请求
    struct PendingRequest {
        uint64_t requestId;
        uint64_t syncValue;
    };
    std::queue<PendingRequest> m_pendingRequests;
    std::mutex m_pendingMutex;
    
    ComputeCompleteCallback m_completeCallback;
    std::mutex m_callbackMutex;
};

// ============================================================================
// C API（供 FFM 调用）
// ============================================================================

extern "C" {

/**
 * @brief 初始化 GPU 系统
 * @return 0 成功，非 0 失败
 */
int32_t crust_gpu_initialize();

/**
 * @brief 关闭 GPU 系统
 */
void crust_gpu_shutdown();

/**
 * @brief 检查 GPU 是否可用
 * @return 1 可用，0 不可用
 */
int32_t crust_gpu_is_available();

/**
 * @brief 获取 GPU 设备名称
 * @param buffer 输出缓冲区
 * @param bufferSize 缓冲区大小
 * @return 实际写入的字节数
 */
int32_t crust_gpu_get_device_name(char* buffer, int32_t bufferSize);

/**
 * @brief 提交 Section 计算请求
 * @param sectionX Section X
 * @param sectionY Section Y
 * @param sectionZ Section Z
 * @param outputPtr 输出指针（映射的 Buffer）
 * @return 同步值，负数表示失败
 */
int64_t crust_gpu_compute_section(int32_t sectionX, int32_t sectionY, int32_t sectionZ, void* outputPtr);

/**
 * @brief 等待计算完成
 * @param syncValue 同步值
 * @param timeoutMs 超时毫秒
 * @return 0 成功，非 0 失败/超时
 */
int32_t crust_gpu_wait(int64_t syncValue, int32_t timeoutMs);

/**
 * @brief 检查是否完成（非阻塞）
 * @param syncValue 同步值
 * @return 1 完成，0 未完成
 */
int32_t crust_gpu_is_complete(int64_t syncValue);

} // extern "C"

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
