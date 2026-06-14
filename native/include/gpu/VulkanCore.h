/**
 * @file VulkanCore.h
 * @brief Vulkan 基础设施 - 实例、设备、队列管理
 * 
 * VulkanCore 是 GPU 模块的基础，负责：
 * 1. Vulkan 实例创建与验证层配置
 * 2. 物理设备选择（优先独显）
 * 3. 逻辑设备与 Compute 队列创建
 * 4. DebugUtils 对象命名与错误回调
 */

#pragma once

#include "GpuCommon.h"

#ifdef CRUST_USE_VULKAN

#include <mutex>
#include <atomic>

namespace crust {
namespace gpu {

// ============================================================================
// 设备信息结构体
// ============================================================================

/**
 * @brief GPU 设备能力信息
 */
struct DeviceCapabilities {
    // 基本信息
    std::string deviceName;             // 设备名称
    uint32_t vendorId;                  // 厂商 ID (NVIDIA=0x10DE, AMD=0x1002, Intel=0x8086)
    uint32_t deviceId;                  // 设备 ID
    VkPhysicalDeviceType deviceType;    // 设备类型 (独显/集显/CPU)
    
    // 显存信息
    VkDeviceSize totalDeviceMemory;     // 总显存 (字节)
    VkDeviceSize totalHostVisibleMemory;// Host 可见内存
    
    // Compute 能力
    uint32_t maxComputeWorkGroupCount[3];    // 最大工作组数量
    uint32_t maxComputeWorkGroupSize[3];     // 最大工作组大小
    uint32_t maxComputeWorkGroupInvocations; // 单工作组最大调用数
    uint32_t maxComputeSharedMemorySize;     // 共享内存大小
    
    // 特性支持
    bool supportsTimelineSemaphores;    // Timeline Semaphore 支持
    bool supportsDescriptorIndexing;    // 描述符索引支持
    bool supportsPushDescriptors;       // Push Descriptor 支持
    
    // DMA / 传输优化能力
    bool hasDedicatedTransferQueue;     // 是否有专用 Transfer Queue
    bool supportsReBAR;                 // 是否支持 Resizable BAR (DEVICE_LOCAL + HOST_VISIBLE 大块内存)
    VkDeviceSize rebarBudget;           // ReBAR 可用预算 (字节), 0 表示不支持

    bool isUMA;                      // 是否统一内存架构 (如集显/Apple M 系列)
    
    // Subgroup 信息 (用于优化)
    uint32_t subgroupSize;              // Subgroup 大小 (32 for NVIDIA, 64 for AMD)
    VkSubgroupFeatureFlags subgroupFeatures; // Subgroup 特性
};

/**
 * @brief 队列家族索引
 */
struct QueueFamilyIndices {
    std::optional<uint32_t> computeFamily;  // Compute 队列家族
    std::optional<uint32_t> transferFamily; // Transfer 队列家族 (可选，用于异步传输)
    
    bool isComplete() const {
        return computeFamily.has_value();
    }
};

// ============================================================================
// 调试回调类型
// ============================================================================

/**
 * @brief 调试消息级别
 */
enum class DebugLevel : int32_t {
    Verbose = 0,    // 详细信息
    Info = 1,       // 一般信息
    Warning = 2,    // 警告
    Error = 3       // 错误
};

/**
 * @brief 调试消息回调函数类型
 * @param level 消息级别
 * @param message 消息内容
 */
using DebugCallback = std::function<void(DebugLevel level, const std::string& message)>;

// ============================================================================
// VulkanCore 类声明
// ============================================================================

/**
 * @brief Vulkan 核心管理类
 * 
 * 单例模式，管理 Vulkan 实例和设备的生命周期。
 * 线程安全：初始化/销毁需要外部同步，其他操作线程安全。
 */
class VulkanCore {
public:
    /**
     * @brief 获取单例实例
     */
    static VulkanCore& instance();
    
