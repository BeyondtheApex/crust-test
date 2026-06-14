#pragma once
#include "gpu/GpuCommon.h"

#include <memory>

namespace crust {
namespace gpu {

// Forward declarations
struct AquiferGridBuildResult;
struct ChunkColumnTaskGroup;
struct FrameContext;
struct MutableGpuResources;
struct SectionGpuExecutorConfig;
struct WorldgenBufferLayout;
class AquiferGridGpuExecutor;
class BiomeGpuExecutor;
class GpuRegionCache2DPool;
class SectionFrameRing;
class VerticalExistenceGpuExecutor;

struct SectionCommandRecorderView {
    SectionFrameRing* frameRingPtr = nullptr;
    VerticalExistenceGpuExecutor** veExecutorSlot = nullptr;
    GpuRegionCache2DPool** regionCache2dPoolSlot = nullptr;
    std::unique_ptr<AquiferGridGpuExecutor>* aquiferGridExecutorSlot = nullptr;
    std::unique_ptr<BiomeGpuExecutor>* biomeGpuExecutorSlot = nullptr;
    SectionGpuExecutorConfig* configPtr = nullptr;
    WorldgenBufferLayout* layoutPtr = nullptr;
    bool* enableBlockGenerationPtr = nullptr;
    bool* hasBeardifierPtr = nullptr;
    bool* phase15InitializedPtr = nullptr;
    bool* phase25InitializedPtr = nullptr;
    VkPipeline* phase1InterpPipelinePtr = nullptr;
    VkPipelineLayout* phase1InterpPipelineLayoutPtr = nullptr;
    VkPipeline* phase2PipelinePtr = nullptr;
    VkPipelineLayout* phase2PipelineLayoutPtr = nullptr;
    VkPipeline* phase2BeardifierPipelinePtr = nullptr;
    VkPipelineLayout* phase2BeardifierPipelineLayoutPtr = nullptr;
    VkPipeline* phase3PipelinePtr = nullptr;
    VkPipelineLayout* phase3PipelineLayoutPtr = nullptr;
    VkDescriptorSet* set1DescriptorPtr = nullptr;
#if CRUST_GPU_DEBUG_READBACK
    AquiferGridBuildResult* lastAquiferBuildResultPtr = nullptr;
#endif

    SectionFrameRing& frameRing() const;
    VerticalExistenceGpuExecutor* veExecutor() const;
    GpuRegionCache2DPool* regionCache2dPool() const;
    std::unique_ptr<AquiferGridGpuExecutor>& aquiferGridExecutor() const;
    std::unique_ptr<BiomeGpuExecutor>& biomeGpuExecutor() const;
    SectionGpuExecutorConfig& config() const;
    WorldgenBufferLayout& layout() const;
    bool& enableBlockGenerationFlag() const;
    bool& hasBeardifier() const;
    bool& phase15Initialized() const;
    bool& phase25Initialized() const;
    VkPipeline& phase1InterpPipeline() const;
    VkPipelineLayout& phase1InterpPipelineLayout() const;
    VkPipeline& phase2Pipeline() const;
    VkPipelineLayout& phase2PipelineLayout() const;
    VkPipeline& phase2BeardifierPipeline() const;
    VkPipelineLayout& phase2BeardifierPipelineLayout() const;
    VkPipeline& phase3Pipeline() const;
    VkPipelineLayout& phase3PipelineLayout() const;
    VkDescriptorSet& set1Descriptor() const;
#if CRUST_GPU_DEBUG_READBACK
    AquiferGridBuildResult& lastAquiferBuildResult() const;
#endif
};

class SectionCommandRecorder {
public:
    explicit SectionCommandRecorder(SectionCommandRecorderView view);

    /// Record frame commands (VE -> Phase1 -> Biome -> Phase2 -> Aquifer -> Phase3 -> staging copy)
    GpuResult recordFrameCommands(uint32_t frameIndex,
                                  const ChunkColumnTaskGroup* columns,
                                  size_t columnCount,
                                  bool isBeardifierBatch = false);

    /// Record transfer queue copy commands
    GpuResult recordTransferCommands(uint32_t frameIndex);

    /// Execute Phase 1/2 dispatch with FlatTaskBuilder
    GpuResult executeTwoPhaseDispatch(MutableGpuResources& res,
                                      const ChunkColumnTaskGroup* columns,
                                      size_t columnCount,
                                      bool isBeardifierBatch = false,
                                      FrameContext* frameContext = nullptr,
                                      bool skipAuxPhases = false);

    /// Record Phase 2.5 + Phase 1.5 in aux CB (parallel queue path)
    GpuResult recordAuxDispatch(MutableGpuResources& res,
                                const ChunkColumnTaskGroup* columns, size_t columnCount,
                                FrameContext* frameContext);

    /// Record Phase 3 block generation + copy + release barriers into the given CB
    GpuResult recordPhase3AndCopy(VkCommandBuffer cb,
                                  FrameContext& frame,
                                  MutableGpuResources& res);

private:
    SectionCommandRecorderView m_exec;
};

} // namespace gpu
} // namespace crust
