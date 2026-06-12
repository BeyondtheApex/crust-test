/**
 * @file ComputeEngine.cpp
 * @brief 计算引擎实现 - 命令录制与调度
 */

#include "gpu/legacy/ComputeEngine.h"
#ifdef CRUST_USE_VULKAN

namespace crust {
namespace gpu {

// ============================================================================
// CommandRecorder 实现
// ============================================================================

CommandRecorder::~CommandRecorder() {
    shutdown();
}

GpuResult CommandRecorder::initialize() {
    auto& core = VulkanCore::instance();
    
    // 创建命令池（支持重置）
    GpuResult result = core.createComputeCommandPool(
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        &m_commandPool);
    
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[CommandRecorder] 创建命令池失败");
        return result;
    }
    
    // 分配命令缓冲区
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_commandPool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    
    VkResult vkResult = vkAllocateCommandBuffers(core.getDevice(), &allocInfo, &m_commandBuffer);
    if (vkResult != VK_SUCCESS) {
        GPU_LOG_ERROR("[CommandRecorder] 分配命令缓冲区失败: %d", static_cast<int>(vkResult));
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    GPU_LOG_DEBUG("[CommandRecorder] 初始化完成");
    return GpuResult::Success;
}

GpuResult CommandRecorder::begin() {
    if (m_recording) {
        return GpuResult::Success;  // 已经在录制
    }
    
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    
    VkResult result = vkBeginCommandBuffer(m_commandBuffer, &beginInfo);
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[CommandRecorder] 开始录制失败: %d", static_cast<int>(result));
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    m_recording = true;
    return GpuResult::Success;
}

GpuResult CommandRecorder::end() {
    if (!m_recording) {
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    VkResult result = vkEndCommandBuffer(m_commandBuffer);
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[CommandRecorder] 结束录制失败: %d", static_cast<int>(result));
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    m_recording = false;
    return GpuResult::Success;
}

GpuResult CommandRecorder::reset() {
    m_recording = false;
    
    VkResult result = vkResetCommandBuffer(m_commandBuffer, 0);
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[CommandRecorder] 重置命令缓冲区失败: %d", static_cast<int>(result));
        return GpuResult::ErrorCommandBufferFailed;
    }
    
    return GpuResult::Success;
}

void CommandRecorder::bindPipeline(VkPipeline pipeline) {
    vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
}

void CommandRecorder::bindDescriptorSet(VkPipelineLayout layout, VkDescriptorSet set) {
    vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                            layout, 0, 1, &set, 0, nullptr);
}

void CommandRecorder::pushConstants(VkPipelineLayout layout, uint32_t offset, uint32_t size, const void* data) {
    vkCmdPushConstants(m_commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, offset, size, data);
}

void CommandRecorder::dispatch(uint32_t groupCountX, uint32_t groupCountY, uint32_t groupCountZ) {
    vkCmdDispatch(m_commandBuffer, groupCountX, groupCountY, groupCountZ);
}

void CommandRecorder::memoryBarrier(VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                                     VkAccessFlags srcAccess, VkAccessFlags dstAccess) {
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    
    vkCmdPipelineBarrier(m_commandBuffer, srcStage, dstStage, 0,
                         1, &barrier, 0, nullptr, 0, nullptr);
}

void CommandRecorder::bufferBarrier(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize size,
                                     VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage,
                                     VkAccessFlags srcAccess, VkAccessFlags dstAccess) {
    VkBufferMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = srcAccess;
    barrier.dstAccessMask = dstAccess;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = buffer;
    barrier.offset = offset;
    barrier.size = size;
    
    vkCmdPipelineBarrier(m_commandBuffer, srcStage, dstStage, 0,
                         0, nullptr, 1, &barrier, 0, nullptr);
}

void CommandRecorder::shutdown() {
    auto& core = VulkanCore::instance();
    VkDevice device = core.getDevice();
    
    if (device != VK_NULL_HANDLE && m_commandPool != VK_NULL_HANDLE) {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
        m_commandBuffer = VK_NULL_HANDLE;
    }
    
    m_recording = false;
    GPU_LOG_DEBUG("[CommandRecorder] 已关闭");
}

// ============================================================================
// ComputeEngine 实现
// ============================================================================

ComputeEngine& ComputeEngine::instance() {
    static ComputeEngine s_instance;
    return s_instance;
}

ComputeEngine::~ComputeEngine() {
    if (m_initialized) {
        shutdown();
    }
}

GpuResult ComputeEngine::initialize(uint32_t maxConcurrentTasks) {
    if (m_initialized) {
        return GpuResult::Success;
    }
    
    GPU_LOG_INFO("[ComputeEngine] 开始初始化...");
    
    // 初始化命令录制器
    GpuResult result = m_recorder.initialize();
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[ComputeEngine] 命令录制器初始化失败");
        return result;
    }
    
