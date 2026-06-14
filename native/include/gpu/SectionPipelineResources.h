#pragma once
#include "gpu/GpuCommon.h"

// Forward declare DensityIR from crust::generator namespace
namespace crust { namespace generator { class DensityIR; struct BiomeSearchTree; } }

namespace crust { namespace gpu {
class SectionGpuExecutor;
class GpuRegionCache2DPool;
class AquiferGridGpuExecutor;
class BiomeGpuExecutor;
struct MutableGpuResources;
struct SectionGpuExecutorConfig;
struct WorldgenBufferLayout;
struct InterpCacheInfo;
struct BlockGenConfig;
struct BlockGenBlockIds;
struct GpuBuffer;
class IRCacheAnalyzer;

/// Narrow dependency view for SectionPipelineResources.
/// Contains all state needed during Vulkan resource creation phase,
/// replacing the broad SectionGpuExecutor& reference.
struct SectionPipelineResourceView {
    // Descriptor/pipeline handles to create (output)
    VkDescriptorSetLayout* set1LayoutPtr = nullptr;
    VkDescriptorSetLayout* phase1InterpSetLayoutPtr = nullptr;
    VkDescriptorSetLayout* phase2SetLayoutPtr = nullptr;
    VkDescriptorSetLayout* phase3SetLayoutPtr = nullptr;
    VkDescriptorSetLayout* beardifierSetLayoutPtr = nullptr;
    VkPipelineLayout* phase1InterpPipelineLayoutPtr = nullptr;
    VkPipelineLayout* phase2PipelineLayoutPtr = nullptr;
    VkPipelineLayout* phase2BeardifierPipelineLayoutPtr = nullptr;
    VkPipelineLayout* phase3PipelineLayoutPtr = nullptr;
    VkPipeline* phase1InterpPipelinePtr = nullptr;
    VkPipeline* phase2PipelinePtr = nullptr;
    VkPipeline* phase2BeardifierPipelinePtr = nullptr;
    VkPipeline* phase3PipelinePtr = nullptr;
    VkShaderModule* phase1InterpShaderModulePtr = nullptr;
    VkShaderModule* phase2ShaderModulePtr = nullptr;
    VkShaderModule* phase2BeardifierShaderModulePtr = nullptr;
    VkShaderModule* phase3ShaderModulePtr = nullptr;
    VkCommandPool* commandPoolPtr = nullptr;
    VkDescriptorPool* descriptorPoolPtr = nullptr;
    VkDescriptorSet* set1DescriptorPtr = nullptr;

    // Default resource storage (output)
    MutableGpuResources* resPtr = nullptr;

    // Noise SSBOs to create/update (output)
    GpuBuffer* noiseDataSSBOPtr = nullptr;
    GpuBuffer* splineDataSSBOPtr = nullptr;
    GpuBuffer* blendedNoiseSSBOPtr = nullptr;
    GpuBuffer* endIslandSSBOPtr = nullptr;
    GpuBuffer* perlinSimplexSSBOPtr = nullptr;

    // Layout / config (input, read)
    WorldgenBufferLayout* layoutPtr = nullptr;
    SectionGpuExecutorConfig* configPtr = nullptr;

    // IR arrays (input) — pointer to C-style array, size preserved via auto& accessor
    const generator::DensityIR* (*aquiferNoiseIRsPtr)[4] = nullptr;
    const generator::DensityIR* (*oreVeinNoiseIRsPtr)[3] = nullptr;
    const generator::DensityIR* (*climateIRsPtr)[6] = nullptr;
    uint32_t (*climateIRNoiseOffsetsPtr)[6] = nullptr;
    const IRCacheAnalyzer** cacheAnalyzerSlot = nullptr;

    // Region pools (input)
    GpuRegionCache2DPool** regionCache2dPoolSlot = nullptr;
    GpuRegionCache2DPool** regionPoolSlot = nullptr;

    // Aquifer/Biome executors (output — created during enableBlockGeneration)
    std::unique_ptr<AquiferGridGpuExecutor>* aquiferGridExecutorSlot = nullptr;
    std::unique_ptr<BiomeGpuExecutor>* biomeGpuExecutorSlot = nullptr;
    generator::BiomeSearchTree* biomeSearchTreePtr = nullptr;

