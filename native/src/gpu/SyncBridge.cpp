/**
 * @file SyncBridge.cpp
 * @brief 同步桥实现 - Java/GPU 异步同步
 */

#include "gpu/SyncBridge.h"
#ifdef CRUST_USE_VULKAN

namespace crust {
namespace gpu {

// ============================================================================
// TimelineSemaphoreWrapper 实现
// ============================================================================

TimelineSemaphoreWrapper::~TimelineSemaphoreWrapper() {
    shutdown();
}

GpuResult TimelineSemaphoreWrapper::initialize(uint64_t initialValue) {
    auto& core = VulkanCore::instance();
    
    // 检查 Timeline Semaphore 支持
    if (!core.getDeviceCapabilities().supportsTimelineSemaphores) {
        GPU_LOG_ERROR("[TimelineSemaphore] 设备不支持 Timeline Semaphore");
        return GpuResult::ErrorNoSuitableDevice;
    }
    
    GpuResult result = core.createTimelineSemaphore(initialValue, &m_semaphore);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[TimelineSemaphore] 创建失败");
        return result;
    }
    
    m_counter.store(initialValue, std::memory_order_release);
    
    GPU_LOG_DEBUG("[TimelineSemaphore] 初始化成功，初始值: %s", initialValue);
    return GpuResult::Success;
}

uint64_t TimelineSemaphoreWrapper::getCurrentValue() const {
    return m_counter.load(std::memory_order_acquire);
}

GpuResult TimelineSemaphoreWrapper::wait(uint64_t value, uint64_t timeoutNs) {
    auto& core = VulkanCore::instance();
    return core.waitSemaphoreValue(m_semaphore, value, timeoutNs);
}

GpuResult TimelineSemaphoreWrapper::signal(uint64_t value) {
    auto& core = VulkanCore::instance();
    GpuResult result = core.signalSemaphoreValue(m_semaphore, value);
    if (result == GpuResult::Success) {
        m_counter.store(value, std::memory_order_release);
    }
    return result;
}

uint64_t TimelineSemaphoreWrapper::nextValue() {
    return m_counter.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void TimelineSemaphoreWrapper::shutdown() {
    if (m_semaphore != VK_NULL_HANDLE) {
        auto& core = VulkanCore::instance();
        core.destroySemaphore(m_semaphore);
        m_semaphore = VK_NULL_HANDLE;
    }
    m_counter.store(0, std::memory_order_release);
    GPU_LOG_DEBUG("[TimelineSemaphore] 已关闭");
}

// ============================================================================
// FrameContext 实现
// ============================================================================

FrameContext::~FrameContext() {
    shutdown();
}

GpuResult FrameContext::initialize(uint32_t frameCount) {
    if (frameCount == 0 || frameCount > MAX_FRAMES_IN_FLIGHT) {
        frameCount = 2;
    }
    
    auto& core = VulkanCore::instance();
    
    m_frames.resize(frameCount);
    m_frameCount = frameCount;
    
    for (uint32_t i = 0; i < frameCount; ++i) {
        // 创建命令池
        GpuResult result = core.createComputeCommandPool(
            VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
            &m_frames[i].commandPool);
        
        if (result != GpuResult::Success) {
            GPU_LOG_ERROR("[FrameContext] 创建命令池失败");
            shutdown();
            return result;
        }
        
        // 分配命令缓冲区
        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = m_frames[i].commandPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        
        VkResult vkResult = vkAllocateCommandBuffers(
            core.getDevice(), &allocInfo, &m_frames[i].commandBuffer);
        
        if (vkResult != VK_SUCCESS) {
            GPU_LOG_ERROR("[FrameContext] 分配命令缓冲区失败");
            shutdown();
            return GpuResult::ErrorCommandBufferFailed;
        }
        
        // 创建 Fence（初始已触发）
        result = core.createFence(true, &m_frames[i].fence);
        if (result != GpuResult::Success) {
            GPU_LOG_ERROR("[FrameContext] 创建 Fence 失败");
            shutdown();
            return result;
        }
        
        m_frames[i].inUse = false;
    }
    
    GPU_LOG_DEBUG("[FrameContext] 初始化完成，帧数: %zu", frameCount);
    return GpuResult::Success;
}

FrameResources* FrameContext::getCurrentFrame() {
    if (m_frames.empty()) {
        return nullptr;
    }
    return &m_frames[m_currentFrame];
}

GpuResult FrameContext::beginFrame() {
    auto& core = VulkanCore::instance();
    FrameResources& frame = m_frames[m_currentFrame];
    
    // 等待该帧的 Fence
    GpuResult result = core.waitForFence(frame.fence);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[FrameContext] 等待帧 Fence 失败");
        return result;
    }
    
    // 重置 Fence
    result = core.resetFence(frame.fence);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 重置命令缓冲区
    VkResult vkResult = vkResetCommandBuffer(frame.commandBuffer, 0);
    if (vkResult != VK_SUCCESS) {
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    frame.inUse = true;
    frame.frameNumber = m_frameNumber;
    
    return GpuResult::Success;
}

GpuResult FrameContext::endFrame() {
    FrameResources& frame = m_frames[m_currentFrame];
    frame.inUse = false;
    
    // 移动到下一帧
    m_currentFrame = (m_currentFrame + 1) % m_frameCount;
    m_frameNumber++;
    
    return GpuResult::Success;
}

void FrameContext::waitAll() {
    auto& core = VulkanCore::instance();
    
    for (auto& frame : m_frames) {
        if (frame.fence != VK_NULL_HANDLE) {
            core.waitForFence(frame.fence);
        }
    }
}

void FrameContext::shutdown() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    if (device == VK_NULL_HANDLE) {
        m_frames.clear();
        return;
    }
    
    // 等待所有帧完成
    waitAll();
    
    for (auto& frame : m_frames) {
        if (frame.fence != VK_NULL_HANDLE) {
            vkDestroyFence(device, frame.fence, nullptr);
        }
        if (frame.commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(device, frame.commandPool, nullptr);
        }
    }
    
    m_frames.clear();
    m_frameCount = 0;
    m_currentFrame = 0;
    
    GPU_LOG_DEBUG("[FrameContext] 已关闭");
}

// ============================================================================
// SyncBridge 实现
// ============================================================================

SyncBridge& SyncBridge::instance() {
    static SyncBridge s_instance;
    return s_instance;
}

SyncBridge::~SyncBridge() {
    if (m_initialized) {
        shutdown();
    }
}

GpuResult SyncBridge::initialize(uint32_t frameCount) {
    if (m_initialized) {
        return GpuResult::Success;
    }
    
    GPU_LOG_INFO("[SyncBridge] 开始初始化...");
    
    // 初始化帧上下文
    GpuResult result = m_frameContext.initialize(frameCount);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[SyncBridge] 帧上下文初始化失败");
        return result;
    }
    
