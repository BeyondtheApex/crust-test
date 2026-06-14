#pragma once
#include "gpu/GpuCommon.h"
#include "gpu/FlatTaskStructures.h"
#include <cstdint>

namespace crust { namespace gpu {

class SectionGpuExecutor;

class SectionReadback {
public:
    explicit SectionReadback(SectionGpuExecutor& exec);

    GpuResult waitAndReadback(uint32_t frameIndex, void* outputBuffer, size_t outputOffset);
    const uint16_t* mapBlockStagingBuffer(uint32_t frameIndex);
    void unmapBlockStagingBuffer(uint32_t frameIndex);
    GpuResult readbackBiomeResultsForFrame(uint32_t frameIndex, size_t sectionCount,
                                           uint16_t* outPalettes, uint8_t* outIndices,
                                           uint16_t* outPaletteSizes);
    GpuResult readbackBiomeResults(size_t sectionCount, uint16_t* outPalettes,
                                   uint8_t* outIndices, uint16_t* outPaletteSizes);
    GpuResult readbackBiomeResultsRaw(size_t sectionCount, uint32_t* outBiomes);
    GpuResult waitAllFrames();

#if CRUST_GPU_DEBUG_READBACK
    GpuResult readbackDensityResults(size_t sectionCount, float* outDensity,
                                     size_t samplesPerSection = 75);
    GpuResult readbackDensityAllChannels(size_t sectionCount, float* outData,
                                         size_t samplesPerSection = 75);
    size_t debugReadbackInterpCache(float* outData, size_t maxFloats);
    GpuResult debugReadbackAquiferGrid(std::vector<AquiferGridPoint>& outData);
#endif

private:
    SectionGpuExecutor& m_exec;
};

}} // namespaces
