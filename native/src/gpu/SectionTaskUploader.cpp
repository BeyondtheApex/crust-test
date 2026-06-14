#include "gpu/SectionTaskUploader.h"
#include "gpu/GpuCommon.h"
#include <cstring>

#ifdef CRUST_USE_VULKAN

namespace crust {
namespace gpu {

GpuResult SectionTaskUploader::uploadBytes(GpuBuffer& buffer, const void* data, size_t size) {
    if (size == 0) return GpuResult::Success;
    if (!buffer.isValid() || !data) {
        GPU_LOG_ERROR("[SectionTaskUploader] Invalid upload: bufferValid=%d data=%p size=%zu",
                      buffer.isValid() ? 1 : 0, data, size);
        return GpuResult::ErrorInvalidParameter;
    }
    if (size > buffer.size) {
        GPU_LOG_ERROR("[SectionTaskUploader] Upload exceeds buffer capacity: %zu > %zu", size, buffer.size);
        return GpuResult::ErrorInvalidParameter;
    }
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return GpuResult::ErrorInvalidResource;
    std::memcpy(m, data, size);
    ResourceSystem::instance().unmapBuffer(buffer);
    return GpuResult::Success;
}

GpuResult SectionTaskUploader::uploadPrefixSum(GpuBuffer& buffer, uint32_t taskCount, uint32_t totalItems,
                                          const uint32_t* prefixSum, size_t prefixSumCount) {
    const size_t uploadSize = (2 + prefixSumCount) * sizeof(uint32_t);
    if (!buffer.isValid()) return GpuResult::ErrorInvalidParameter;
    if (prefixSumCount > 0 && !prefixSum) return GpuResult::ErrorInvalidParameter;
    if (uploadSize > buffer.size) {
        GPU_LOG_ERROR("[SectionTaskUploader] Prefix upload exceeds buffer capacity: %zu > %zu",
                      uploadSize, buffer.size);
        return GpuResult::ErrorInvalidParameter;
    }
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return GpuResult::ErrorInvalidResource;
    uint32_t* data = static_cast<uint32_t*>(m);
    data[0] = taskCount;
    data[1] = totalItems;
    if (prefixSum && prefixSumCount > 0) {
        std::memcpy(&data[2], prefixSum, prefixSumCount * sizeof(uint32_t));
    }
    ResourceSystem::instance().unmapBuffer(buffer);
    return GpuResult::Success;
}

GpuResult SectionTaskUploader::uploadIndirectDispatch(GpuBuffer& buffer,
                                                  uint32_t x, uint32_t y, uint32_t z) {
    if (!buffer.isValid() || buffer.size < 3 * sizeof(uint32_t)) {
        GPU_LOG_ERROR("[SectionTaskUploader] Invalid indirect buffer (valid=%d size=%zu)",
                      buffer.isValid() ? 1 : 0, buffer.size);
        return GpuResult::ErrorInvalidParameter;
    }
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return GpuResult::ErrorInvalidResource;
    uint32_t* cmd = static_cast<uint32_t*>(m);
    cmd[0] = x;
    cmd[1] = y;
    cmd[2] = z;
    ResourceSystem::instance().unmapBuffer(buffer);
    return GpuResult::Success;
}

GpuResult SectionTaskUploader::uploadVEParams(GpuBuffer& buffer, const void* params, size_t count,
                                         VmaAllocator allocator) {
    if (count == 0) return GpuResult::Success;
    if (!buffer.isValid() || !params || count > buffer.size) {
        GPU_LOG_ERROR("[SectionTaskUploader] Invalid VE upload: valid=%d params=%p count=%zu capacity=%zu",
                      buffer.isValid() ? 1 : 0, params, count, buffer.size);
        return GpuResult::ErrorInvalidParameter;
    }
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return GpuResult::ErrorInvalidResource;
    std::memcpy(m, params, count);
    ResourceSystem::instance().unmapBuffer(buffer);
    vmaFlushAllocation(allocator, buffer.allocation, 0, VK_WHOLE_SIZE);
    return GpuResult::Success;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