    // 初始化 Timeline Semaphore
    result = m_timelineSemaphore.initialize(0);
    if (result != GpuResult::Success) {
        GPU_LOG_WARN("[SyncBridge] Timeline Semaphore 初始化失败，使用 Fence 模式");
        // 不是致命错误，可以使用 Fence 替代
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[SyncBridge] 初始化完成");
    return GpuResult::Success;
}

void SyncBridge::shutdown() {
    GPU_LOG_INFO("[SyncBridge] 开始关闭...");
    
    m_timelineSemaphore.shutdown();
    m_frameContext.shutdown();
    
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        while (!m_pendingRequests.empty()) {
            m_pendingRequests.pop();
        }
    }
    
    m_initialized = false;
    GPU_LOG_INFO("[SyncBridge] 已关闭");
}

GpuResult SyncBridge::beginFrame() {
    ResourceSystem::instance().resetFrame();
    return m_frameContext.beginFrame();
}

GpuResult SyncBridge::endFrame() {
    return m_frameContext.endFrame();
}

GpuResult SyncBridge::submitWithTimeline(VkCommandBuffer cmdBuffer, uint64_t* outSyncValue) {
    auto& core = VulkanCore::instance();
    
    uint64_t signalValue = m_timelineSemaphore.nextValue();
    
    VkTimelineSemaphoreSubmitInfo timelineInfo{};
    timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timelineInfo.signalSemaphoreValueCount = 1;
    timelineInfo.pSignalSemaphoreValues = &signalValue;
    
    VkSemaphore semaphore = m_timelineSemaphore.getHandle();
    
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.pNext = &timelineInfo;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmdBuffer;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &semaphore;
    
    VkResult result = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[SyncBridge] Timeline 提交失败: %d", static_cast<int>(result));
        return GpuResult::ErrorSubmitFailed;
    }
    
    *outSyncValue = signalValue;
    return GpuResult::Success;
}

GpuResult SyncBridge::waitForValue(uint64_t syncValue, uint64_t timeoutNs) {
    return m_timelineSemaphore.wait(syncValue, timeoutNs);
}

bool SyncBridge::isComplete(uint64_t syncValue) {
    // 使用 0 超时检查是否完成
    GpuResult result = m_timelineSemaphore.wait(syncValue, 0);
    return result == GpuResult::Success;
}

