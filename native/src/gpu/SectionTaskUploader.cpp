#include "gpu/SectionTaskUploader.h"
#include <cstring>

#ifdef CRUST_USE_VULKAN

namespace crust {
namespace gpu {

bool SectionTaskUploader::uploadBytes(GpuBuffer& buffer, const void* data, size_t size) {
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return false;
    std::memcpy(m, data, size);
    ResourceSystem::instance().unmapBuffer(buffer);
    return true;
}

bool SectionTaskUploader::uploadPrefixSum(GpuBuffer& buffer, uint32_t taskCount, uint32_t totalItems,
                                          const uint32_t* prefixSum, size_t prefixSumCount) {
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return false;
    uint32_t* data = static_cast<uint32_t*>(m);
    data[0] = taskCount;
    data[1] = totalItems;
    if (prefixSum && prefixSumCount > 0) {
        std::memcpy(&data[2], prefixSum, prefixSumCount * sizeof(uint32_t));
    }
    ResourceSystem::instance().unmapBuffer(buffer);
    return true;
}

bool SectionTaskUploader::uploadIndirectDispatch(GpuBuffer& buffer,
                                                  uint32_t x, uint32_t y, uint32_t z) {
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return false;
    uint32_t* cmd = static_cast<uint32_t*>(m);
    cmd[0] = x;
    cmd[1] = y;
    cmd[2] = z;
    ResourceSystem::instance().unmapBuffer(buffer);
    return true;
}

bool SectionTaskUploader::uploadVEParams(GpuBuffer& buffer, const void* params, size_t count,
                                         VmaAllocator allocator) {
    void* m = ResourceSystem::instance().mapBuffer(buffer);
    if (!m) return false;
    std::memcpy(m, params, count);
    ResourceSystem::instance().unmapBuffer(buffer);
    vmaFlushAllocation(allocator, buffer.allocation, 0, VK_WHOLE_SIZE);
    return true;
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