    /**
     * @brief 初始化 Vulkan 系统
     * @param config 配置参数
     * @return 操作结果
     */
    GpuResult initialize(const GpuConfig& config = GpuConfig{});
    
    /**
     * @brief 关闭 Vulkan 系统并释放资源
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized.load(std::memory_order_acquire); }
    
    // ========================================================================
    // 设备访问
    // ========================================================================
    
    /**
     * @brief 获取 Vulkan 实例
     */
    VkInstance getInstance() const { return m_instance; }
    
    /**
     * @brief 获取物理设备
     */
    VkPhysicalDevice getPhysicalDevice() const { return m_physicalDevice; }
    
    /**
     * @brief 获取逻辑设备
     */
    VkDevice getDevice() const { return m_device; }
    
    /**
     * @brief 获取 Compute 队列
     */
    VkQueue getComputeQueue() const { return m_computeQueue; }
    
    /**
     * @brief 获取第二个 Compute 队列 (用于并行 dispatch)
     * @return Compute Queue 2, 单队列时返回 VK_NULL_HANDLE
     */
    VkQueue getComputeQueue2() const { return m_computeQueue2; }
    
    /**
     * @brief 是否有第二个 Compute 队列可用
     */
    bool hasComputeQueue2() const { return m_computeQueue2 != VK_NULL_HANDLE; }
    
    /**
     * @brief 获取 Transfer 队列 (可选, 用于异步 DMA 拷贝)
     * @return Transfer Queue, 不支持时返回 VK_NULL_HANDLE
     */
    VkQueue getTransferQueue() const { return m_transferQueue; }
    
    /**
     * @brief 是否有专用 Transfer Queue
     */
    bool hasTransferQueue() const { return m_transferQueue != VK_NULL_HANDLE; }
    
    /**
     * @brief 获取队列家族索引
     */
    const QueueFamilyIndices& getQueueFamilyIndices() const { return m_queueFamilyIndices; }
    
    /**
     * @brief 获取设备能力信息
     */
    const DeviceCapabilities& getDeviceCapabilities() const { return m_capabilities; }
    
    /**
     * @brief 获取 VMA 分配器
     */
    VmaAllocator getVmaAllocator() const { return m_vmaAllocator; }
    
    // ========================================================================
    // 调试功能
    // ========================================================================
    
    /**
     * @brief 设置调试消息回调
     * @param callback 回调函数
     */
    void setDebugCallback(DebugCallback callback);
    
    /**
     * @brief 设置 Vulkan 对象的调试名称
     * @param objectType 对象类型
     * @param objectHandle 对象句柄
     * @param name 名称
     */
    void setObjectName(VkObjectType objectType, uint64_t objectHandle, const char* name);
    
    /**
     * @brief 设置 Buffer 的调试名称
     */
    void setBufferName(VkBuffer buffer, const char* name) {
        setObjectName(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(buffer), name);
    }
    
    /**
     * @brief 设置 Pipeline 的调试名称
     */
    void setPipelineName(VkPipeline pipeline, const char* name) {
        setObjectName(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(pipeline), name);
    }
    
    /**
     * @brief 设置 DescriptorSet 的调试名称
     */
    void setDescriptorSetName(VkDescriptorSet set, const char* name) {
        setObjectName(VK_OBJECT_TYPE_DESCRIPTOR_SET, reinterpret_cast<uint64_t>(set), name);
    }
    
    // ========================================================================
    // 命令池管理
    // ========================================================================
    
    /**
     * @brief 创建 Compute 命令池
     * @param flags 命令池标志
     * @param outPool 输出命令池
     * @return 操作结果
     */
    GpuResult createComputeCommandPool(VkCommandPoolCreateFlags flags, VkCommandPool* outPool);
    
    /**
     * @brief 销毁命令池
     */
    void destroyCommandPool(VkCommandPool pool);
    