    // Interp cache info (output)
    InterpCacheInfo* interpCacheInfoPtr = nullptr;

    // Flags (read/write)
    bool* hasBeardifierPtr = nullptr;
    bool* enableBlockGenerationFlagPtr = nullptr;
    bool* initializedFlagPtr = nullptr;
    bool* phase15InitializedPtr = nullptr;
    bool* phase25InitializedPtr = nullptr;
    uint32_t* densityOutputChannelCountPtr = nullptr;

    // Block generation config (output)
    BlockGenConfig* blockGenConfigPtr = nullptr;
    BlockGenBlockIds* blockIdsPtr = nullptr;

    // --- Accessor methods ---
    VkDescriptorSetLayout& set1Layout() const;
    VkDescriptorSetLayout& phase1InterpSetLayout() const;
    VkDescriptorSetLayout& phase2SetLayout() const;
    VkDescriptorSetLayout& phase3SetLayout() const;
    VkDescriptorSetLayout& beardifierSetLayout() const;
    VkPipelineLayout& phase1InterpPipelineLayout() const;
    VkPipelineLayout& phase2PipelineLayout() const;
    VkPipelineLayout& phase2BeardifierPipelineLayout() const;
    VkPipelineLayout& phase3PipelineLayout() const;
    VkPipeline& phase1InterpPipeline() const;
    VkPipeline& phase2Pipeline() const;
    VkPipeline& phase2BeardifierPipeline() const;
    VkPipeline& phase3Pipeline() const;
    VkShaderModule& phase1InterpShaderModule() const;
    VkShaderModule& phase2ShaderModule() const;
    VkShaderModule& phase2BeardifierShaderModule() const;
    VkShaderModule& phase3ShaderModule() const;
    VkCommandPool& commandPool() const;
    VkDescriptorPool& descriptorPool() const;
    VkDescriptorSet& set1Descriptor() const;
    MutableGpuResources& res() const;
    GpuBuffer& noiseDataSSBO() const;
    GpuBuffer& splineDataSSBO() const;
    GpuBuffer& blendedNoiseSSBO() const;
    GpuBuffer& endIslandSSBO() const;
    GpuBuffer& perlinSimplexSSBO() const;
    WorldgenBufferLayout& layout() const;
    SectionGpuExecutorConfig& config() const;
    auto& aquiferNoiseIRs() const { return *aquiferNoiseIRsPtr; }
    auto& oreVeinNoiseIRs() const { return *oreVeinNoiseIRsPtr; }
    auto& climateIRs() const { return *climateIRsPtr; }
    auto& climateIRNoiseOffsets() const { return *climateIRNoiseOffsetsPtr; }
    const IRCacheAnalyzer*& cacheAnalyzer() const;
    GpuRegionCache2DPool*& regionCache2dPool() const;
    GpuRegionCache2DPool*& regionPool() const;
    std::unique_ptr<AquiferGridGpuExecutor>& aquiferGridExecutor() const;
    std::unique_ptr<BiomeGpuExecutor>& biomeGpuExecutor() const;
    generator::BiomeSearchTree& biomeSearchTree() const;
    InterpCacheInfo& interpCacheInfo() const;
    bool& hasBeardifier() const;
    bool& enableBlockGenerationFlag() const;
    bool& initializedFlag() const;
    bool& phase15Initialized() const;
    bool& phase25Initialized() const;
    uint32_t& densityOutputChannelCount() const;
    BlockGenConfig& blockGenConfig() const;
    BlockGenBlockIds& blockIds() const;
};

class SectionPipelineResources {
public:
    explicit SectionPipelineResources(SectionPipelineResourceView view);

    GpuResult createDescriptorSetLayouts();
    GpuResult createPipelineLayouts();
    GpuResult createBuffers();
    GpuResult uploadNoiseData(const crust::generator::DensityIR& ir);
    GpuResult createTwoPhaseResources(const crust::generator::DensityIR& ir);
    GpuResult createPhase3Resources();
    GpuResult enableBlockGeneration();

private:
    SectionPipelineResourceView m_view;
};

}} // namespaces