GpuResult SyncBridge::submitSectionRequest(const SectionComputeRequest& request, uint64_t* outSyncValue) {
    // TODO: 实现完整的 Section 计算提交
    // 这里需要与 DensityIR 编译器集成
    
    *outSyncValue = m_timelineSemaphore.nextValue();
    
    {
        std::lock_guard<std::mutex> lock(m_pendingMutex);
        m_pendingRequests.push({request.requestId, *outSyncValue});
    }
    
    return GpuResult::Success;
}

void SyncBridge::setCompleteCallback(ComputeCompleteCallback callback) {
    std::lock_guard<std::mutex> lock(m_callbackMutex);
    m_completeCallback = std::move(callback);
}

void SyncBridge::pollCompletions() {
    std::lock_guard<std::mutex> lock(m_pendingMutex);
    
    while (!m_pendingRequests.empty()) {
        const auto& req = m_pendingRequests.front();
        
        if (isComplete(req.syncValue)) {
            // 调用回调
            {
                std::lock_guard<std::mutex> cbLock(m_callbackMutex);
                if (m_completeCallback) {
                    m_completeCallback(req.requestId, GpuResult::Success);
                }
            }
            m_pendingRequests.pop();
        } else {
            break;  // 按顺序处理
        }
    }
}

// ============================================================================
// C API 实现
// ============================================================================

int32_t crust_gpu_initialize() {
    // 初始化 VulkanCore
    GpuResult result = VulkanCore::instance().initialize();
    if (result != GpuResult::Success) {
        return static_cast<int32_t>(result);
    }
    
    // 初始化 ResourceSystem
    result = ResourceSystem::instance().initialize();
    if (result != GpuResult::Success) {
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
    }
    
    // 初始化 PipelineSystem
    result = PipelineSystem::instance().initialize();
    if (result != GpuResult::Success) {
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
    }
    
    // 初始化 ComputeEngine
    result = ComputeEngine::instance().initialize();
    if (result != GpuResult::Success) {
        PipelineSystem::instance().shutdown();
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
    }
    
    // 初始化 SyncBridge
    result = SyncBridge::instance().initialize();
    if (result != GpuResult::Success) {
        ComputeEngine::instance().shutdown();
        PipelineSystem::instance().shutdown();
        ResourceSystem::instance().shutdown();
        VulkanCore::instance().shutdown();
        return static_cast<int32_t>(result);
    }
    
    return 0;
}

void crust_gpu_shutdown() {
    SyncBridge::instance().shutdown();
    ComputeEngine::instance().shutdown();
    PipelineSystem::instance().shutdown();
    ResourceSystem::instance().shutdown();
    VulkanCore::instance().shutdown();
}

int32_t crust_gpu_is_available() {
    return VulkanCore::instance().isInitialized() ? 1 : 0;
}

int32_t crust_gpu_get_device_name(char* buffer, int32_t bufferSize) {
    if (!VulkanCore::instance().isInitialized()) {
        return 0;
    }
    
    const auto& caps = VulkanCore::instance().getDeviceCapabilities();
    size_t len = caps.deviceName.length();
    
    if (buffer && bufferSize > 0) {
        size_t copyLen = (len < static_cast<size_t>(bufferSize - 1)) ? len : (bufferSize - 1);
        memcpy(buffer, caps.deviceName.c_str(), copyLen);
        buffer[copyLen] = '\0';
        return static_cast<int32_t>(copyLen);
    }
    
    return static_cast<int32_t>(len);
}

int64_t crust_gpu_compute_section(int32_t sectionX, int32_t sectionY, int32_t sectionZ, void* outputPtr) {
    // TODO: 实现完整的 Section 计算
    // 需要与 DensityIR 编译器集成
    return -1;
}

int32_t crust_gpu_wait(int64_t syncValue, int32_t timeoutMs) {
    if (syncValue < 0) {
        return -1;
    }
    
    uint64_t timeoutNs = static_cast<uint64_t>(timeoutMs) * 1000000ULL;
    GpuResult result = SyncBridge::instance().waitForValue(static_cast<uint64_t>(syncValue), timeoutNs);
    
    return (result == GpuResult::Success) ? 0 : static_cast<int32_t>(result);
}

int32_t crust_gpu_is_complete(int64_t syncValue) {
    if (syncValue < 0) {
        return 1;  // 无效值视为完成
    }
    
    return SyncBridge::instance().isComplete(static_cast<uint64_t>(syncValue)) ? 1 : 0;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
