/**
 * @file BeardifierBuffer.cpp
 * @brief Beardifier GPU 缓冲区管理实现
 */

#include "gpu/BeardifierBuffer.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/GpuCommon.h"
#include <cstring>
#include <stdexcept>

namespace crust {
namespace gpu {

BeardifierBuffer::BeardifierBuffer() = default;

BeardifierBuffer::~BeardifierBuffer() {
    destroy();
}

bool BeardifierBuffer::initialize(VkDevice device, uint32_t bufferSize) {
    if (m_initialized) {
        return true;
    }
    
    m_device = device;
    m_bufferSize = bufferSize;
    
    auto& core = VulkanCore::instance();
    auto& resources = ResourceSystem::instance();
    VmaAllocator allocator = core.getVmaAllocator();
    
    // 创建 Staging Buffer (Host Visible + Mapped)
    VkBufferCreateInfo stagingInfo = {};
    stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    stagingInfo.size = bufferSize;
    stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    VmaAllocationCreateInfo stagingAllocInfo = {};
    stagingAllocInfo.usage = VMA_MEMORY_USAGE_AUTO;
    stagingAllocInfo.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                              VMA_ALLOCATION_CREATE_MAPPED_BIT;
    
    VmaAllocationInfo allocInfo = {};
    VkResult result = vmaCreateBuffer(
        allocator,
        &stagingInfo,
        &stagingAllocInfo,
        &m_stagingBuffer,
        &m_stagingMemory,
        &allocInfo
    );
    
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[BeardifierBuffer] 创建 Staging Buffer 失败: %d", static_cast<int>(result));
        return false;
    }
    
    // 获取映射指针
    m_mappedData = static_cast<uint8_t*>(allocInfo.pMappedData);
    if (!m_mappedData) {
        GPU_LOG_ERROR("[BeardifierBuffer] Staging Buffer 未映射");
        destroy();
        return false;
    }
    
    // 创建 GPU Buffer (Device Local)
    VkBufferCreateInfo gpuInfo = {};
    gpuInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    gpuInfo.size = bufferSize;
    gpuInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    gpuInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    
    VmaAllocationCreateInfo gpuAllocInfo = {};
    gpuAllocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    
    result = vmaCreateBuffer(
        allocator,
        &gpuInfo,
        &gpuAllocInfo,
        &m_gpuBuffer,
        &m_gpuMemory,
        nullptr
    );
    
    if (result != VK_SUCCESS) {
        GPU_LOG_ERROR("[BeardifierBuffer] 创建 GPU Buffer 失败: %d", static_cast<int>(result));
        destroy();
        return false;
    }
    
    m_initialized = true;
    m_allocatedSize = 0;
    
    GPU_LOG_INFO("[BeardifierBuffer] 初始化完成: %u bytes", bufferSize);
    
    return true;
}

void BeardifierBuffer::destroy() {
    if (m_device == VK_NULL_HANDLE) {
        return;
    }
    
    auto& core = VulkanCore::instance();
    VmaAllocator allocator = core.getVmaAllocator();
    
    // 释放 Staging Buffer (无需 unmap，VMA 自动处理)
    if (m_stagingBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_stagingBuffer, m_stagingMemory);
        m_stagingBuffer = VK_NULL_HANDLE;
        m_stagingMemory = VK_NULL_HANDLE;
        m_mappedData = nullptr;
    }
    
    // 释放 GPU Buffer
    if (m_gpuBuffer != VK_NULL_HANDLE) {
        vmaDestroyBuffer(allocator, m_gpuBuffer, m_gpuMemory);
        m_gpuBuffer = VK_NULL_HANDLE;
        m_gpuMemory = VK_NULL_HANDLE;
    }
    
    m_initialized = false;
    m_device = VK_NULL_HANDLE;
    
    GPU_LOG_INFO("[BeardifierBuffer] 资源已释放");
}