    // 创建同步 Fence
    auto& core = VulkanCore::instance();
    result = core.createFence(false, &m_syncFence);
    if (result != GpuResult::Success) {
        GPU_LOG_ERROR("[ComputeEngine] 创建 Fence 失败");
        m_recorder.shutdown();
        return result;
    }
    
    m_initialized = true;
    GPU_LOG_INFO("[ComputeEngine] 初始化完成");
    return GpuResult::Success;
}

void ComputeEngine::shutdown() {
    GPU_LOG_INFO("[ComputeEngine] 开始关闭...");
    
    auto& core = VulkanCore::instance();
    
    // 销毁 Fence
    if (m_syncFence != VK_NULL_HANDLE) {
        core.destroyFence(m_syncFence);
        m_syncFence = VK_NULL_HANDLE;
    }
    
    // 关闭录制器
    m_recorder.shutdown();
    
    // 清空任务
    {
        std::lock_guard<std::mutex> lock(m_tasksMutex);
        m_tasks.clear();
    }
    
    m_initialized = false;
    GPU_LOG_INFO("[ComputeEngine] 已关闭");
}

ComputeTask* ComputeEngine::findTask(uint64_t taskId) {
    auto it = m_tasks.find(taskId);
    if (it == m_tasks.end()) {
        return nullptr;
    }
    return &it->second;
}

GpuResult ComputeEngine::createTask(uint64_t* outTaskId) {
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    
    uint64_t taskId = m_nextTaskId++;
    
    ComputeTask task;
    task.taskId = taskId;
    task.state = ComputeTaskState::Pending;
    
    m_tasks[taskId] = task;
    *outTaskId = taskId;
    
    return GpuResult::Success;
}

GpuResult ComputeEngine::configureTask(uint64_t taskId,
                                        VkPipeline pipeline,
                                        VkPipelineLayout layout,
                                        VkDescriptorSet descriptorSet)
{
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    
    ComputeTask* task = findTask(taskId);
    if (!task) {
        return GpuResult::ErrorInvalidResource;
    }
    
    task->pipeline = pipeline;
    task->layout = layout;
    task->descriptorSet = descriptorSet;
    
    return GpuResult::Success;
}

GpuResult ComputeEngine::setTaskPushConstants(uint64_t taskId, const SectionPushConstants& pushConstants) {
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    
    ComputeTask* task = findTask(taskId);
    if (!task) {
        return GpuResult::ErrorInvalidResource;
    }
    
    task->pushConstants = pushConstants;
    return GpuResult::Success;
}

GpuResult ComputeEngine::setTaskDispatchSize(uint64_t taskId, 
                                              uint32_t groupCountX,
                                              uint32_t groupCountY,
                                              uint32_t groupCountZ)
{
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    
    ComputeTask* task = findTask(taskId);
    if (!task) {
        return GpuResult::ErrorInvalidResource;
    }
    
    task->groupCountX = groupCountX;
    task->groupCountY = groupCountY;
    task->groupCountZ = groupCountZ;
    
    return GpuResult::Success;
}

GpuResult ComputeEngine::setTaskOutput(uint64_t taskId,
                                        GpuBuffer* buffer,
                                        VkDeviceSize offset,
                                        VkDeviceSize size)
{
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    
    ComputeTask* task = findTask(taskId);
    if (!task) {
        return GpuResult::ErrorInvalidResource;
    }
    
    task->outputBuffer = buffer;
    task->outputOffset = offset;
    task->outputSize = size;
    
    return GpuResult::Success;
}

GpuResult ComputeEngine::submitTask(uint64_t taskId, VkFence fence) {
    return submitTasks(&taskId, 1, fence);
}

