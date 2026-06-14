/**
 * @file SectionTaskUploader.h
 * @brief Helper for uploading section task data to GPU buffers
 */

#pragma once

#include "ResourceSystem.h"
#include <vector>
#include <cstdint>

#ifdef CRUST_USE_VULKAN

namespace crust {
namespace gpu {

class SectionTaskUploader {
public:
    // Upload raw bytes to a GpuBuffer (map/memcpy/unmap)
    static GpuResult uploadBytes(GpuBuffer& buffer, const void* data, size_t size);

    // Upload typed vector to a GpuBuffer
    template<typename T>
    static GpuResult uploadVector(GpuBuffer& buffer, const std::vector<T>& data) {
        return uploadBytes(buffer, data.data(), data.size() * sizeof(T));
    }

    // Upload prefix-sum: { taskCount, totalItems, prefixSum[] }
    static GpuResult uploadPrefixSum(GpuBuffer& buffer, uint32_t taskCount, uint32_t totalItems,
                                const uint32_t* prefixSum, size_t prefixSumCount);

    // Upload indirect dispatch: { x, y, z }
    static GpuResult uploadIndirectDispatch(GpuBuffer& buffer,
                                       uint32_t x, uint32_t y, uint32_t z);

    // Upload VE params with vmaFlushAllocation
    static GpuResult uploadVEParams(GpuBuffer& buffer, const void* params, size_t count,
                               VmaAllocator allocator);
};

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