    // ========================================================================
    // 同步原语
    // ========================================================================
    
    /**
     * @brief 创建 Timeline Semaphore
     * @param initialValue 初始值
     * @param outSemaphore 输出信号量
     * @return 操作结果
     */
    GpuResult createTimelineSemaphore(uint64_t initialValue, VkSemaphore* outSemaphore);
    
    /**
     * @brief 创建 Fence
     * @param signaled 是否初始已触发
     * @param outFence 输出 Fence
     * @return 操作结果
     */
    GpuResult createFence(bool signaled, VkFence* outFence);
    
    /**
     * @brief 等待 Fence
     * @param fence Fence 句柄
     * @param timeoutNs 超时时间（纳秒），UINT64_MAX 表示无限等待
     * @return 操作结果
     */
    GpuResult waitForFence(VkFence fence, uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 重置 Fence
     */
    GpuResult resetFence(VkFence fence);
    
    /**
     * @brief 等待 Timeline Semaphore 达到指定值
     * @param semaphore 信号量
     * @param value 目标值
     * @param timeoutNs 超时时间
     * @return 操作结果
     */
    GpuResult waitSemaphoreValue(VkSemaphore semaphore, uint64_t value, uint64_t timeoutNs = UINT64_MAX);
    
    /**
     * @brief 发送 Timeline Semaphore 信号
     * @param semaphore 信号量
     * @param value 信号值
     * @return 操作结果
     */
    GpuResult signalSemaphoreValue(VkSemaphore semaphore, uint64_t value);
    
    /**
     * @brief 销毁信号量
     */
    void destroySemaphore(VkSemaphore semaphore);
    
    /**
     * @brief 销毁 Fence
     */
    void destroyFence(VkFence fence);

private:
    VulkanCore() = default;
    ~VulkanCore();
    
    // 禁止拷贝和移动
    VulkanCore(const VulkanCore&) = delete;
    VulkanCore& operator=(const VulkanCore&) = delete;
    VulkanCore(VulkanCore&&) = delete;
    VulkanCore& operator=(VulkanCore&&) = delete;
    
    // 内部方法
    GpuResult initializeVolk();
    GpuResult createInstance(bool enableValidation);
    GpuResult setupDebugMessenger();
    GpuResult selectPhysicalDevice(bool preferDiscrete);
    GpuResult createLogicalDevice();
    GpuResult createVmaAllocator();
    void queryDeviceCapabilities();
    QueueFamilyIndices findQueueFamilies(VkPhysicalDevice device);
    int32_t rateDevice(VkPhysicalDevice device, bool preferDiscrete);
    
    // 静态调试回调
    static VKAPI_ATTR VkBool32 VKAPI_CALL debugCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
        VkDebugUtilsMessageTypeFlagsEXT messageType,
        const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
        void* pUserData);
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    std::atomic<bool> m_initialized{false};     // 初始化状态
    GpuConfig m_config;                          // 配置
    
    // Vulkan 核心对象
    VkInstance m_instance = VK_NULL_HANDLE;
    VkPhysicalDevice m_physicalDevice = VK_NULL_HANDLE;
    VkDevice m_device = VK_NULL_HANDLE;
    VkQueue m_computeQueue = VK_NULL_HANDLE;
    VkQueue m_computeQueue2 = VK_NULL_HANDLE;   // 可选: 并行 dispatch
    VkQueue m_transferQueue = VK_NULL_HANDLE;   // 可选
    VkDebugUtilsMessengerEXT m_debugMessenger = VK_NULL_HANDLE;
    
    // VMA 分配器
    VmaAllocator m_vmaAllocator = VK_NULL_HANDLE;
    
    // 队列信息
    QueueFamilyIndices m_queueFamilyIndices;
    
    // 设备能力
    DeviceCapabilities m_capabilities;
    
    // 调试回调
    DebugCallback m_debugCallback;
    std::mutex m_debugCallbackMutex;
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