GpuResult ComputeEngine::submitTasks(const uint64_t* taskIds, uint32_t taskCount, VkFence fence) {
    if (taskCount == 0) {
        return GpuResult::Success;
    }
    
    auto& core = VulkanCore::instance();
    
    // 重置并开始录制
    GpuResult result = m_recorder.reset();
    if (result != GpuResult::Success) {
        return result;
    }
    
    result = m_recorder.begin();
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 录制所有任务
    {
        std::lock_guard<std::mutex> lock(m_tasksMutex);
        
        for (uint32_t i = 0; i < taskCount; ++i) {
            ComputeTask* task = findTask(taskIds[i]);
            if (!task) {
                GPU_LOG_WARN("[ComputeEngine] 任务 %s 不存在", taskIds[i]);
                continue;
            }
            
            task->state = ComputeTaskState::Recording;
            
            // 绑定 Pipeline
            m_recorder.bindPipeline(task->pipeline);
            
            // 绑定描述符集
            if (task->descriptorSet != VK_NULL_HANDLE) {
                m_recorder.bindDescriptorSet(task->layout, task->descriptorSet);
            }
            
            // 推送常量
            m_recorder.pushConstants(task->layout, 0, sizeof(SectionPushConstants), &task->pushConstants);
            
            // 调度
            m_recorder.dispatch(task->groupCountX, task->groupCountY, task->groupCountZ);
            
            // 如果有输出，添加屏障确保写入完成
            if (task->outputBuffer && task->outputBuffer->isValid()) {
                m_recorder.bufferBarrier(
                    task->outputBuffer->buffer,
                    task->outputOffset,
                    task->outputSize,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                    VK_PIPELINE_STAGE_HOST_BIT,
                    VK_ACCESS_SHADER_WRITE_BIT,
                    VK_ACCESS_HOST_READ_BIT);
            }
            
            task->state = ComputeTaskState::Submitted;
        }
    }
    
    // 结束录制
    result = m_recorder.end();
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 提交命令
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    VkCommandBuffer cmdBuffer = m_recorder.getCommandBuffer();
    submitInfo.pCommandBuffers = &cmdBuffer;
    
    VkResult vkResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, fence);
    if (vkResult != VK_SUCCESS) {
        GPU_LOG_ERROR("[ComputeEngine] 提交失败: %d", static_cast<int>(vkResult));
        return GpuResult::ErrorSubmitFailed;
    }
    
    return GpuResult::Success;
}

GpuResult ComputeEngine::waitForTask(uint64_t taskId, uint64_t timeoutNs) {
    // 简单实现：等待设备空闲
    auto& core = VulkanCore::instance();
    vkDeviceWaitIdle(core.getDevice());
    
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    ComputeTask* task = findTask(taskId);
    if (task) {
        task->state = ComputeTaskState::Completed;
    }
    
    return GpuResult::Success;
}

void ComputeEngine::releaseTask(uint64_t taskId) {
    std::lock_guard<std::mutex> lock(m_tasksMutex);
    m_tasks.erase(taskId);
}

GpuResult ComputeEngine::executeSync(VkPipeline pipeline,
                                      VkPipelineLayout layout,
                                      VkDescriptorSet descriptorSet,
                                      const SectionPushConstants& pushConstants,
                                      uint32_t groupCountX,
                                      uint32_t groupCountY,
                                      uint32_t groupCountZ)
{
    auto& core = VulkanCore::instance();
    
    // 重置并开始录制
    GpuResult result = m_recorder.reset();
    if (result != GpuResult::Success) {
        return result;
    }
    
    result = m_recorder.begin();
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 录制命令
    m_recorder.bindPipeline(pipeline);
    
    if (descriptorSet != VK_NULL_HANDLE) {
        m_recorder.bindDescriptorSet(layout, descriptorSet);
    }
    
    m_recorder.pushConstants(layout, 0, sizeof(SectionPushConstants), &pushConstants);
    m_recorder.dispatch(groupCountX, groupCountY, groupCountZ);
    
    // 确保写入完成
    m_recorder.memoryBarrier(
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        VK_ACCESS_SHADER_WRITE_BIT,
        VK_ACCESS_HOST_READ_BIT);
    
    result = m_recorder.end();
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 重置 Fence
    result = core.resetFence(m_syncFence);
    if (result != GpuResult::Success) {
        return result;
    }
    
    // 提交
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    VkCommandBuffer cmdBuffer = m_recorder.getCommandBuffer();
    submitInfo.pCommandBuffers = &cmdBuffer;
    
    VkResult vkResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_syncFence);
    if (vkResult != VK_SUCCESS) {
        GPU_LOG_ERROR("[ComputeEngine] 同步提交失败: %d", static_cast<int>(vkResult));
        return GpuResult::ErrorSubmitFailed;
    }
    
    // 等待完成
    return core.waitForFence(m_syncFence);
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
