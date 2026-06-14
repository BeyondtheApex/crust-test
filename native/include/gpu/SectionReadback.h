#pragma once
#include "gpu/GpuCommon.h"
#include "gpu/FlatTaskStructures.h"
#include <cstdint>
#include <memory>

namespace crust { namespace gpu {

class SectionGpuExecutor;
class SectionFrameRing;
class BiomeGpuExecutor;
class AquiferGridGpuExecutor;
struct MutableGpuResources;
struct WorldgenBufferLayout;
struct AquiferGridBuildResult;

/// Narrow dependency view for SectionReadback.
/// Contains only the state the readback module actually needs,
/// replacing the broad SectionGpuExecutor& reference.
struct SectionReadbackView {
    SectionFrameRing* frameRingPtr = nullptr;
    bool* deviceLostPtr = nullptr;
    WorldgenBufferLayout* layoutPtr = nullptr;
    MutableGpuResources* resPtr = nullptr;
    bool* phase15InitializedPtr = nullptr;
    std::unique_ptr<BiomeGpuExecutor>* biomeGpuExecutorSlot = nullptr;
#if CRUST_GPU_DEBUG_READBACK
    uint32_t* densityOutputChannelCountPtr = nullptr;
    std::unique_ptr<AquiferGridGpuExecutor>* aquiferGridExecutorSlot = nullptr;
    AquiferGridBuildResult* lastAquiferBuildResultPtr = nullptr;
    bool* phase25InitializedPtr = nullptr;
#endif

    SectionFrameRing& frameRing() const;
    bool& deviceLost() const;
    WorldgenBufferLayout& layout() const;
    MutableGpuResources& res() const;
    bool& phase15Initialized() const;
    std::unique_ptr<BiomeGpuExecutor>& biomeGpuExecutor() const;
#if CRUST_GPU_DEBUG_READBACK
    uint32_t& densityOutputChannelCount() const;
    std::unique_ptr<AquiferGridGpuExecutor>& aquiferGridExecutor() const;
    AquiferGridBuildResult& lastAquiferBuildResult() const;
    bool& phase25Initialized() const;
#endif
};

class SectionReadback {
public:
    explicit SectionReadback(SectionReadbackView view);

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
    SectionReadbackView m_view;
};

}} // namespaces