uint32_t BeardifierBuffer::allocate(int32_t chunkX, int32_t chunkZ,
                                     uint32_t rigidCount, uint32_t junctionCount) {
    if (!m_initialized || m_mappedData == nullptr) {
        return 0;
    }
    
    // 计算所需大小
    uint32_t headerSize = sizeof(GpuBeardifierHeader);
    uint32_t rigidSize = rigidCount * sizeof(GpuBeardifierRigid);
    uint32_t junctionSize = junctionCount * sizeof(GpuBeardifierJunction);
    uint32_t totalSize = headerSize + rigidSize + junctionSize;
    
    // 对齐到 16 bytes
    totalSize = (totalSize + 15) & ~15;
    
    // 检查是否有足够空间
    if (m_allocatedSize + totalSize > m_bufferSize) {
        return 0;  // 空间不足
    }
    
    uint32_t offset = m_allocatedSize;
    
    // 写入 Header
    GpuBeardifierHeader* header = reinterpret_cast<GpuBeardifierHeader*>(
        m_mappedData + offset
    );
    header->rigidCount = rigidCount;
    header->junctionCount = junctionCount;
    header->chunkX = chunkX;
    header->chunkZ = chunkZ;
    header->rigidOffset = headerSize;
    header->junctionOffset = headerSize + rigidSize;
    header->affectedSectionMask = 0;  // 由调用者设置
    header->reserved = 0;
    
    m_allocatedSize += totalSize;
    
    return offset;
}

void BeardifierBuffer::writeRigids(uint32_t offset, 
                                    const GpuBeardifierRigid* rigids, 
                                    uint32_t count) {
    if (!m_initialized || m_mappedData == nullptr || count == 0) {
        return;
    }
    
    // 读取 Header 获取 Rigid 偏移
    GpuBeardifierHeader* header = reinterpret_cast<GpuBeardifierHeader*>(
        m_mappedData + offset
    );
    
    if (count > header->rigidCount) {
        count = header->rigidCount;  // 防止越界
    }
    
    // 写入 Rigid 数据
    uint8_t* rigidPtr = m_mappedData + offset + header->rigidOffset;
    std::memcpy(rigidPtr, rigids, count * sizeof(GpuBeardifierRigid));
}

void BeardifierBuffer::writeJunctions(uint32_t offset,
                                       const GpuBeardifierJunction* junctions,
                                       uint32_t count) {
    if (!m_initialized || m_mappedData == nullptr || count == 0) {
        return;
    }
    
    // 读取 Header 获取 Junction 偏移
    GpuBeardifierHeader* header = reinterpret_cast<GpuBeardifierHeader*>(
        m_mappedData + offset
    );
    
    if (count > header->junctionCount) {
        count = header->junctionCount;  // 防止越界
    }
    
    // 写入 Junction 数据
    uint8_t* junctionPtr = m_mappedData + offset + header->junctionOffset;
    std::memcpy(junctionPtr, junctions, count * sizeof(GpuBeardifierJunction));
}

void BeardifierBuffer::uploadToGpu(VkCommandBuffer cmdBuffer) {
    if (!m_initialized || m_allocatedSize == 0) {
        return;
    }
    
    // 复制 Staging Buffer 到 GPU Buffer
    VkBufferCopy copyRegion = {};
    copyRegion.srcOffset = 0;
    copyRegion.dstOffset = 0;
    copyRegion.size = m_allocatedSize;
    
    vkCmdCopyBuffer(cmdBuffer, m_stagingBuffer, m_gpuBuffer, 1, &copyRegion);
    
    // 添加内存屏障，确保传输完成后着色器可以读取
    VkBufferMemoryBarrier barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.buffer = m_gpuBuffer;
    barrier.offset = 0;
    barrier.size = m_allocatedSize;
    
    vkCmdPipelineBarrier(
        cmdBuffer,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        0,
        0, nullptr,
        1, &barrier,
        0, nullptr
    );
    
    GPU_LOG_INFO("[BeardifierBuffer] 上传 %u bytes 到 GPU", m_allocatedSize);
}

void BeardifierBuffer::reset() {
    m_allocatedSize = 0;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN

