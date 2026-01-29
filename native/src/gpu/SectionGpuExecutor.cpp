/**
 * @file SectionGpuExecutor.cpp
 * @brief GPU Section 生成执行器实现
 *
 * 实现两阶段 GPU 生成管线:
 * - Phase 1: per-Column 计算 Cache2D (2D 噪声缓存)
 * - Phase 2: per-Section 计算密度 + 可选群系输出
 *
 * 着色器变体通过 Specialization Constants 实现:
 * - Normal: 完整密度计算
 * - NormalWithStruct: 完整密度 + Beardifier 调整
 */

#include "gpu/SectionGpuExecutor.h"

// [DEBUG] 启用此宏导出 Density Shader 代码
#define DEBUG_DUMP_DENSITY_SHADER

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ir_compiler.h"
#include "gpu/gpu_data_layout.h"
#include "gpu/biome_bvh.h"
#include "gpu/SectionSchedulingHelper.h"
#include "generator/density_ir.h"
#include "world/ChunkColumn.h"
#include <sstream>
#include <cstring>
#include <unordered_map>
#include <vector>
#include <fstream>
#include <chrono>

namespace crust
{
  namespace gpu
  {

    using namespace generator;

    // ============================================================================
    // 高精度坐标分割 (匹配 Java PerlinNoise.wrap)
    // ============================================================================

    /**
     * @brief Perlin 噪声的坐标环绕常量
     *
     * 与 Java PerlinNoise.ROUND_OFF = 33554432 一致。
     * 用于防止大坐标时的浮点精度问题。
     */
    constexpr double PERLIN_ROUND_OFF = 33554432.0;

    /**
     * @brief 将世界坐标分割为整数部分和小数部分
     *
     * 高精度坐标分割策略：
     * 1. CPU 使用 double 精度计算
     * 2. 将坐标分割为 absInt（整数部分）和 absFrac（小数部分）
     * 3. GPU 使用 float 分别处理，避免精度损失
     *
     * 分割规则：
     * - absInt = floor(coord / PERLIN_ROUND_OFF) * PERLIN_ROUND_OFF
     * - absFrac = coord - absInt
     * - absFrac 始终在 [-PERLIN_ROUND_OFF/2, PERLIN_ROUND_OFF/2] 范围内
     *
     * @param coord 输入坐标（double 精度）
     * @param outAbsInt 输出整数部分（可安全转为 float）
     * @param outAbsFrac 输出小数部分（可安全转为 float）
     */
    inline void splitCoordForGpu(double coord, int32_t &outAbsInt, float &outAbsFrac)
    {
      // 匹配 Java: value - floor(value / ROUND_OFF + 0.5) * ROUND_OFF
      // 这会将坐标环绕到 [-ROUND_OFF/2, ROUND_OFF/2] 范围
      double wrapped = coord - std::floor(coord / PERLIN_ROUND_OFF + 0.5) * PERLIN_ROUND_OFF;

      // 进一步分割：整数部分用于 permutation 索引，小数部分用于插值
      // 由于 wrapped 已经在安全范围内，可以直接使用
      int32_t intPart = static_cast<int32_t>(std::floor(wrapped));
      double fracPart = wrapped - intPart;

      outAbsInt = intPart;
      outAbsFrac = static_cast<float>(fracPart);
    }

    /**
     * @brief 批量分割 XYZ 坐标
     */
    struct SplitCoord
    {
      int32_t absIntX, absIntY, absIntZ;
      float absFracX, absFracY, absFracZ;

      void split(double worldX, double worldY, double worldZ)
      {
        splitCoordForGpu(worldX, absIntX, absFracX);
        splitCoordForGpu(worldY, absIntY, absFracY);
        splitCoordForGpu(worldZ, absIntZ, absFracZ);
      }
    };

    // 前向声明
    static void updateSet1DescriptorsImpl(VkDevice device, VkDescriptorSet set1,
                                          const GpuBuffer &noise, const GpuBuffer &spline,
                                          const GpuBuffer &blended, const GpuBuffer &endIsland,
                                          const GpuBuffer &perlin);

    // ============================================================================
    // 析构与资源释放
    // ============================================================================

    SectionGpuExecutor::~SectionGpuExecutor()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    void SectionGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      vkDeviceWaitIdle(device);

      // 释放 Fence
      if (m_fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(device, m_fence, nullptr);
        m_fence = VK_NULL_HANDLE;
      }

      // 释放 Command 资源
      if (m_commandPool != VK_NULL_HANDLE)
      {
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
      }

      // 释放 Descriptor Pool
      if (m_descriptorPool != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
      }

      // 释放 Buffers
      auto &resources = ResourceSystem::instance();
      resources.destroyBuffer(m_paramsBuffer);
      resources.destroyBuffer(m_noiseDataSSBO);
      resources.destroyBuffer(m_splineDataSSBO);
      resources.destroyBuffer(m_blendedNoiseSSBO);
      resources.destroyBuffer(m_endIslandSSBO);
      resources.destroyBuffer(m_perlinSimplexSSBO);

      // 释放 Pipeline Layout
      if (m_pipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
      }

      // 释放 Descriptor Set Layouts
      if (m_set0Layout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_set0Layout, nullptr);
        m_set0Layout = VK_NULL_HANDLE;
      }
      if (m_set1Layout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_set1Layout, nullptr);
        m_set1Layout = VK_NULL_HANDLE;
      }

      // 释放 Phase 2 专用资源
      if (m_phase2ShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase2ShaderModule, nullptr);
        m_phase2ShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase2Pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase2Pipeline, nullptr);
        m_phase2Pipeline = VK_NULL_HANDLE;
      }
      if (m_phase2SetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase2SetLayout, nullptr);
        m_phase2SetLayout = VK_NULL_HANDLE;
      }
      if (m_phase2PipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase2PipelineLayout, nullptr);
        m_phase2PipelineLayout = VK_NULL_HANDLE;
      }
      // m_phase2Descriptor 由 m_descriptorPool 管理，无需单独释放

      // NOTE: Phase 1 Cache2D 已移至 VE 阶段，这里不再有 m_twoPhaseCache2dSSBO
      resources.destroyBuffer(m_densityOutputSSBO);
      resources.destroyBuffer(m_cache2dLayoutUBO);
      resources.destroyBuffer(m_densityConfigUBO);
      // m_coordDataUBO 已移除，CoordData 现在使用 Push Constants
      resources.destroyBuffer(m_coordLutUBO);

      // 释放 3D 缓存资源 (Interpolated / CacheAllInCell)
      if (m_phase1InterpShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase1InterpShaderModule, nullptr);
        m_phase1InterpShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase1InterpPipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase1InterpPipeline, nullptr);
        m_phase1InterpPipeline = VK_NULL_HANDLE;
      }

      // 释放 Phase 1 Interp 专用资源 (扁平化架构)
      if (m_phase1InterpSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase1InterpSetLayout, nullptr);
        m_phase1InterpSetLayout = VK_NULL_HANDLE;
      }
      if (m_phase1InterpPipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase1InterpPipelineLayout, nullptr);
        m_phase1InterpPipelineLayout = VK_NULL_HANDLE;
      }
      // m_phase1InterpDescriptor 由 m_descriptorPool 管理，无需单独释放

      // 扁平化架构的新资源
      resources.destroyBuffer(m_phase1TaskSSBO);
      resources.destroyBuffer(m_phase1PrefixSumSSBO);
      resources.destroyBuffer(m_phase1IndirectBuffer);
      resources.destroyBuffer(m_phase1GlobalConfigUBO);
      resources.destroyBuffer(m_columnInfoSSBO);

      // Phase 2 扁平化架构资源
      resources.destroyBuffer(m_phase2TaskSSBO);
      resources.destroyBuffer(m_phase2PrefixSumSSBO);
      resources.destroyBuffer(m_phase2IndirectBuffer);
      resources.destroyBuffer(m_phase2GlobalConfigUBO);

      resources.destroyBuffer(m_interpCacheSSBO);
      resources.destroyBuffer(m_cacheAllInCellSSBO);
      resources.destroyBuffer(m_interpConfigUBO);

      // 释放 Biome BVH 资源
      resources.destroyBuffer(m_biomeBVHSSBO);
      resources.destroyBuffer(m_biomeOutputSSBO);
      m_enableBiomeOutput = false;

      // 释放 Depth 噪声输出资源 (Aquifer/OreVein SSBO 已移除)
      resources.destroyBuffer(m_depthNoiseSSBO);
      m_enableDepthNoiseOutput = false;

      // 清空 Aquifer/OreVein/Climate IR 引用
      for (int i = 0; i < 4; i++)
        m_aquiferNoiseIRs[i] = nullptr;
      for (int i = 0; i < 3; i++)
        m_oreVeinNoiseIRs[i] = nullptr;
      for (int i = 0; i < 6; i++)
        m_climateIRs[i] = nullptr;

      // 释放合并的噪声 IR
      m_mergedNoiseIR.reset();

      // 释放 Phase 3 Block Generation 资源
      if (m_phase3ShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase3ShaderModule, nullptr);
        m_phase3ShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase3Pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase3Pipeline, nullptr);
        m_phase3Pipeline = VK_NULL_HANDLE;
      }
      if (m_phase3PipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase3PipelineLayout, nullptr);
        m_phase3PipelineLayout = VK_NULL_HANDLE;
      }
      if (m_phase3SetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_phase3SetLayout, nullptr);
        m_phase3SetLayout = VK_NULL_HANDLE;
      }
      // m_phase3Descriptor 由 m_descriptorPool 管理,无需单独释放
      m_phase3Descriptor = VK_NULL_HANDLE;
      resources.destroyBuffer(m_blockOutputSSBO);
      resources.destroyBuffer(m_regionParamsUBO);

      // 释放 Phase 3 扁平化架構 SSBO
      resources.destroyBuffer(m_phase3TaskSSBO);
      resources.destroyBuffer(m_phase3PrefixSumSSBO);
      resources.destroyBuffer(m_phase3IndirectBuffer);

      m_enableBlockGeneration = false;

      m_initialized = false;
      GPU_LOG_INFO("SectionGpuExecutor shutdown complete");
    }

    // ============================================================================
    // Aquifer/OreVein IR 设置
    // ============================================================================

    void SectionGpuExecutor::setAquiferOreVeinIRs(const DensityIR *aquiferIRs[4],
                                                  const DensityIR *oreVeinIRs[3])
    {
      for (int i = 0; i < 4; i++)
      {
        m_aquiferNoiseIRs[i] = aquiferIRs ? aquiferIRs[i] : nullptr;
      }
      for (int i = 0; i < 3; i++)
      {
        m_oreVeinNoiseIRs[i] = oreVeinIRs ? oreVeinIRs[i] : nullptr;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Set Aquifer/OreVein IRs: Aquifer={}{}{}{}, OreVein={}{}{}",
                   m_aquiferNoiseIRs[0] ? "1" : "0",
                   m_aquiferNoiseIRs[1] ? "1" : "0",
                   m_aquiferNoiseIRs[2] ? "1" : "0",
                   m_aquiferNoiseIRs[3] ? "1" : "0",
                   m_oreVeinNoiseIRs[0] ? "1" : "0",
                   m_oreVeinNoiseIRs[1] ? "1" : "0",
                   m_oreVeinNoiseIRs[2] ? "1" : "0");
    }

    // ============================================================================
    // Climate IR 设置
    // ============================================================================

    void SectionGpuExecutor::setClimateIRs(const DensityIR *climateIRs[6])
    {
      for (int i = 0; i < 6; i++)
      {
        m_climateIRs[i] = climateIRs ? climateIRs[i] : nullptr;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Set Climate IRs: {}{}{}{}{}{} (depth={} nodes)",
                   m_climateIRs[0] ? "1" : "0",
                   m_climateIRs[1] ? "1" : "0",
                   m_climateIRs[2] ? "1" : "0",
                   m_climateIRs[3] ? "1" : "0",
                   m_climateIRs[4] ? "1" : "0",
                   m_climateIRs[5] ? "1" : "0",
                   m_climateIRs[4] ? m_climateIRs[4]->nodes.size() : 0);
    }

    // ============================================================================
    // 缓存分析设置
    // ============================================================================

    void SectionGpuExecutor::setCacheAnalysis(const IRCacheAnalyzer *analyzer)
    {
      m_cacheAnalyzer = analyzer;
      if (analyzer)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Set cache analysis: %u custom Cache2D entries",
                     analyzer->getCustomCache2DCount());
      }
    }

    void SectionGpuExecutor::setRegionCache2DPool(GpuRegionCache2DPool *pool)
    {
      m_regionCache2dPool = pool;

      // 如果 Phase 1 Interp descriptor set 已创建，需要更新 binding 3
      if (m_phase1InterpDescriptor != VK_NULL_HANDLE && pool && pool->isInitialized())
      {
        VkDevice device = VulkanCore::instance().getDevice();

        VkDescriptorBufferInfo cache2dInfo = {pool->getBuffer(), 0,
                                              static_cast<VkDeviceSize>(pool->getBufferSize())};

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase1InterpDescriptor;
        write.dstBinding = 3;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &cache2dInfo;

        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);

        GPU_LOG_INFO("[SectionGpuExecutor] Updated Phase 1 Interp Cache2D binding (size={})",
                     pool->getBufferSize());
      }
    }

    // ============================================================================
    // 合并多个 IR 的噪声数据
    // ============================================================================

    std::unique_ptr<DensityIR> SectionGpuExecutor::createMergedNoiseIR(const DensityIR &mainIR)
    {
      auto mergedIR = std::make_unique<DensityIR>();

      // 合并策略: 按顺序追加所有 IR 的噪声数据，记录偏移量
      // 1. 主 IR (finalDensity)
      // 2. Aquifer IR (4个)
      // 3. OreVein IR (3个)
      // 4. Climate IR (6个，只有 depth 通常有数据)

      // === 合并主 IR ===
      m_mainIRNoiseOffset = 0;
      for (const auto &noise : mainIR.noiseData)
        mergedIR->noiseData.push_back(noise);
      for (const auto &blended : mainIR.blendedNoiseData)
        mergedIR->blendedNoiseData.push_back(blended);
      for (const auto &endIsland : mainIR.endIslandData)
        mergedIR->endIslandData.push_back(endIsland);
      for (const auto &perlinSimplex : mainIR.perlinSimplexData)
        mergedIR->perlinSimplexData.push_back(perlinSimplex);
      for (const auto &spline : mainIR.splines)
        mergedIR->splines.push_back(spline);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Main IR: noise=%zu, blended=%zu",
                    mainIR.noiseData.size(), mainIR.blendedNoiseData.size());

      // === 合并 Aquifer IR ===
      for (int i = 0; i < 4; i++)
      {
        if (m_aquiferNoiseIRs[i])
        {
          m_aquiferIRNoiseOffsets[i] = static_cast<uint32_t>(mergedIR->noiseData.size());
          for (const auto &noise : m_aquiferNoiseIRs[i]->noiseData)
            mergedIR->noiseData.push_back(noise);
          for (const auto &blended : m_aquiferNoiseIRs[i]->blendedNoiseData)
            mergedIR->blendedNoiseData.push_back(blended);
          for (const auto &endIsland : m_aquiferNoiseIRs[i]->endIslandData)
            mergedIR->endIslandData.push_back(endIsland);
          for (const auto &perlinSimplex : m_aquiferNoiseIRs[i]->perlinSimplexData)
            mergedIR->perlinSimplexData.push_back(perlinSimplex);
          for (const auto &spline : m_aquiferNoiseIRs[i]->splines)
            mergedIR->splines.push_back(spline);
        }
        else
        {
          m_aquiferIRNoiseOffsets[i] = 0;
        }
      }

      // === 合并 OreVein IR ===
      for (int i = 0; i < 3; i++)
      {
        if (m_oreVeinNoiseIRs[i])
        {
          m_oreVeinIRNoiseOffsets[i] = static_cast<uint32_t>(mergedIR->noiseData.size());
          for (const auto &noise : m_oreVeinNoiseIRs[i]->noiseData)
            mergedIR->noiseData.push_back(noise);
          for (const auto &blended : m_oreVeinNoiseIRs[i]->blendedNoiseData)
            mergedIR->blendedNoiseData.push_back(blended);
          for (const auto &endIsland : m_oreVeinNoiseIRs[i]->endIslandData)
            mergedIR->endIslandData.push_back(endIsland);
          for (const auto &perlinSimplex : m_oreVeinNoiseIRs[i]->perlinSimplexData)
            mergedIR->perlinSimplexData.push_back(perlinSimplex);
          for (const auto &spline : m_oreVeinNoiseIRs[i]->splines)
            mergedIR->splines.push_back(spline);
        }
        else
        {
          m_oreVeinIRNoiseOffsets[i] = 0;
        }
      }

      // === 合并 Climate IR ===
      for (int i = 0; i < 6; i++)
      {
        if (m_climateIRs[i])
        {
          m_climateIRNoiseOffsets[i] = static_cast<uint32_t>(mergedIR->noiseData.size());
          for (const auto &noise : m_climateIRs[i]->noiseData)
            mergedIR->noiseData.push_back(noise);
          for (const auto &blended : m_climateIRs[i]->blendedNoiseData)
            mergedIR->blendedNoiseData.push_back(blended);
          for (const auto &endIsland : m_climateIRs[i]->endIslandData)
            mergedIR->endIslandData.push_back(endIsland);
          for (const auto &perlinSimplex : m_climateIRs[i]->perlinSimplexData)
            mergedIR->perlinSimplexData.push_back(perlinSimplex);
          for (const auto &spline : m_climateIRs[i]->splines)
            mergedIR->splines.push_back(spline);

          if (m_climateIRs[i]->noiseData.size() > 0 || m_climateIRs[i]->blendedNoiseData.size() > 0)
          {
            GPU_LOG_DEBUG("[SectionGpuExecutor] Climate IR %d: noiseOffset=%u, noise=%zu, blended=%zu",
                          i, m_climateIRNoiseOffsets[i],
                          m_climateIRs[i]->noiseData.size(),
                          m_climateIRs[i]->blendedNoiseData.size());
          }
        }
        else
        {
          m_climateIRNoiseOffsets[i] = 0;
        }
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Merged IR: noise=%zu, blended=%zu, endIsland=%zu, perlinSimplex=%zu, splines=%zu",
                   mergedIR->noiseData.size(),
                   mergedIR->blendedNoiseData.size(),
                   mergedIR->endIslandData.size(),
                   mergedIR->perlinSimplexData.size(),
                   mergedIR->splines.size());

      return mergedIR;
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult SectionGpuExecutor::initialize(const DensityIR &ir,
                                             const SectionGpuExecutorConfig &config)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("SectionGpuExecutor already initialized");
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      if (!core.isInitialized())
      {
        GPU_LOG_ERROR("VulkanCore not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      m_config = config;
      GPU_LOG_INFO("Initializing SectionGpuExecutor...");
      GPU_LOG_INFO("[SectionGpuExecutor] Config: enableBiomeOutput={}, biomeSearchTree.entries.size={}",
                   m_config.enableBiomeOutput, ir.biomeSearchTree.entries.size());

      // 1. 创建 Descriptor Set Layouts
      GpuResult result = createDescriptorSetLayouts();
      if (result != GpuResult::Success)
        return result;

      // 2. 创建 Pipeline Layout
      result = createPipelineLayouts();
      if (result != GpuResult::Success)
        return result;

      // 3. 创建 Buffers
      result = createBuffers();
      if (result != GpuResult::Success)
        return result;

      // 4. 创建合并的噪声 IR 并上传
      // ========================================================================
      // 重要: 使用 IRCacheAnalyzer 的合并 IR (如果有)
      // 这确保了与 VE 阶段使用相同的数据合并顺序 (按 IRType 枚举顺序)
      // ========================================================================
      if (m_cacheAnalyzer)
      {
        m_mergedNoiseIR = m_cacheAnalyzer->createMergedNoiseIR();
        GPU_LOG_INFO("[SectionGpuExecutor] Using IRCacheAnalyzer's merged IR (unified order)");

        // 从 IRCacheAnalyzer 拷贝噪声偏移量 (按 IRType 枚举顺序)
        const auto &cache2dResult = m_cacheAnalyzer->getCache2DResult();

        // Aquifer IR 偏移量 (对应 IRType 8, 9, 10, 11)
        m_aquiferIRNoiseOffsets[0] = cache2dResult.getNoiseOffset(IRType::BarrierNoise); // IRType 10
        m_aquiferIRNoiseOffsets[1] = cache2dResult.getNoiseOffset(IRType::Floodedness);  // IRType 9
        m_aquiferIRNoiseOffsets[2] = cache2dResult.getNoiseOffset(IRType::FluidSpread);  // IRType 11
        m_aquiferIRNoiseOffsets[3] = cache2dResult.getNoiseOffset(IRType::LavaNoise);    // IRType 8
        GPU_LOG_INFO("[SectionGpuExecutor] Aquifer noise offsets: barrier=%u, flood=%u, spread=%u, lava=%u",
                     m_aquiferIRNoiseOffsets[0], m_aquiferIRNoiseOffsets[1],
                     m_aquiferIRNoiseOffsets[2], m_aquiferIRNoiseOffsets[3]);

        // OreVein IR 偏移量 (对应 IRType 12, 13, 14)
        m_oreVeinIRNoiseOffsets[0] = cache2dResult.getNoiseOffset(IRType::VeinToggle); // IRType 12
        m_oreVeinIRNoiseOffsets[1] = cache2dResult.getNoiseOffset(IRType::VeinRidged); // IRType 13
        m_oreVeinIRNoiseOffsets[2] = cache2dResult.getNoiseOffset(IRType::VeinGap);    // IRType 14
        GPU_LOG_INFO("[SectionGpuExecutor] OreVein noise offsets: toggle=%u, ridged=%u, gap=%u",
                     m_oreVeinIRNoiseOffsets[0], m_oreVeinIRNoiseOffsets[1], m_oreVeinIRNoiseOffsets[2]);

        // Climate IR 偏移量 (主要用于 depth)
        for (int i = 0; i < 6; i++)
        {
          // Temperature=0, Vegetation=1, Continentalness=2, Erosion=3, Ridges=4 (=> offset used for Depth)
          // 但 Climate IR 数组顺序不同，需要映射
          // Climate array: [Temperature, Vegetation, Continentalness, Erosion, Depth, Offset(unused)]
          // IRType: Temperature=0, Vegetation=1, Continentalness=2, Erosion=3, Ridges=4, ..., Depth=16
          if (i < 4)
          {
            m_climateIRNoiseOffsets[i] = cache2dResult.getNoiseOffset(static_cast<IRType>(i));
          }
          else if (i == 4)
          {
            m_climateIRNoiseOffsets[i] = cache2dResult.getNoiseOffset(IRType::Depth); // IRType 16
          }
          else
          {
            m_climateIRNoiseOffsets[i] = 0; // unused
          }
        }
        GPU_LOG_INFO("[SectionGpuExecutor] Climate noise offsets: T=%u, V=%u, C=%u, E=%u, D=%u",
                     m_climateIRNoiseOffsets[0], m_climateIRNoiseOffsets[1],
                     m_climateIRNoiseOffsets[2], m_climateIRNoiseOffsets[3], m_climateIRNoiseOffsets[4]);
      }
      else
      {
        // Fallback: 使用旧的合并逻辑 (仅用于兼容性)
        m_mergedNoiseIR = createMergedNoiseIR(ir);
        GPU_LOG_WARN("[SectionGpuExecutor] Using legacy merged IR (setCacheAnalysis not called)");
      }
      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("Failed to create merged noise IR");
        return GpuResult::ErrorInvalidParameter;
      }
      result = uploadNoiseData(*m_mergedNoiseIR);
      if (result != GpuResult::Success)
        return result;

      // 4.5 初始化 Biome BVH 和输出 SSBO (使用原始 ir 参数)
      result = initializeBiomeResources(ir);
      if (result != GpuResult::Success)
        return result;

      // 5. 创建两阶段调度资源 (Pipeline 等资源在这里创建)
      result = createTwoPhaseResources(ir);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create two-phase resources");
        return result;
      }
      GPU_LOG_INFO("[SectionGpuExecutor] Two-phase dispatch enabled");

      m_initialized = true;
      GPU_LOG_INFO("SectionGpuExecutor initialized successfully");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 Descriptor Set Layouts
    // ============================================================================

    GpuResult SectionGpuExecutor::createDescriptorSetLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // Set 0: 每帧变化的数据 (Phase 2 Shader bindings)
      // 与 ir_compiler.cpp emitBindingsPhase2() 生成的 Shader 绑定一致:
      // binding 0: DensityConfig (UBO) - 采样配置
      // binding 1: InterpLayout (UBO) - Interpolated 布局参数 (动态 Y 区间)
      // binding 2: DensityOutput (SSBO) - 密度输出
      // binding 3: Cache2DData (SSBO) - Cache2D 输入
      // binding 4: Cache2DLayout (UBO) - Cache2D 布局
      // binding 5: CoordLUT (UBO) - 坐标查找表
      // binding 6: InterpCache (SSBO) - Interpolated 缓存 (可选)
      // binding 7: CacheAllInCell (SSBO) - CacheAllInCell 缓存 (可选)
      // binding 8: BiomeOutput (SSBO) - 群系输出 (如果启用)
      std::vector<VkDescriptorSetLayoutBinding> set0Bindings = {
          // binding 0: DensityConfig UBO
          {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 1: InterpLayout UBO (动态 Y 区间参数)
          {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: DensityOutput SSBO
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: Cache2D SSBO (Phase 1 输出)
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 4: Cache2DLayout UBO
          {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 5: CoordLUT UBO
          {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 6: InterpCache SSBO (可选)
          {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 7: CacheAllInCell SSBO (可选)
          {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 8: BiomeOutput SSBO (如果启用)
          {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};

      VkDescriptorSetLayoutCreateInfo set0Info = {};
      set0Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set0Info.bindingCount = static_cast<uint32_t>(set0Bindings.size());
      set0Info.pBindings = set0Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set0Info, nullptr, &m_set0Layout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Set 0 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // Set 1: 静态噪声数据 + BVH 数据
      // binding 0-4: 噪声数据 (与 VEGpuExecutor 共享)
      // binding 5: BiomeBVH SSBO (如果启用群系输出)
      std::vector<VkDescriptorSetLayoutBinding> set1Bindings = {
          {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 5: BiomeBVH SSBO
          {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};

      VkDescriptorSetLayoutCreateInfo set1Info = {};
      set1Info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set1Info.bindingCount = static_cast<uint32_t>(set1Bindings.size());
      set1Info.pBindings = set1Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set1Info, nullptr, &m_set1Layout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Set 1 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段 (VerticalExistenceGpuExecutor)
      //       这里只保留 Phase 1 Interp 专用 Descriptor Set Layout
      // ========================================================================

      // ========================================================================
      // Phase 1 Interp 专用 Descriptor Set Layout (扁平化架构)
      // 与 ir_compiler.cpp compilePhase1InterpShader() 生成的 Shader 绑定一致:
      //   binding 0: TaskBuffer SSBO (ColumnInterpTask[])
      //   binding 1: PrefixSumBuffer SSBO (uint32_t[])
      //   binding 2: InterpOutput SSBO (float[] 角点输出)
      //   binding 3: Cache2DPool SSBO (来自 VE 阶段预计算)
      //   binding 4: GlobalConfig UBO (NoiseSettings 等)
      // ========================================================================
      std::vector<VkDescriptorSetLayoutBinding> phase1InterpBindings = {
          // binding 0: TaskBuffer SSBO (ColumnInterpTask[])
          {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 1: PrefixSumBuffer SSBO (uint32_t[])
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: InterpOutput SSBO (float[] 输出)
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: Cache2DPool SSBO (VE 阶段预计算的 Cache2D 数据)
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 4: GlobalConfig UBO
          {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};

      VkDescriptorSetLayoutCreateInfo phase1InterpInfo = {};
      phase1InterpInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      phase1InterpInfo.bindingCount = static_cast<uint32_t>(phase1InterpBindings.size());
      phase1InterpInfo.pBindings = phase1InterpBindings.data();

      if (vkCreateDescriptorSetLayout(device, &phase1InterpInfo, nullptr, &m_phase1InterpSetLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 1 Interp set layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("Descriptor set layouts created (Set0, Set1, Phase1Interp)");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 Pipeline Layout
    // ============================================================================

    GpuResult SectionGpuExecutor::createPipelineLayouts()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      VkDescriptorSetLayout layouts[] = {m_set0Layout, m_set1Layout};

      // Push Constants Range (Phase 2 和 Phase 3 共用)
      // Phase 2 布局 (高精度坐标):
      //   - sectionWorldPos (ivec4, 16 bytes)
      //   - absInt (ivec3) + columnSlotIndex (16 bytes)
      //   - absFrac (vec3) + pad (16 bytes)
      //   总计: 48 bytes
      // Phase 3 布局: sectionWorldX(4) + sectionWorldY(4) + sectionWorldZ(4) + sectionIndex(4) = 16 bytes
      // 使用最大值 48 bytes
      VkPushConstantRange pushConstantRange = {};
      pushConstantRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
      pushConstantRange.offset = 0;
      pushConstantRange.size = 48; // Phase 2 需要 48 bytes (高精度坐标)

      VkPipelineLayoutCreateInfo layoutInfo = {};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = 2;
      layoutInfo.pSetLayouts = layouts;
      layoutInfo.pushConstantRangeCount = 1;
      layoutInfo.pPushConstantRanges = &pushConstantRange;

      if (vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_pipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // NOTE: Phase 1 Cache2D Pipeline Layout 已移除（VE 阶段处理）
      // 仅保留 Phase 1 Interp Pipeline Layout

      // ========================================================================
      // Phase 1 Interp 专用 Pipeline Layout (Set 0: Phase 1 Interp 专用, Set 1: 共享噪声数据)
      // ========================================================================
      VkDescriptorSetLayout phase1InterpLayouts[] = {m_phase1InterpSetLayout, m_set1Layout};
      VkPipelineLayoutCreateInfo phase1InterpLayoutInfo = {};
      phase1InterpLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      phase1InterpLayoutInfo.setLayoutCount = 2; // 两个 Set
      phase1InterpLayoutInfo.pSetLayouts = phase1InterpLayouts;
      phase1InterpLayoutInfo.pushConstantRangeCount = 0;
      phase1InterpLayoutInfo.pPushConstantRanges = nullptr;

      if (vkCreatePipelineLayout(device, &phase1InterpLayoutInfo, nullptr, &m_phase1InterpPipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create Phase 1 Interp pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      GPU_LOG_DEBUG("Pipeline layouts created (main, Phase1Interp)");
      return GpuResult::Success;
    }

    // ============================================================================
    // 创建 Buffers
    // ============================================================================

    GpuResult SectionGpuExecutor::createBuffers()
    {
      auto &core = VulkanCore::instance();
      auto &resources = ResourceSystem::instance();
      VkDevice device = core.getDevice();

      // 参数 UBO (批处理参数)
      VkDeviceSize paramsSize = sizeof(SectionGenParamsUBO) * SECTION_BATCH_MAX;
      GpuResult result = resources.createUniformBuffer(paramsSize, &m_paramsBuffer);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create params buffer");
        return result;
      }

      // 创建 Command Pool
      VkCommandPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value();

      if (vkCreateCommandPool(device, &poolInfo, nullptr, &m_commandPool) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create command pool");
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 分配 Command Buffer
      VkCommandBufferAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_commandPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = 1;

      if (vkAllocateCommandBuffers(device, &allocInfo, &m_commandBuffer) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate command buffer");
        return GpuResult::ErrorCommandBufferFailed;
      }

      // 创建 Fence
      VkFenceCreateInfo fenceInfo = {};
      fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (vkCreateFence(device, &fenceInfo, nullptr, &m_fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create fence");
        return GpuResult::ErrorFenceSignalFailed;
      }

      // 创建 Descriptor Pool
      VkDescriptorPoolSize poolSizes[] = {
          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64},
          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 256}};

      VkDescriptorPoolCreateInfo dpInfo = {};
      dpInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      dpInfo.maxSets = 64;
      dpInfo.poolSizeCount = 2;
      dpInfo.pPoolSizes = poolSizes;

      if (vkCreateDescriptorPool(device, &dpInfo, nullptr, &m_descriptorPool) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to create descriptor pool");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // 分配 Set 0 Descriptor
      VkDescriptorSetAllocateInfo set0AllocInfo = {};
      set0AllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      set0AllocInfo.descriptorPool = m_descriptorPool;
      set0AllocInfo.descriptorSetCount = 1;
      set0AllocInfo.pSetLayouts = &m_set0Layout;

      if (vkAllocateDescriptorSets(device, &set0AllocInfo, &m_set0Descriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate Set 0 descriptor");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // NOTE: Phase 1 Cache2D Descriptor Set 已移除（VE 阶段处理）

      // 分配 Phase 1 Interp Descriptor Set
      VkDescriptorSetAllocateInfo phase1InterpAllocInfo = {};
      phase1InterpAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      phase1InterpAllocInfo.descriptorPool = m_descriptorPool;
      phase1InterpAllocInfo.descriptorSetCount = 1;
      phase1InterpAllocInfo.pSetLayouts = &m_phase1InterpSetLayout;

      if (vkAllocateDescriptorSets(device, &phase1InterpAllocInfo, &m_phase1InterpDescriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate Phase 1 Interp descriptor");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      GPU_LOG_DEBUG("Buffers and command resources created");
      return GpuResult::Success;
    }

    // ============================================================================
    // 初始化 Biome 资源 (BVH + Output SSBO)
    // ============================================================================

    GpuResult SectionGpuExecutor::initializeBiomeResources(const DensityIR &ir)
    {
      if (!m_config.enableBiomeOutput || ir.biomeSearchTree.entries.empty())
      {
        GPU_LOG_DEBUG("Biome resources not needed: enableBiomeOutput={}, entries={}",
                      m_config.enableBiomeOutput, ir.biomeSearchTree.entries.size());
        return GpuResult::Success;
      }

      auto &resources = ResourceSystem::instance();
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      GPU_LOG_INFO("[SectionGpuExecutor] Building Biome BVH from {} entries...",
                   ir.biomeSearchTree.entries.size());

      // 构建 BVH
      auto bvhData = packBiomeBVHData(ir.biomeSearchTree, 8);
      auto stats = BiomeBVHBuilder::getLastBuildStats();
      GPU_LOG_INFO("[SectionGpuExecutor] BVH built: {} nodes, {} entries, {} bytes, max depth {}",
                   stats.nodeCount, stats.entryCount, stats.totalBytes, stats.maxDepth);

      // 创建 BVH SSBO
      GpuResult bvhResult = resources.createStorageBuffer(bvhData.size(), &m_biomeBVHSSBO);
      if (bvhResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create BVH SSBO");
        return bvhResult;
      }

      // 创建 BiomeOutput SSBO (需要可读回，用于 CPU 读取 biome 结果)
      // 每个 Section 有 64 个 quart (4×4×4)，每个 quart 一个 uint32 biome ID
      size_t biomeOutputSize = SECTION_BATCH_MAX * 64 * sizeof(uint32_t);
      bvhResult = resources.createReadbackBuffer(biomeOutputSize, &m_biomeOutputSSBO);
      if (bvhResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create BiomeOutput SSBO");
        return bvhResult;
      }

      // 上传 BVH 数据
      vkResetCommandBuffer(m_commandBuffer, 0);

      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      if (vkBeginCommandBuffer(m_commandBuffer, &beginInfo) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to begin command buffer for BVH upload");
        return GpuResult::ErrorCommandBufferFailed;
      }

      bvhResult = resources.uploadToBuffer(m_commandBuffer, bvhData.data(), bvhData.size(),
                                           m_biomeBVHSSBO.buffer, 0);
      if (bvhResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to upload BVH data");
        return bvhResult;
      }

      vkEndCommandBuffer(m_commandBuffer);

      // 提交并等待
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      vkResetFences(device, 1, &m_fence);
      if (vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to submit BVH upload command");
        return GpuResult::ErrorSubmitFailed;
      }

      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      // 更新 Set 1 Descriptor (绑定 BVH)
      if (m_biomeBVHSSBO.isValid())
      {
        VkDescriptorBufferInfo bvhBufferInfo = {
            m_biomeBVHSSBO.buffer, 0, m_biomeBVHSSBO.size};

        VkWriteDescriptorSet bvhWrite = {};
        bvhWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        bvhWrite.dstSet = m_set1Descriptor;
        bvhWrite.dstBinding = 5; // BVH binding
        bvhWrite.descriptorCount = 1;
        bvhWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bvhWrite.pBufferInfo = &bvhBufferInfo;

        vkUpdateDescriptorSets(device, 1, &bvhWrite, 0, nullptr);
      }

      // 更新 Set 0 Descriptor (绑定 BiomeOutput)
      if (m_biomeOutputSSBO.isValid())
      {
        VkDescriptorBufferInfo biomeBufferInfo = {
            m_biomeOutputSSBO.buffer, 0, m_biomeOutputSSBO.size};

        VkWriteDescriptorSet biomeWrite = {};
        biomeWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        biomeWrite.dstSet = m_set0Descriptor;
        biomeWrite.dstBinding = 8; // BiomeOutput binding
        biomeWrite.descriptorCount = 1;
        biomeWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        biomeWrite.pBufferInfo = &biomeBufferInfo;

        vkUpdateDescriptorSets(device, 1, &biomeWrite, 0, nullptr);
      }

      m_enableBiomeOutput = true;
      GPU_LOG_INFO("[SectionGpuExecutor] Biome BVH and output SSBO initialized");

      return GpuResult::Success;
    }

    // ============================================================================
    // 上传噪声数据
    // ============================================================================

    GpuResult SectionGpuExecutor::uploadNoiseData(const DensityIR &ir)
    {
      auto &resources = ResourceSystem::instance();
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 使用 GpuDataPacker 打包噪声数据 (静态方法)
      auto noiseData = GpuDataPacker::packNoiseData(ir);
      auto splineData = GpuDataPacker::packSplineData(ir);
      auto blendedData = GpuDataPacker::packBlendedNoiseData(ir);
      auto endIslandData = GpuDataPacker::packEndIslandNoiseData(ir);
      auto perlinData = GpuDataPacker::packPerlinSimplexNoiseData(ir);

      // 创建所有需要的 SSBO
      if (!noiseData.empty())
      {
        GpuResult result = resources.createStorageBuffer(noiseData.size(), &m_noiseDataSSBO);
        if (result != GpuResult::Success)
          return result;
      }

      if (!splineData.empty())
      {
        GpuResult result = resources.createStorageBuffer(splineData.size(), &m_splineDataSSBO);
        if (result != GpuResult::Success)
          return result;
      }

      if (!blendedData.empty())
      {
        GpuResult result = resources.createStorageBuffer(blendedData.size(), &m_blendedNoiseSSBO);
        if (result != GpuResult::Success)
          return result;
      }

      if (!endIslandData.empty())
      {
        GpuResult result = resources.createStorageBuffer(endIslandData.size(), &m_endIslandSSBO);
        if (result != GpuResult::Success)
          return result;
      }

      if (!perlinData.empty())
      {
        GpuResult result = resources.createStorageBuffer(perlinData.size(), &m_perlinSimplexSSBO);
        if (result != GpuResult::Success)
          return result;
      }

      // ==========================================================================
      // 使用 Staging Buffer 上传数据
      // ==========================================================================

      // 计算总上传数据量
      size_t totalUploadSize = noiseData.size() + splineData.size() + blendedData.size() + endIslandData.size() + perlinData.size();

      if (totalUploadSize > 0)
      {
        // 开始录制 command buffer
        vkResetCommandBuffer(m_commandBuffer, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

        if (vkBeginCommandBuffer(m_commandBuffer, &beginInfo) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("Failed to begin command buffer for noise data upload");
          return GpuResult::ErrorCommandBufferFailed;
        }

        // 上传每种噪声数据
        GpuResult uploadResult = GpuResult::Success;

        if (!noiseData.empty() && m_noiseDataSSBO.isValid())
        {
          uploadResult = resources.uploadToBuffer(m_commandBuffer,
                                                  noiseData.data(), noiseData.size(), m_noiseDataSSBO.buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload noise data");
            return uploadResult;
          }
        }

        if (!splineData.empty() && m_splineDataSSBO.isValid())
        {
          uploadResult = resources.uploadToBuffer(m_commandBuffer,
                                                  splineData.data(), splineData.size(), m_splineDataSSBO.buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload spline data");
            return uploadResult;
          }
        }

        if (!blendedData.empty() && m_blendedNoiseSSBO.isValid())
        {
          uploadResult = resources.uploadToBuffer(m_commandBuffer,
                                                  blendedData.data(), blendedData.size(), m_blendedNoiseSSBO.buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload blended noise data");
            return uploadResult;
          }
        }

        if (!endIslandData.empty() && m_endIslandSSBO.isValid())
        {
          uploadResult = resources.uploadToBuffer(m_commandBuffer,
                                                  endIslandData.data(), endIslandData.size(), m_endIslandSSBO.buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload end island data");
            return uploadResult;
          }
        }

        if (!perlinData.empty() && m_perlinSimplexSSBO.isValid())
        {
          uploadResult = resources.uploadToBuffer(m_commandBuffer,
                                                  perlinData.data(), perlinData.size(), m_perlinSimplexSSBO.buffer, 0);
          if (uploadResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("Failed to upload perlin/simplex data");
            return uploadResult;
          }
        }

        // 结束 command buffer
        vkEndCommandBuffer(m_commandBuffer);

        // 提交并等待完成
        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &m_commandBuffer;

        vkResetFences(device, 1, &m_fence);
        if (vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("Failed to submit noise data upload command");
          return GpuResult::ErrorSubmitFailed;
        }

        vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

        GPU_LOG_INFO("[SectionGpuExecutor] Noise data uploaded: {} KB total "
                     "(noise={} KB, spline={} KB, blended={} KB, endIsland={} KB, perlin={} KB)",
                     totalUploadSize / 1024,
                     noiseData.size() / 1024, splineData.size() / 1024,
                     blendedData.size() / 1024, endIslandData.size() / 1024,
                     perlinData.size() / 1024);
      }

      // 分配 Set 1 Descriptor
      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_set1Layout;

      if (vkAllocateDescriptorSets(core.getDevice(), &allocInfo, &m_set1Descriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to allocate Set 1 descriptor");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // 更新 Set 1 Descriptor (绑定噪声数据)
      updateSet1DescriptorsImpl(core.getDevice(), m_set1Descriptor,
                                m_noiseDataSSBO, m_splineDataSSBO, m_blendedNoiseSSBO,
                                m_endIslandSSBO, m_perlinSimplexSSBO);

      // ==========================================================================
      // Biome 初始化已移至 initialize() 函数，使用原始 ir 参数
      // ==========================================================================

      GPU_LOG_DEBUG("Noise data uploaded");
      return GpuResult::Success;
    }

    // ============================================================================
    // 上传 Biome BVH 数据
    // ============================================================================

    GpuResult SectionGpuExecutor::uploadBiomeBVHData(const void *bvhData, size_t bvhDataSize)
    {
      if (!m_config.enableBiomeOutput)
      {
        GPU_LOG_WARN("uploadBiomeBVHData called but enableBiomeOutput is false");
        return GpuResult::Success;
      }

      if (bvhData == nullptr || bvhDataSize == 0)
      {
        GPU_LOG_ERROR("Invalid BVH data");
        return GpuResult::ErrorInvalidParameter;
      }

      auto &resources = ResourceSystem::instance();
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 创建 BVH SSBO
      GpuResult result = resources.createStorageBuffer(bvhDataSize, &m_biomeBVHSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to create BVH SSBO");
        return result;
      }

      // 使用 staging buffer 上传 BVH 数据
      // 需要重新录制 command buffer
      vkResetCommandBuffer(m_commandBuffer, 0);

      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      if (vkBeginCommandBuffer(m_commandBuffer, &beginInfo) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to begin command buffer for BVH upload");
        return GpuResult::ErrorCommandBufferFailed;
      }

      result = resources.uploadToBuffer(m_commandBuffer, bvhData, bvhDataSize,
                                        m_biomeBVHSSBO.buffer, 0);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("Failed to upload BVH data");
        return result;
      }

      vkEndCommandBuffer(m_commandBuffer);

      // 提交并等待
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      vkResetFences(device, 1, &m_fence);
      if (vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to submit BVH upload command");
        return GpuResult::ErrorSubmitFailed;
      }

      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      // 更新 Set 1 Descriptor 绑定 BVH SSBO (binding 5)
      if (m_biomeBVHSSBO.isValid())
      {
        VkDescriptorBufferInfo bvhBufferInfo = {
            m_biomeBVHSSBO.buffer, 0, m_biomeBVHSSBO.size};

        VkWriteDescriptorSet bvhWrite = {};
        bvhWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        bvhWrite.dstSet = m_set1Descriptor;
        bvhWrite.dstBinding = 5; // BVH binding
        bvhWrite.descriptorCount = 1;
        bvhWrite.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bvhWrite.pBufferInfo = &bvhBufferInfo;

        vkUpdateDescriptorSets(device, 1, &bvhWrite, 0, nullptr);
        GPU_LOG_DEBUG("BVH descriptor binding updated");
      }

      m_enableBiomeOutput = true;
      GPU_LOG_INFO("[SectionGpuExecutor] BVH data uploaded: {} bytes", bvhDataSize);

      return GpuResult::Success;
    }

    // 辅助函数：更新 Set 1 描述符
    static void updateSet1DescriptorsImpl(VkDevice device, VkDescriptorSet set1,
                                          const GpuBuffer &noise, const GpuBuffer &spline,
                                          const GpuBuffer &blended, const GpuBuffer &endIsland,
                                          const GpuBuffer &perlin)
    {
      VkDescriptorBufferInfo bufferInfos[5] = {};
      VkWriteDescriptorSet writes[5] = {};
      int writeCount = 0;

      auto addWrite = [&](uint32_t binding, const GpuBuffer &buf)
      {
        if (buf.isValid())
        {
          bufferInfos[writeCount] = {buf.buffer, 0, buf.size};
          writes[writeCount].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          writes[writeCount].dstSet = set1;
          writes[writeCount].dstBinding = binding;
          writes[writeCount].descriptorCount = 1;
          writes[writeCount].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          writes[writeCount].pBufferInfo = &bufferInfos[writeCount];
          writeCount++;
        }
      };

      addWrite(0, noise);
      addWrite(1, spline);
      addWrite(2, blended);
      addWrite(3, endIsland);
      addWrite(4, perlin);

      if (writeCount > 0)
      {
        vkUpdateDescriptorSets(device, writeCount, writes, 0, nullptr);
      }
    }

    // ============================================================================
    // Execute
    // ============================================================================

    GpuResult SectionGpuExecutor::executeBatch(const ChunkColumnTaskGroup *columns, size_t columnCount,
                                               ChunkColumn **chunkColumns,
                                               void *outputBuffer, size_t outputOffset)
    {
      if (!m_initialized)
      {
        return GpuResult::ErrorNotInitialized;
      }

      // 检查设备是否已丢失
      if (m_deviceLost)
      {
        return GpuResult::ErrorDeviceLost;
      }

      if (columnCount == 0 || columnCount > SectionBatchLimits::MAX_COLUMNS_PER_BATCH)
      {
        return GpuResult::ErrorInvalidParameter;
      }

      // 计算总 Section 数量
      size_t totalSections = 0;
      for (size_t i = 0; i < columnCount; i++)
      {
        totalSections += columns[i].countReadySections();
      }

      if (totalSections == 0)
      {
        return GpuResult::Success; // 没有需要处理的 Section
      }

      if (totalSections > SectionBatchLimits::MAX_SECTIONS_PER_BATCH)
      {
        return GpuResult::ErrorInvalidParameter;
      }

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待上一次执行完成
      VkResult fenceWaitResult = vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
      if (fenceWaitResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkWaitForFences failed: VkResult = %d", static_cast<int>(fenceWaitResult));
        return GpuResult::ErrorSubmitFailed;
      }

      VkResult fenceResetResult = vkResetFences(device, 1, &m_fence);
      if (fenceResetResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkResetFences failed: VkResult = %d", static_cast<int>(fenceResetResult));
        return GpuResult::ErrorSubmitFailed;
      }

      // ========================================================================
      // 更新参数 UBO
      // ========================================================================
      // 注: Region 数据由 GpuGeneratorContext 调度层在执行 Section 批次前
      // 通过 VerticalExistenceGpuExecutor 计算并填充到 Region Pool

      void *paramsData = ResourceSystem::instance().mapBuffer(m_paramsBuffer);
      if (!paramsData)
      {
        GPU_LOG_ERROR("Failed to map params buffer");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // 展平 Column 数据到 Section 参数
      auto *params = static_cast<SectionGenParamsUBO *>(paramsData);
      size_t sectionIdx = 0;

      for (size_t col = 0; col < columnCount; col++)
      {
        const auto &group = columns[col];
        uint32_t readyMask = group.getReadySectionMask();

        // 计算此 Chunk 的 Region 依赖 (每个 Column 计算一次)
        SectionRegionDependency dep;
        SectionRegionParams regionParams;

        if (m_regionCache2dPool)
        {
          // 使用 Region Pool 模式
          dep = SectionSchedulingHelper::computeDependency(
              group.chunkX, group.chunkZ, 0, m_regionCache2dPool);
          regionParams = buildSectionRegionParams(dep);
        }
        else
        {
          // 回退: 无 Region Pool, 设置为无效
          regionParams.currentChunkX = group.chunkX;
          regionParams.currentChunkZ = group.chunkZ;
          for (int i = 0; i < 4; i++)
          {
            regionParams.regionSlots[i] = -1;
            regionParams.regionBaseChunkX[i] = 0;
            regionParams.regionBaseChunkZ[i] = 0;
          }
        }

        for (int secY = 0; secY < SECTIONS_PER_COLUMN && sectionIdx < SECTION_BATCH_MAX; secY++)
        {
          if ((readyMask & (1u << secY)) == 0)
            continue;

          const auto &task = group.sections[secY];
          params[sectionIdx].sectionWorldX = group.chunkX * 16;
          params[sectionIdx].sectionWorldY = (secY - 4) * 16; // Section 0 = Y -64
          params[sectionIdx].sectionWorldZ = group.chunkZ * 16;
          params[sectionIdx].taskType = static_cast<int32_t>(task.taskType);
          params[sectionIdx].coarseSurfaceY = static_cast<int32_t>(group.veData.surfaceY);
          params[sectionIdx].seaLevel = m_config.seaLevel;
          params[sectionIdx].minWorldY = m_config.minWorldY;
          params[sectionIdx].maxWorldY = m_config.maxWorldY;
          params[sectionIdx].sectionIndex = static_cast<uint32_t>(sectionIdx);

          // Region Pool 参数
          params[sectionIdx].currentChunkX = regionParams.currentChunkX;
          params[sectionIdx].currentChunkZ = regionParams.currentChunkZ;

          // 4 个 Region Slot
          for (int i = 0; i < 4; i++)
          {
            params[sectionIdx].regionSlots[i] = regionParams.regionSlots[i];
          }

          // 8 个 Region 基准 Chunk 坐标 (X, Z 交替)
          for (int i = 0; i < 4; i++)
          {
            params[sectionIdx].regionBaseChunks[i * 2] = regionParams.regionBaseChunkX[i];
            params[sectionIdx].regionBaseChunks[i * 2 + 1] = regionParams.regionBaseChunkZ[i];
          }

          sectionIdx++;
        }
      }
      ResourceSystem::instance().unmapBuffer(m_paramsBuffer);

      // ========================================================================
      // 更新 Set 0 描述符 (每帧更新)
      // Phase 2 Shader 需要的 bindings:
      //   0: DensityConfig UBO
      //   1: InterpLayout UBO (动态 Y 区间参数)
      //   2: DensityOutput SSBO
      //   3: Cache2D SSBO
      //   4: Cache2DLayout UBO
      //   5: CoordLUT UBO
      // ========================================================================
      {
        std::vector<VkWriteDescriptorSet> writes;
        std::vector<VkDescriptorBufferInfo> bufferInfos;
        writes.reserve(10);
        bufferInfos.reserve(10);

        // binding 0: DensityConfig UBO
        if (m_densityConfigUBO.isValid())
        {
          bufferInfos.push_back({m_densityConfigUBO.buffer, 0, m_densityConfigUBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 1: InterpLayout UBO (动态 Y 区间参数)
        if (m_interpConfigUBO.isValid())
        {
          bufferInfos.push_back({m_interpConfigUBO.buffer, 0, m_interpConfigUBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 1;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 2: DensityOutput SSBO
        if (m_densityOutputSSBO.isValid())
        {
          bufferInfos.push_back({m_densityOutputSSBO.buffer, 0, m_densityOutputSSBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 2;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 3: Cache2D SSBO (来自 VE 阶段预计算)
        // 优先使用 RegionCache2DPool，回退到旧版 GpuCache2DPool
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          bufferInfos.push_back({m_regionCache2dPool->getBuffer(), 0,
                                 static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize())});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 3;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }
        else if (m_cache2dPool && m_cache2dPool->isInitialized())
        {
          bufferInfos.push_back({m_cache2dPool->getBuffer(), 0, m_cache2dPool->getBufferSize()});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 3;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 4: Cache2DLayout UBO
        if (m_cache2dLayoutUBO.isValid())
        {
          bufferInfos.push_back({m_cache2dLayoutUBO.buffer, 0, m_cache2dLayoutUBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 4;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 5: CoordLUT UBO
        if (m_coordLutUBO.isValid())
        {
          bufferInfos.push_back({m_coordLutUBO.buffer, 0, m_coordLutUBO.size});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_set0Descriptor;
          write.dstBinding = 5;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        if (!writes.empty())
        {
          vkUpdateDescriptorSets(VulkanCore::instance().getDevice(),
                                 static_cast<uint32_t>(writes.size()),
                                 writes.data(), 0, nullptr);
        }
      }

      // 录制 Command Buffer
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkResetCommandBuffer(m_commandBuffer, 0);
      vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

      // 绑定 Set 0 (Phase 2 资源)
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 0, 1, &m_set0Descriptor, 0, nullptr);

      // 绑定 Set 1 (噪声数据)
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 1, 1, &m_set1Descriptor, 0, nullptr);

      // 两阶段调度模式
      // Execute Phase 1 Interp (如果有 Interpolated 节点)
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段
      GPU_LOG_INFO("[SectionGpuExecutor] ===== BATCH START: %zu columns, %zu sections =====", columnCount, totalSections);
      {
        auto result = executeTwoPhaseDispatch(columns, columnCount);
        if (result != GpuResult::Success)
        {
          vkEndCommandBuffer(m_commandBuffer);
          return result;
        }
      }

      // ========================================================================
      // Phase 3: Block Generation (扁平化架構 - Indirect Dispatch)
      // ========================================================================

      if (m_enableBlockGeneration && m_phase3Pipeline != VK_NULL_HANDLE &&
          m_phase3Descriptor != VK_NULL_HANDLE &&
          m_phase3TaskSSBO.isValid() && m_phase3PrefixSumSSBO.isValid())
      {
        VmaAllocator allocator = core.getVmaAllocator();

        // ====================================================================
        // 構建 Phase 3 扁平化任務 (使用 FlatTaskBuilder 的數據)
        // ====================================================================
        // 注意: Phase 3 任務是基於 Phase 2 任務構建的
        // 從 m_flatTaskResult 獲取 blockGenTasks 和 blockGenPrefixSum

        if (m_flatTaskResult.blockGenTasks.empty())
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Phase 3: No block generation tasks available");
        }
        else
        {
          // 上傳 Task SSBO
          void *mappedTask = ResourceSystem::instance().mapBuffer(m_phase3TaskSSBO);
          if (mappedTask != nullptr)
          {
            size_t taskDataSize = m_flatTaskResult.blockGenTasks.size() * sizeof(SectionBlockTask);
            std::memcpy(mappedTask, m_flatTaskResult.blockGenTasks.data(), taskDataSize);
            ResourceSystem::instance().unmapBuffer(m_phase3TaskSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Task SSBO");
          }

          // 上傳 PrefixSum SSBO (帶元數據頭部)
          // 布局: { taskCount, totalBlocks, prefixSum[taskCount + 1] }
          void *mappedPrefixSum = ResourceSystem::instance().mapBuffer(m_phase3PrefixSumSSBO);
          if (mappedPrefixSum != nullptr)
          {
            uint32_t *prefixSumData = static_cast<uint32_t *>(mappedPrefixSum);

            // 頭部: taskCount, totalBlocks
            prefixSumData[0] = static_cast<uint32_t>(m_flatTaskResult.blockGenTasks.size()); // taskCount
            prefixSumData[1] = m_flatTaskResult.totalBlockGenBlocks;                         // totalBlocks

            // 前綴和數組 (從偏移 2 開始)
            size_t prefixSumArraySize = m_flatTaskResult.blockGenPrefixSum.size() * sizeof(uint32_t);
            std::memcpy(&prefixSumData[2], m_flatTaskResult.blockGenPrefixSum.data(), prefixSumArraySize);
            ResourceSystem::instance().unmapBuffer(m_phase3PrefixSumSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 PrefixSum SSBO");
          }

          // 上傳 Indirect Dispatch 參數
          void *mappedIndirect = ResourceSystem::instance().mapBuffer(m_phase3IndirectBuffer);
          if (mappedIndirect != nullptr)
          {
            VkDispatchIndirectCommand indirectCmd;
            indirectCmd.x = m_flatTaskResult.blockGenDispatch.groupCountX;
            indirectCmd.y = m_flatTaskResult.blockGenDispatch.groupCountY;
            indirectCmd.z = m_flatTaskResult.blockGenDispatch.groupCountZ;
            std::memcpy(mappedIndirect, &indirectCmd, sizeof(indirectCmd));
            ResourceSystem::instance().unmapBuffer(m_phase3IndirectBuffer);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Indirect Buffer");
          }

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 扁平化任務: %zu tasks, %u blocks, dispatch=(%u,%u,%u)",
                        m_flatTaskResult.blockGenTasks.size(),
                        m_flatTaskResult.totalBlockGenBlocks,
                        m_flatTaskResult.blockGenDispatch.groupCountX,
                        m_flatTaskResult.blockGenDispatch.groupCountY,
                        m_flatTaskResult.blockGenDispatch.groupCountZ);
        }

        // ====================================================================
        // 同時保留 Region Params UBO 填充 (用於兼容 SectionRegionParams)
        // ====================================================================
        if (m_regionParamsUBO.isValid() && m_regionPool != nullptr)
        {
          void *mappedUBO = nullptr;
          vmaMapMemory(allocator, m_regionParamsUBO.allocation, &mappedUBO);
          auto *paramsArray = static_cast<SectionRegionParamsGPU *>(mappedUBO);

          size_t phase3SectionIdx = 0;
          for (size_t col = 0; col < columnCount; col++)
          {
            const auto &group = columns[col];
            int32_t chunkX = group.chunkX;
            int32_t chunkZ = group.chunkZ;
            uint32_t readyMask = group.getReadySectionMask();

            // 獲取 Region 依賴 (同一 Column 共享)
            SectionRegionDependency dep;
            if (m_regionCache2dPool)
            {
              dep = SectionSchedulingHelper::computeDependency(chunkX, chunkZ, 0, m_regionCache2dPool);
            }

            // Region 參數
            int32_t regionSlots[4] = {-1, -1, -1, -1};
            int32_t regionBaseChunks[8] = {0};
            for (uint32_t i = 0; i < dep.regionCount && i < 4; i++)
            {
              const RegionPos &region = dep.requiredRegions[i];
              uint32_t slot = m_regionPool->getSlot(region);
              regionSlots[i] = (slot != REGION_INVALID_SLOT) ? static_cast<int32_t>(slot) : -1;
              regionBaseChunks[i * 2] = region.baseChunkX();
              regionBaseChunks[i * 2 + 1] = region.baseChunkZ();
            }

            for (int secY = 0; secY < SECTIONS_PER_COLUMN; secY++)
            {
              if ((readyMask & (1u << secY)) == 0)
                continue;

              SectionRegionParamsGPU &p = paramsArray[phase3SectionIdx];
              p.sectionWorldX = chunkX * 16;
              p.sectionWorldY = m_config.minWorldY + secY * 16;
              p.sectionWorldZ = chunkZ * 16;
              p.taskType = 0;
              p.seaLevel = m_config.seaLevel;
              p.minWorldY = m_config.minWorldY;
              p.maxWorldY = m_config.maxWorldY;
              p.coarseSurfaceY = 64;
              p.currentChunkX = chunkX;
              p.currentChunkZ = chunkZ;
              p.sectionIndex = static_cast<uint32_t>(phase3SectionIdx);
              p.columnSlotIdx = static_cast<uint32_t>(col);
              std::memcpy(p.regionSlots, regionSlots, sizeof(regionSlots));
              std::memcpy(p.regionBaseChunks, regionBaseChunks, sizeof(regionBaseChunks));

              phase3SectionIdx++;
            }
          }
          vmaUnmapMemory(allocator, m_regionParamsUBO.allocation);
        }

        // 清零 Block Output SSBO (打包模式需要初始化為 0，因為使用 atomicOr)
        vkCmdFillBuffer(m_commandBuffer, m_blockOutputSSBO.buffer, 0,
                        m_blockOutputSSBO.size, 0);

        // Fill → Shader Write 內存屏障
        VkMemoryBarrier fillBarrier = {};
        fillBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        fillBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        fillBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(m_commandBuffer,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &fillBarrier, 0, nullptr, 0, nullptr);

        // Phase 2 → Phase 3 內存屏障 (Density 讀取)
        VkMemoryBarrier barrier = {};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(m_commandBuffer,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);

        // 綁定 Phase 3 Pipeline 和 Descriptor Sets (Set 0 + Set 1)
        vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase3Pipeline);
        VkDescriptorSet phase3Sets[] = {m_phase3Descriptor, m_set1Descriptor};
        vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_phase3PipelineLayout, 0, 2, phase3Sets, 0, nullptr);

        // 無 Push Constants: taskCount 從 PrefixSum SSBO 讀取

        // Indirect Dispatch (扁平化架構)
        vkCmdDispatchIndirect(m_commandBuffer, m_phase3IndirectBuffer.buffer, 0);

        uint32_t taskCount = static_cast<uint32_t>(m_flatTaskResult.blockGenTasks.size());
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 block generation (扁平化): %u tasks, %u blocks",
                     taskCount, m_flatTaskResult.totalBlockGenBlocks);
      }

      vkEndCommandBuffer(m_commandBuffer);

      // 提交执行
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);
      if (submitResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("Failed to submit command buffer: VkResult = %d", static_cast<int>(submitResult));
        return GpuResult::ErrorSubmitFailed;
      }

      // ========================================================================
      // 如果启用了 Phase 3，等待 GPU 完成并复制 block 数据到 outputBuffer
      // ========================================================================
      if (m_enableBlockGeneration && outputBuffer != nullptr)
      {
        // 等待 GPU 完成
        VkResult waitResult = vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
        if (waitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 vkWaitForFences failed: VkResult = %d", static_cast<int>(waitResult));
          m_deviceLost = (waitResult == VK_ERROR_DEVICE_LOST);
          return GpuResult::ErrorDeviceLost;
        }

        VmaAllocator allocator = core.getVmaAllocator();

        // Map Block Output SSBO
        void *mappedBlocks = nullptr;
        vmaMapMemory(allocator, m_blockOutputSSBO.allocation, &mappedBlocks);

        // GPU 输出的是打包的 uint16 (每个 uint32 存储 2 个 block ID)
        // 布局与 CPU 端 uint16 数组兼容，可以直接 memcpy
        const uint16_t *gpuBlocks = static_cast<const uint16_t *>(mappedBlocks);
        uint8_t *outData = static_cast<uint8_t *>(outputBuffer) + outputOffset;

        // 遍历每个 Section，复制 blocks[] 到对应的 SectionData
        // SectionData 布局: Header (128 bytes) + blocks[4096] (8192 bytes) + ...
        // GPU 打包布局: [sectionIdx * 4096 + blockIdx] 直接是 uint16

        constexpr size_t SECTION_DATA_SIZE = 12416;             // SectionData 总大小
        constexpr size_t BLOCKS_OFFSET = 128;                   // Header 大小
        constexpr size_t BLOCKS_SIZE = 4096 * sizeof(uint16_t); // 8192 bytes

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < columnCount; col++)
        {
          const auto &group = columns[col];
          uint32_t readyMask = group.getReadySectionMask();

          for (int secY = 0; secY < 24; secY++)
          { // SECTIONS_PER_COLUMN
            if ((readyMask & (1u << secY)) == 0)
              continue;

            // GPU SSBO 偏移: sectionIdx * 4096 (uint16)
            const uint16_t *srcBlocks = gpuBlocks + outputSectionIdx * 4096;

            // OutputBuffer 偏移: sectionIdx * SECTION_DATA_SIZE + BLOCKS_OFFSET
            uint8_t *dstSection = outData + outputSectionIdx * SECTION_DATA_SIZE;
            uint16_t *dstBlocks = reinterpret_cast<uint16_t *>(dstSection + BLOCKS_OFFSET);

            // 直接 memcpy (打包布局与 uint16[] 兼容)
            std::memcpy(dstBlocks, srcBlocks, BLOCKS_SIZE);

            outputSectionIdx++;
          }
        }

        vmaUnmapMemory(allocator, m_blockOutputSSBO.allocation);

        GPU_LOG_DEBUG("[SectionGpuExecutor] Copied %u sections block data to output buffer",
                      outputSectionIdx);
      }

      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::waitIdle()
    {
      if (m_deviceLost)
      {
        return GpuResult::ErrorDeviceLost;
      }
      if (m_initialized && m_fence != VK_NULL_HANDLE)
      {
        auto &core = VulkanCore::instance();
        VkResult result = vkWaitForFences(core.getDevice(), 1, &m_fence, VK_TRUE, UINT64_MAX);
        if (result != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] waitIdle vkWaitForFences failed: VkResult = %d", static_cast<int>(result));
          m_deviceLost = (result == VK_ERROR_DEVICE_LOST);
          return (result == VK_ERROR_DEVICE_LOST) ? GpuResult::ErrorDeviceLost : GpuResult::ErrorFenceSignalFailed;
        }
      }
      return GpuResult::Success;
    }

    // ============================================================================
    // 两阶段调度实现
    // ============================================================================

    GpuResult SectionGpuExecutor::createTwoPhaseResources(const generator::DensityIR &ir)
    {
      GPU_LOG_INFO("[SectionGpuExecutor] Creating two-phase dispatch resources...");

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 编译 IR 获取 Phase 1 Shader 代码
      DensityIRCompiler compiler;
      IRCompilerConfig compilerConfig;

      // 设置 NoiseSettings 配置
      compilerConfig.noiseSettings.noiseSizeHorizontal = m_config.noiseSizeHorizontal;
      compilerConfig.noiseSettings.noiseSizeVertical = m_config.noiseSizeVertical;
      compilerConfig.noiseSettings.height = m_config.worldHeight;
      compilerConfig.noiseSettings.minY = m_config.minWorldY;

      // DEBUG: InterpCache 原始值调试输出 (已禁用)
      compilerConfig.debugOutputInterpCacheRaw = false;
      // GPU_LOG_INFO("[SectionGpuExecutor] DEBUG: debugOutputInterpCacheRaw = true");

      // 检查是否有 Aquifer/OreVein/Climate IR，启用对应的噪声输出
      bool hasAquiferIR = false;
      bool hasOreVeinIR = false;
      bool hasClimateIR = false;
      for (int i = 0; i < 4; i++)
      {
        if (m_aquiferNoiseIRs[i])
          hasAquiferIR = true;
      }
      for (int i = 0; i < 3; i++)
      {
        if (m_oreVeinNoiseIRs[i])
          hasOreVeinIR = true;
      }
      for (int i = 0; i < 6; i++)
      {
        if (m_climateIRs[i])
          hasClimateIR = true;
      }
      compilerConfig.enableAquiferNoiseOutput = hasAquiferIR;
      compilerConfig.enableOreVeinNoiseOutput = hasOreVeinIR;
      compilerConfig.enableDepthNoiseOutput = (m_climateIRs[4] != nullptr); // depth is index 4

      // 启用群系输出 (如果配置中启用且有 BiomeSearchTree 数据)
      compilerConfig.enableBiomeOutput = m_enableBiomeOutput;
      if (compilerConfig.enableBiomeOutput)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Biome output enabled in Phase 2 shader");
      }

      compiler.setConfig(compilerConfig);

      // 设置 Aquifer/OreVein IR 和噪声偏移量 (如果有)
      if (hasAquiferIR || hasOreVeinIR)
      {
        compiler.setAquiferOreVeinIRs(m_aquiferNoiseIRs, m_oreVeinNoiseIRs);
        // 设置噪声偏移量 (来自 createMergedNoiseIR 计算)
        compiler.setAquiferOreVeinNoiseOffsets(m_aquiferIRNoiseOffsets, m_oreVeinIRNoiseOffsets);
        GPU_LOG_INFO("[SectionGpuExecutor] Aquifer/OreVein noise enabled: Aquifer={}, OreVein={}",
                     hasAquiferIR, hasOreVeinIR);
      }

      // 设置 Climate IR 和噪声偏移量 (如果有)
      if (hasClimateIR)
      {
        compiler.setClimateIRs(m_climateIRs);
        compiler.setClimateNoiseOffsets(m_climateIRNoiseOffsets);
        GPU_LOG_INFO("[SectionGpuExecutor] Climate IR enabled (depth nodes={})",
                     m_climateIRs[4] ? m_climateIRs[4]->nodes.size() : 0);
      }

      // 设置全局缓存分析 (如果有)
      if (m_cacheAnalyzer)
      {
        compiler.setCacheAnalysis(&m_cacheAnalyzer->getCache2DResult(),
                                  &m_cacheAnalyzer->getCache3DResult(),
                                  &m_cacheAnalyzer->getIRSet(),
                                  IRType::FinalDensity);
        GPU_LOG_INFO("[SectionGpuExecutor] Cache analysis enabled: %u custom Cache2D, %zu interp, %zu cacheAll",
                     m_cacheAnalyzer->getCustomCache2DCount(),
                     m_cacheAnalyzer->getCache3DResult().interpEntries.size(),
                     m_cacheAnalyzer->getCache3DResult().cacheAllEntries.size());
      }

      auto compileResult = compiler.compile(ir);
      if (!compileResult.success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to compile IR: {}",
                      compileResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 更新配置
      m_config.customCache2dCount = compileResult.cache2dLayout.customNoiseCount;
      m_config.interpolatedNodeCount = compileResult.interpLayout.interpNodeCount;
      m_config.cacheAllInCellNodeCount = compileResult.cacheAllLayout.cacheAllNodeCount;

      GPU_LOG_INFO("[SectionGpuExecutor] Cache analysis: 2D custom={}, Interp={}, CacheAll={}",
                   m_config.customCache2dCount, m_config.interpolatedNodeCount,
                   m_config.cacheAllInCellNodeCount);

      // ========================================================================
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段 (VerticalExistenceGpuExecutor)
      //       Cache2D 数据直接从 GpuCache2DPool 读取
      // ========================================================================

      // ========================================================================
      // Phase 1 Interpolated Shader (如果有 Interpolated 节点)
      // ========================================================================

      if (!compileResult.phase1InterpGlslCode.empty() && compileResult.hasInterpolatedCache)
      {
        // [DEBUG] 导出 Phase 1 Interp shader 代码
#ifdef DEBUG_DUMP_DENSITY_SHADER
        {
          std::ofstream dumpFile("phase1_interp_shader.glsl");
          if (dumpFile.is_open())
          {
            dumpFile << compileResult.phase1InterpGlslCode;
            dumpFile.close();
            GPU_LOG_INFO("[SectionGpuExecutor] Dumped Phase 1 Interp shader to phase1_interp_shader.glsl ({} bytes)",
                         compileResult.phase1InterpGlslCode.size());
          }
        }
#endif

        ShaderCompiler shaderCompiler;
        auto spirvResult = shaderCompiler.compile(compileResult.phase1InterpGlslCode, ShaderType::Compute);
        if (!spirvResult.success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 1 (Interp) shader compilation failed: {}",
                        spirvResult.errorMessage.c_str());
          return GpuResult::ErrorShaderCompileFailed;
        }

        VkShaderModuleCreateInfo moduleInfo = {};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = spirvResult.spirvCode.size() * sizeof(uint32_t);
        moduleInfo.pCode = spirvResult.spirvCode.data();

        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_phase1InterpShaderModule) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 (Interp) shader module");
          return GpuResult::ErrorShaderCompileFailed;
        }

        VkComputePipelineCreateInfo pipelineInfo = {};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = m_phase1InterpShaderModule;
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = m_phase1InterpPipelineLayout; // 使用 Phase 1 Interp 独立的 Pipeline Layout

        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                     nullptr, &m_phase1InterpPipeline) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 (Interp) pipeline");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // 创建 Interpolated SSBO (扁平化架构)
        // 大小: 估算最大角点数 * interpNodeCount * sizeof(float)
        // 最大角点数 = MAX_COLUMNS_PER_BATCH * (cellCountXZ+1)^2 * (maxCellCountY+1)
        const auto &interpLayout = compileResult.interpLayout;
        size_t interpFloatsPerNode = interpLayout.getFloatsPerNode();

        // 估算最大角点数 (单节点)
        // cellCountXZ = 16 / cellWidth = 4 (默认)
        // maxCellCountY = worldHeight / cellHeight = 384 / 8 = 48 (默认)
        // 每 Column 最大角点数 = (4+1)^2 * (48+1) = 25 * 49 = 1225
        uint32_t maxCornersPerColumn = (interpLayout.cellCountXZ + 1) *
                                       (interpLayout.cellCountXZ + 1) *
                                       (interpLayout.activeCellCountY + 1);
        size_t maxTotalCorners = maxCornersPerColumn * SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
        size_t interpSsboSize = maxTotalCorners * interpLayout.interpNodeCount * sizeof(float);

        if (interpSsboSize > 0)
        {
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              interpSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::HostCached,
              // BufferUsage::TransferDst, // TransferDst 用於 vkCmdFillBuffer 清零
              &m_interpCacheSSBO);

          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Interpolated SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] Interpolated SSBO (flat): {} KB ({} max corners × {} nodes)",
                       interpSsboSize / 1024, maxTotalCorners, interpLayout.interpNodeCount);

          // 保存布局信息供調試讀回使用
          m_interpCacheInfo.cellCountXZ = interpLayout.cellCountXZ;
          m_interpCacheInfo.cellWidth = interpLayout.cellWidth;
          m_interpCacheInfo.cellHeight = interpLayout.cellHeight;
          m_interpCacheInfo.minCellY = interpLayout.minCellY;
          m_interpCacheInfo.activeCellCountY = interpLayout.activeCellCountY;
          m_interpCacheInfo.totalSlices = interpLayout.totalSlices;
          m_interpCacheInfo.sliceSize = interpLayout.sliceSize;
          m_interpCacheInfo.floatsPerNode = static_cast<uint32_t>(interpFloatsPerNode);
          m_interpCacheInfo.interpNodeCount = interpLayout.interpNodeCount;
          m_interpCacheInfo.ssboSize = interpSsboSize;
          m_interpCacheInfo.maxColumns = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
        }

        // ====================================================================
        // 创建扁平化架构所需的 SSBO 和 UBO
        // ====================================================================

        // Task SSBO: 存储 ColumnInterpTask[]
        // 每个任务 80 字节 (COLUMN_INTERP_TASK_SIZE)
        {
          size_t taskSsboSize = SectionBatchLimits::MAX_COLUMNS_PER_BATCH * COLUMN_INTERP_TASK_SIZE;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              taskSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_phase1TaskSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 Task SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Task SSBO: {} KB", taskSsboSize / 1024);
        }

        // PrefixSum SSBO: { uint taskCount; uint totalItems; uint prefixSum[taskCount + 1]; }
        {
          // Header (2 uints) + prefixSum array (MAX_COLUMNS + 1 uints)
          size_t prefixSumSize = (2 + SectionBatchLimits::MAX_COLUMNS_PER_BATCH + 1) * sizeof(uint32_t);
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              prefixSumSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_phase1PrefixSumSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 PrefixSum SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 PrefixSum SSBO: {} bytes (header + array)", prefixSumSize);
        }

        // Indirect Dispatch 缓冲: VkDispatchIndirectCommand (12 bytes)
        {
          size_t indirectSize = sizeof(uint32_t) * 3; // groupCountX, groupCountY, groupCountZ
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              indirectSize,
              BufferUsage::IndirectBuffer | BufferUsage::HostVisible,
              &m_phase1IndirectBuffer);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 Indirect buffer");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Indirect buffer: {} bytes", indirectSize);
        }

        // GlobalConfig UBO: 存储 cellWidth, cellHeight, cellCountXZ, interpNodeCount, ...
        {
          // 結構: { cellWidth, cellHeight, cellCountXZ, interpNodeCount, totalFloatsPerSlot, fixedNoiseCount, pad0, pad1 }
          size_t configSize = 64; // 足够存储配置数据 (std140 對齊)
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              configSize,
              BufferUsage::UniformBuffer | BufferUsage::HostVisible,
              &m_phase1GlobalConfigUBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 1 GlobalConfig UBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 GlobalConfig UBO: {} bytes", configSize);
        }

        // ColumnInfo SSBO: 供 Phase 2 查找 Interp 数据
        {
          size_t columnInfoSize = SectionBatchLimits::MAX_COLUMNS_PER_BATCH * COLUMN_INFO_SIZE;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              columnInfoSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_columnInfoSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create ColumnInfo SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] ColumnInfo SSBO: {} bytes", columnInfoSize);
        }
      }

      // ========================================================================
      // CacheAllInCell SSBO (如果有 CacheAllInCell 节点)
      // ========================================================================

      if (compileResult.hasCacheAllInCell)
      {
        const auto &cacheAllLayout = compileResult.cacheAllLayout;
        size_t cacheAllFloatsPerNode = cacheAllLayout.getFloatsPerNode();
        size_t cacheAllSsboSize = cacheAllLayout.cacheAllNodeCount * cacheAllFloatsPerNode *
                                  SectionBatchLimits::MAX_COLUMNS_PER_BATCH * sizeof(float);

        if (cacheAllSsboSize > 0)
        {
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              cacheAllSsboSize,
              BufferUsage::StorageBuffer,
              &m_cacheAllInCellSSBO);

          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create CacheAllInCell SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }

          GPU_LOG_INFO("[SectionGpuExecutor] CacheAllInCell SSBO: {} KB ({} nodes × {} floats/node)",
                       cacheAllSsboSize / 1024, cacheAllLayout.cacheAllNodeCount, cacheAllFloatsPerNode);
        }
      }

      // ========================================================================
      // Phase 3 直接计算 Aquifer/OreVein 噪声，不再需要 SSBO
      // 保留 Depth SSBO 用于 Climate IR
      // ========================================================================

      // 计算 totalPoints (每 Section 的采样点数) - 仅用于 Depth SSBO
      uint32_t cellWidth = compilerConfig.noiseSettings.cellWidth();
      uint32_t cellHeight = compilerConfig.noiseSettings.cellHeight();
      uint32_t pointsX = (16 / cellWidth) + 1;
      uint32_t pointsY = (16 / cellHeight) + 1;
      uint32_t pointsZ = pointsX;
      uint32_t totalPoints = pointsX * pointsY * pointsZ;

      // 注意: Aquifer/OreVein SSBO 已移除 (Phase 3 直接计算这些噪声，per-block 精度)

      // Depth (Climate) 3D 噪声 SSBO: 1 个噪声 × totalPoints × maxSections
      // 只有当 m_climateIRs[4] (depth) 存在时才创建
      bool hasDepthIR = (m_climateIRs[4] != nullptr);
      m_enableDepthNoiseOutput = hasDepthIR;
      if (hasDepthIR)
      {
        size_t depthSsboSize = totalPoints * SectionBatchLimits::MAX_SECTIONS_PER_BATCH * sizeof(float);
        GpuResult bufferResult = ResourceSystem::instance().createBuffer(
            depthSsboSize,
            BufferUsage::StorageBuffer | BufferUsage::HostCached, // HostCached 以便 CPU 读取
            &m_depthNoiseSSBO);

        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Depth noise SSBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Depth noise SSBO: {} KB (1 noise × {} points × {} sections)",
                     depthSsboSize / 1024, totalPoints, SectionBatchLimits::MAX_SECTIONS_PER_BATCH);
      }

      // ========================================================================
      // Density 输出 SSBO (Phase 2 → Phase 3)
      // ========================================================================

      // Density SSBO: totalPoints × maxSections × sizeof(float)
      // 用于存储 Phase 2 计算的 density 采样点，供 Phase 3 三线性插值
      // 使用 ReadbackBuffer 以支持調試時讀取數據
      {
        size_t densitySsboSize = totalPoints * SectionBatchLimits::MAX_SECTIONS_PER_BATCH * sizeof(float);
        GpuResult bufferResult = ResourceSystem::instance().createReadbackBuffer(
            densitySsboSize,
            &m_densityOutputSSBO);

        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Density output SSBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Density output SSBO: {} KB ({} points × {} sections)",
                     densitySsboSize / 1024, totalPoints, SectionBatchLimits::MAX_SECTIONS_PER_BATCH);
      }

      // ========================================================================
      // Phase 2: Density Shader (使用 Cache2D 计算密度)
      // ========================================================================

      if (!compileResult.glslCode.empty())
      {
        // [DEBUG] 导出 Density shader 代码
#ifdef DEBUG_DUMP_DENSITY_SHADER
        {
          std::ofstream dumpFile("density_shader.glsl");
          if (dumpFile.is_open())
          {
            dumpFile << compileResult.glslCode;
            dumpFile.close();
            GPU_LOG_INFO("[SectionGpuExecutor] Dumped Density shader to density_shader.glsl ({} bytes)",
                         compileResult.glslCode.size());
          }
        }
#endif

        ShaderCompiler shaderCompiler;
        auto spirvResult = shaderCompiler.compile(compileResult.glslCode, ShaderType::Compute);
        if (!spirvResult.success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2 shader compilation failed: {}",
                        spirvResult.errorMessage.c_str());
          return GpuResult::ErrorShaderCompileFailed;
        }

        VkShaderModuleCreateInfo moduleInfo = {};
        moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        moduleInfo.codeSize = spirvResult.spirvCode.size() * sizeof(uint32_t);
        moduleInfo.pCode = spirvResult.spirvCode.data();

        if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_phase2ShaderModule) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 shader module");
          return GpuResult::ErrorShaderCompileFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 shader compiled ({} bytes SPIR-V)",
                     spirvResult.spirvCode.size() * 4);

        // ====================================================================
        // Phase 2 扁平化架构 Descriptor Set Layout
        // 与 ir_compiler.cpp emitBindingsPhase2() 生成的 Shader 绑定一致:
        //   binding 0: SectionTaskBuffer SSBO (SectionDensityTask[])
        //   binding 1: PrefixSumBuffer SSBO ({taskCount, totalItems, prefixSum[]})
        //   binding 2: ColumnInfoBuffer SSBO (ColumnInfo[])
        //   binding 3: InterpCache SSBO (来自 Phase 1)
        //   binding 4: Cache2DData SSBO (来自 VE 预计算)
        //   binding 5: DensityOutput SSBO
        //   binding 6: GlobalConfig UBO
        //   binding 7: CacheAllInCell SSBO (可选)
        //   binding 8: BiomeOutput SSBO (可选, 启用群系输出时)
        //   binding 9: DepthNoise SSBO (可选, depth Climate IR 存在时)
        // ====================================================================
        std::vector<VkDescriptorSetLayoutBinding> phase2Bindings = {
            // binding 0: SectionTaskBuffer SSBO
            {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 1: PrefixSumBuffer SSBO
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 2: ColumnInfoBuffer SSBO
            {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 3: InterpCache SSBO
            {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 4: Cache2DData SSBO
            {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 5: DensityOutput SSBO
            {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
            // binding 6: GlobalConfig UBO
            {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        };

        // 可选: CacheAllInCell (binding 7)
        if (m_cacheAllInCellSSBO.isValid())
        {
          phase2Bindings.push_back({7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }

        // 可选: BiomeOutput SSBO (binding 8, 启用群系输出时)
        if (m_enableBiomeOutput && m_biomeOutputSSBO.isValid())
        {
          phase2Bindings.push_back({8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }

        // 可选: Depth (Climate) 3D 噪声输出 (binding 9)
        if (m_depthNoiseSSBO.isValid())
        {
          phase2Bindings.push_back({9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
        }

        VkDescriptorSetLayoutCreateInfo layoutInfo = {};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = static_cast<uint32_t>(phase2Bindings.size());
        layoutInfo.pBindings = phase2Bindings.data();

        if (vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_phase2SetLayout) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 descriptor set layout");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // Phase 2 扁平化 Pipeline Layout (不需要 Push Constants)
        // - Set 0: Phase 2 扁平化任务资源
        // - Set 1: 静态噪声数据
        VkDescriptorSetLayout phase2Layouts[] = {m_phase2SetLayout, m_set1Layout};

        VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
        pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipelineLayoutInfo.setLayoutCount = 2; // Set 0 + Set 1
        pipelineLayoutInfo.pSetLayouts = phase2Layouts;
        pipelineLayoutInfo.pushConstantRangeCount = 0; // 扁平化架构不需要 Push Constants
        pipelineLayoutInfo.pPushConstantRanges = nullptr;

        if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_phase2PipelineLayout) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 pipeline layout");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        // 创建 Phase 2 Pipeline
        VkComputePipelineCreateInfo pipelineInfo = {};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        pipelineInfo.stage.module = m_phase2ShaderModule;
        pipelineInfo.stage.pName = "main";
        pipelineInfo.layout = m_phase2PipelineLayout;

        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                     nullptr, &m_phase2Pipeline) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 pipeline");
          return GpuResult::ErrorPipelineCreateFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Pipeline created (bindings: {})", phase2Bindings.size());

        // ====================================================================
        // 创建 Phase 2 扁平化架构所需的 SSBO 和 UBO
        // ====================================================================

        // Task SSBO: 存储 SectionDensityTask[]
        // 每个任务 32 字节 (SECTION_DENSITY_TASK_SIZE)
        {
          size_t taskSsboSize = SectionBatchLimits::MAX_SECTIONS_PER_BATCH * SECTION_DENSITY_TASK_SIZE;
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              taskSsboSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_phase2TaskSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 Task SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Task SSBO: {} KB ({} tasks × {} bytes)",
                       taskSsboSize / 1024, SectionBatchLimits::MAX_SECTIONS_PER_BATCH, SECTION_DENSITY_TASK_SIZE);
        }

        // PrefixSum SSBO: { uint taskCount; uint totalItems; uint prefixSum[taskCount + 1]; }
        {
          // Header (2 uints) + prefixSum array (MAX_SECTIONS + 1 uints)
          size_t prefixSumSize = (2 + SectionBatchLimits::MAX_SECTIONS_PER_BATCH + 1) * sizeof(uint32_t);
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              prefixSumSize,
              BufferUsage::StorageBuffer | BufferUsage::HostVisible,
              &m_phase2PrefixSumSSBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 PrefixSum SSBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 PrefixSum SSBO: {} bytes (header + array)", prefixSumSize);
        }

        // Indirect Dispatch 缓冲: VkDispatchIndirectCommand (12 bytes)
        {
          size_t indirectSize = sizeof(uint32_t) * 3; // groupCountX, groupCountY, groupCountZ
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              indirectSize,
              BufferUsage::IndirectBuffer | BufferUsage::HostVisible,
              &m_phase2IndirectBuffer);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 Indirect buffer");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Indirect buffer: {} bytes", indirectSize);
        }

        // GlobalConfig UBO: 存储 Phase 2 全局配置
        {
          // 結構与 shader emitBindingsPhase2() 中的 GlobalConfig 定義一致:
          // layout(std140, set = 0, binding = 6) uniform GlobalConfig {
          //     uint cellWidth;          // Cell 宽度 (4, 8, 12, 16)
          //     uint cellHeight;         // Cell 高度 (4, 8, 12, 16)
          //     uint cellCountXZ;        // 16 / cellWidth
          //     uint interpNodeCount;    // Interpolated 节点数量
          //     uint pointsX;            // (16 / cellWidth) + 1
          //     uint pointsY;            // (16 / cellHeight) + 1
          //     uint pointsZ;            // (16 / cellWidth) + 1
          //     uint totalPoints;        // pointsX * pointsY * pointsZ
          //     uint totalFloatsPerSlot; // Cache2D: (fixedCount + customCount) * 25
          //     uint fixedNoiseCount;    // Cache2D 固定噪声数量 (11)
          //     uint _pad0, _pad1;
          // } uGlobalConfig;
          size_t configSize = 64; // 足够存储配置数据 (std140 對齊)
          GpuResult bufferResult = ResourceSystem::instance().createBuffer(
              configSize,
              BufferUsage::UniformBuffer | BufferUsage::HostVisible,
              &m_phase2GlobalConfigUBO);
          if (bufferResult != GpuResult::Success)
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 GlobalConfig UBO");
            return GpuResult::ErrorBufferAllocationFailed;
          }
          GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 GlobalConfig UBO: {} bytes", configSize);
        }
      }

      // ========================================================================
      // Phase 2 Legacy UBOs 创建 (保留向后兼容)
      // ========================================================================

      // DensityConfig UBO (旧版 binding 0, 现在可能不需要)
      // 布局与 Shader 中的 DensityConfig 一致
      struct DensityConfigUBO
      {
        uint32_t pointsX;
        uint32_t pointsY;
        uint32_t pointsZ;
        uint32_t totalPoints;
        uint32_t sectionsPerBatch;
        uint32_t cellWidth;
        uint32_t cellHeight;
        uint32_t pad;
      };
      {
        GpuResult bufferResult = ResourceSystem::instance().createUniformBuffer(
            sizeof(DensityConfigUBO), &m_densityConfigUBO);
        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create DensityConfig UBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        // 初始化 DensityConfig
        DensityConfigUBO config;
        config.pointsX = pointsX;
        config.pointsY = pointsY;
        config.pointsZ = pointsZ;
        config.totalPoints = totalPoints;
        // sectionsPerBatch = 1: 每次 dispatch 处理一个 Section
        // (因为 CoordData UBO 需要每个 Section 单独更新)
        config.sectionsPerBatch = 1;
        config.cellWidth = cellWidth;
        config.cellHeight = cellHeight;
        config.pad = 0;

        void *mapped = ResourceSystem::instance().mapBuffer(m_densityConfigUBO);
        if (mapped)
        {
          std::memcpy(mapped, &config, sizeof(config));
          ResourceSystem::instance().unmapBuffer(m_densityConfigUBO);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] DensityConfig UBO: points={},{},{} total={} cell={}x{}",
                     pointsX, pointsY, pointsZ, totalPoints, cellWidth, cellHeight);
      }

      // CoordData 已移至 Push Constants，无需 UBO

      // CoordLUT UBO (binding 5) - 预计算坐标查找表
      {
        // 布局: uvec4 coords[125] - 预计算的 localX, localY, localZ, flat index
        // 125 = pointsX * pointsY * pointsZ (5*5*5 是最大情况)
        constexpr size_t MAX_LUT_ENTRIES = 125;
        struct CoordLUTUBO
        {
          uint32_t coords[MAX_LUT_ENTRIES * 4]; // uvec4 * 125
        };

        GpuResult bufferResult = ResourceSystem::instance().createUniformBuffer(
            sizeof(CoordLUTUBO), &m_coordLutUBO);
        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create CoordLUT UBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        // 预计算 LUT
        void *mapped = ResourceSystem::instance().mapBuffer(m_coordLutUBO);
        if (mapped)
        {
          auto *lut = static_cast<uint32_t *>(mapped);
          uint32_t idx = 0;
          for (uint32_t y = 0; y < pointsY; y++)
          {
            for (uint32_t z = 0; z < pointsZ; z++)
            {
              for (uint32_t x = 0; x < pointsX; x++)
              {
                lut[idx * 4 + 0] = x;   // localX
                lut[idx * 4 + 1] = y;   // localY
                lut[idx * 4 + 2] = z;   // localZ
                lut[idx * 4 + 3] = idx; // flat index
                idx++;
              }
            }
          }
          // 填充剩余为 0
          for (; idx < MAX_LUT_ENTRIES; idx++)
          {
            lut[idx * 4 + 0] = 0;
            lut[idx * 4 + 1] = 0;
            lut[idx * 4 + 2] = 0;
            lut[idx * 4 + 3] = idx;
          }
          ResourceSystem::instance().unmapBuffer(m_coordLutUBO);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] CoordLUT UBO created ({} entries)", totalPoints);
      }

      // Cache2DLayout UBO (binding 4) - 每 Section 更新 columnSlotIndex
      {
        // 布局: uint fixedNoiseCount, customNoiseCount, totalFloatsPerSlot, columnSlotIndex
        // std140 对齐: 4 个 uint = 16 bytes
        struct Cache2DLayoutUBO
        {
          uint32_t fixedNoiseCount; // = 8
          uint32_t customNoiseCount;
          uint32_t totalFloatsPerSlot;
          uint32_t columnSlotIndex; // 每 Section 更新
        };

        GpuResult bufferResult = ResourceSystem::instance().createUniformBuffer(
            sizeof(Cache2DLayoutUBO), &m_cache2dLayoutUBO);
        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Cache2DLayout UBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        // 初始化静态字段 (columnSlotIndex 在 dispatch 时更新)
        void *mapped = ResourceSystem::instance().mapBuffer(m_cache2dLayoutUBO);
        if (mapped)
        {
          auto *layout = static_cast<Cache2DLayoutUBO *>(mapped);
          layout->fixedNoiseCount = Cache2DExtendedLayout::FIXED_NOISE_COUNT; // = 11 (7 标准 + 4 Large Biomes)
          layout->customNoiseCount = m_config.customCache2dCount;
          layout->totalFloatsPerSlot = Cache2DExtendedLayout::FIXED_NOISE_COUNT * 25 + m_config.customCache2dCount * 25;
          layout->columnSlotIndex = 0; // 初始值
          ResourceSystem::instance().unmapBuffer(m_cache2dLayoutUBO);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Cache2DLayout UBO: fixed={}, custom={}, floats/slot={}",
                     Cache2DExtendedLayout::FIXED_NOISE_COUNT,
                     m_config.customCache2dCount,
                     Cache2DExtendedLayout::FIXED_NOISE_COUNT * 25 + m_config.customCache2dCount * 25);
      }

      // NOTE: Phase 1 ColumnCoord UBO 已移除 (扁平化架构使用 TaskBuffer)
      // NOTE: Phase 1 Cache2D Descriptor Set 已移除（VE 阶段处理）

      // ========================================================================
      // Phase 2 InterpLayout UBO (binding 1) - 必须在 Descriptor Set 更新之前创建
      // ========================================================================
      {
        // 布局: cellCountXZ, activeCellCountY, sliceSize, totalSlices, minCellY, cellWidth, cellHeight, interpNodeCount
        struct InterpLayoutUBO
        {
          uint32_t cellCountXZ;
          uint32_t activeCellCountY;
          uint32_t sliceSize;
          uint32_t totalSlices;
          uint32_t minCellY;
          uint32_t cellWidth;
          uint32_t cellHeight;
          uint32_t interpNodeCount;
        };

        GpuResult bufferResult = ResourceSystem::instance().createUniformBuffer(
            sizeof(InterpLayoutUBO), &m_interpConfigUBO);
        if (bufferResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 2 InterpLayout UBO");
          return GpuResult::ErrorBufferAllocationFailed;
        }

        // 初始化默认值 (完整 Y 区间)
        void *mapped = ResourceSystem::instance().mapBuffer(m_interpConfigUBO);
        if (mapped)
        {
          auto *layout = static_cast<InterpLayoutUBO *>(mapped);
          uint32_t cellCountXZ = 16 / cellWidth;
          uint32_t cellCountY = 384 / cellHeight; // Overworld 完整高度

          layout->cellCountXZ = cellCountXZ;
          layout->activeCellCountY = cellCountY; // 默认完整高度
          layout->sliceSize = (cellCountXZ + 1) * (cellCountY + 1);
          layout->totalSlices = cellCountXZ + 1;
          layout->minCellY = 0; // 默认从 Y=0 开始
          layout->cellWidth = cellWidth;
          layout->cellHeight = cellHeight;
          layout->interpNodeCount = m_config.interpolatedNodeCount;
          ResourceSystem::instance().unmapBuffer(m_interpConfigUBO);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 InterpLayout UBO created");
      }

      // ========================================================================
      // Phase 2 扁平化架构 Descriptor Set 分配和更新
      // 与 ir_compiler.cpp emitBindingsPhase2() 生成的 Shader 绑定一致:
      //   binding 0: SectionTaskBuffer SSBO (SectionDensityTask[])
      //   binding 1: PrefixSumBuffer SSBO ({taskCount, totalItems, prefixSum[]})
      //   binding 2: ColumnInfoBuffer SSBO (ColumnInfo[])
      //   binding 3: InterpCache SSBO (来自 Phase 1)
      //   binding 4: Cache2DData SSBO (来自 VE 预计算)
      //   binding 5: DensityOutput SSBO
      //   binding 6: GlobalConfig UBO
      //   binding 7: CacheAllInCell SSBO (可选)
      //   binding 8: BiomeOutput SSBO (可选, 启用群系输出时)
      //   binding 9: DepthNoise SSBO (可选, depth Climate IR 存在时)
      // ========================================================================

      if (m_phase2SetLayout != VK_NULL_HANDLE)
      {
        // 分配 Phase 2 Descriptor Set
        VkDescriptorSetAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = m_descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &m_phase2SetLayout;

        if (vkAllocateDescriptorSets(device, &allocInfo, &m_phase2Descriptor) != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to allocate Phase 2 descriptor set");
          return GpuResult::ErrorDescriptorPoolExhausted;
        }

        // 更新 Phase 2 扁平化 Descriptor Set 绑定
        std::vector<VkWriteDescriptorSet> writes;
        std::vector<VkDescriptorBufferInfo> bufferInfos;
        bufferInfos.reserve(12); // 预分配空间

        // binding 0: SectionTaskBuffer SSBO
        if (m_phase2TaskSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase2TaskSSBO.buffer, 0, m_phase2TaskSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 0;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 1: PrefixSumBuffer SSBO
        if (m_phase2PrefixSumSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase2PrefixSumSSBO.buffer, 0, m_phase2PrefixSumSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 1;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 2: ColumnInfoBuffer SSBO (来自 Phase 1 构建)
        if (m_columnInfoSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_columnInfoSSBO.buffer, 0, m_columnInfoSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 2;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 3: InterpCache SSBO (来自 Phase 1)
        if (m_interpCacheSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_interpCacheSSBO.buffer, 0, m_interpCacheSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 3;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 4: Cache2DData SSBO (来自 VE 阶段预计算)
        // 优先使用 RegionCache2DPool，回退到旧版 GpuCache2DPool
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          VkDescriptorBufferInfo info = {m_regionCache2dPool->getBuffer(), 0,
                                         static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize())};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 4;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }
        else if (m_cache2dPool && m_cache2dPool->isInitialized())
        {
          // 旧版回退
          VkDescriptorBufferInfo info = {m_cache2dPool->getBuffer(), 0, m_cache2dPool->getBufferSize()};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 4;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 5: DensityOutput SSBO
        if (m_densityOutputSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_densityOutputSSBO.buffer, 0, m_densityOutputSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 5;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 6: GlobalConfig UBO
        if (m_phase2GlobalConfigUBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase2GlobalConfigUBO.buffer, 0, m_phase2GlobalConfigUBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 6;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 7: CacheAllInCell SSBO (可选)
        if (m_cacheAllInCellSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_cacheAllInCellSSBO.buffer, 0, m_cacheAllInCellSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 7;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 8: BiomeOutput SSBO (可选，启用群系输出时)
        if (m_enableBiomeOutput && m_biomeOutputSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_biomeOutputSSBO.buffer, 0, m_biomeOutputSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 8;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 9: DepthNoise SSBO (可选，depth Climate IR 存在时)
        if (m_depthNoiseSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_depthNoiseSSBO.buffer, 0, m_depthNoiseSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase2Descriptor;
          write.dstBinding = 9;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        if (!writes.empty())
        {
          vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                                 writes.data(), 0, nullptr);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 扁平化 Descriptor Set 更新 ({} bindings)", writes.size());
      }

      // ========================================================================
      // Phase 1 Interp 扁平化架构 Descriptor Set 更新
      // ========================================================================

      if (m_phase1InterpPipeline != VK_NULL_HANDLE && m_interpCacheSSBO.isValid())
      {
        VkDevice device = VulkanCore::instance().getDevice();

        std::vector<VkDescriptorBufferInfo> bufferInfos;
        std::vector<VkWriteDescriptorSet> writes;
        bufferInfos.reserve(5);
        writes.reserve(5);

        // binding 0: TaskBuffer SSBO (ColumnInterpTask[])
        if (m_phase1TaskSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase1TaskSSBO.buffer, 0, m_phase1TaskSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 0;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 1: PrefixSumBuffer SSBO (uint32_t[])
        if (m_phase1PrefixSumSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase1PrefixSumSSBO.buffer, 0, m_phase1PrefixSumSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 1;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 2: InterpOutput SSBO (float[] 输出)
        if (m_interpCacheSSBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_interpCacheSSBO.buffer, 0, m_interpCacheSSBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 2;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        // binding 3: Cache2D Pool SSBO (来自 VE 阶段预计算)
        if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
        {
          VkDescriptorBufferInfo info = {m_regionCache2dPool->getBuffer(), 0,
                                         static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize())};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 3;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_INFO("[Phase1Interp] Cache2D binding: RegionCache2DPool (size={})",
                       m_regionCache2dPool->getBufferSize());
        }
        else if (m_cache2dPool && m_cache2dPool->isInitialized())
        {
          // 旧版回退
          VkDescriptorBufferInfo info = {m_cache2dPool->getBuffer(), 0, m_cache2dPool->getBufferSize()};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 3;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
          GPU_LOG_INFO("[Phase1Interp] Cache2D binding: GpuCache2DPool (size={})",
                       m_cache2dPool->getBufferSize());
        }
        else
        {
          GPU_LOG_ERROR("[Phase1Interp] WARNING: No Cache2D Pool available!");
        }

        // binding 4: GlobalConfig UBO
        if (m_phase1GlobalConfigUBO.isValid())
        {
          VkDescriptorBufferInfo info = {m_phase1GlobalConfigUBO.buffer, 0, m_phase1GlobalConfigUBO.size};
          bufferInfos.push_back(info);
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase1InterpDescriptor;
          write.dstBinding = 4;
          write.dstArrayElement = 0;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }

        if (!writes.empty())
        {
          vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                                 writes.data(), 0, nullptr);
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp Descriptor Set (flat) updated ({} bindings)", writes.size());
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Two-phase resources created successfully");
      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::executeTwoPhaseDispatch(
        const ChunkColumnTaskGroup *columns, size_t columnCount)
    {

      // NOTE: Phase 1 Cache2D 已移至 VE 阶段
      // 这里只执行 Phase 1 Interp (如果有 Interpolated 节点) - 扁平化架构

      auto &core = VulkanCore::instance();

      // ========================================================================
      // Phase 1 Interp: 扁平化架构 - 使用 FlatTaskBuilder
      // ========================================================================

      if (m_phase1InterpPipeline != VK_NULL_HANDLE && m_interpCacheSSBO.isValid())
      {
        // 使用 FlatTaskBuilder 构建扁平化任务
        FlatTaskBuilder builder;

        // 配置 NoiseSettings
        FlatTaskBuilderConfig config;
        config.minWorldY = m_config.minWorldY;
        config.worldHeight = m_config.worldHeight;
        config.cellWidth = m_config.densityCellWidth;
        config.cellHeight = m_config.densityCellHeight;
        config.interpNodeCount = m_config.interpolatedNodeCount;
        builder.setConfig(config);

        // 构建扁平化任务
        auto buildResult = builder.build(columns, columnCount, m_regionCache2dPool);

        if (!buildResult.success || buildResult.totalSpatialPoints == 0)
        {
          GPU_LOG_WARN("[SectionGpuExecutor] No valid tasks for Phase 1 Interp: {}",
                       buildResult.errorMessage ? buildResult.errorMessage : "no points");
        }
        else
        {
          // 上传任务数据到 GPU
          // 1. Task SSBO
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_phase1TaskSSBO);
            if (mapped)
            {
              size_t taskDataSize = buildResult.interpTasks.size() * COLUMN_INTERP_TASK_SIZE;
              std::memcpy(mapped, buildResult.interpTasks.data(), taskDataSize);
              ResourceSystem::instance().unmapBuffer(m_phase1TaskSSBO);
            }
          }

          // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_phase1PrefixSumSSBO);
            if (mapped)
            {
              // SSBO 結構: { uint taskCount; uint totalItems; uint prefixSum[]; }
              // Point-First 架構: totalItems = 總空間點數 (不含 interpNodeCount)
              uint32_t *data = static_cast<uint32_t *>(mapped);

              // Header
              data[0] = buildResult.columnCount;        // taskCount
              data[1] = buildResult.totalSpatialPoints; // totalItems (總空間點數，用於 dispatch 邊界檢查)

              // PrefixSum 數組 (從 offset 2 開始)
              size_t prefixSumCount = buildResult.interpPrefixSum.size();
              std::memcpy(&data[2], buildResult.interpPrefixSum.data(), prefixSumCount * sizeof(uint32_t));

              ResourceSystem::instance().unmapBuffer(m_phase1PrefixSumSSBO);
            }
          }

          // 3. Indirect Dispatch 缓冲
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_phase1IndirectBuffer);
            if (mapped)
            {
              uint32_t *cmd = static_cast<uint32_t *>(mapped);
              cmd[0] = buildResult.interpDispatch.groupCountX;
              cmd[1] = buildResult.interpDispatch.groupCountY;
              cmd[2] = buildResult.interpDispatch.groupCountZ;
              ResourceSystem::instance().unmapBuffer(m_phase1IndirectBuffer);

              GPU_LOG_DEBUG("[Phase1Interp] Indirect dispatch: {} spatial points -> {} groups",
                            buildResult.totalSpatialPoints, buildResult.interpDispatch.groupCountX);
            }
          }

          // 4. GlobalConfig UBO (與 shader 中的 GlobalConfig UBO 一致)
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_phase1GlobalConfigUBO);
            if (mapped)
            {
              // 結構與 shader emitBindingsPhase1Interp() 中的定義一致:
              // layout(std140, set = 0, binding = 4) uniform GlobalConfig {
              //     uint cellWidth;          // Cell 宽度 (4, 8, 12, 16)
              //     uint cellHeight;         // Cell 高度 (4, 8, 12, 16)
              //     uint cellCountXZ;        // 16 / cellWidth
              //     uint interpNodeCount;    // Interpolated 节点数量
              //     uint totalFloatsPerSlot; // Cache2D: (fixedCount + customCount) * 25
              //     uint fixedNoiseCount;    // Cache2D 固定噪声数量 (11)
              //     uint _pad0, _pad1;
              // } uGlobalConfig;
              struct GlobalConfigUBO
              {
                uint32_t cellWidth;
                uint32_t cellHeight;
                uint32_t cellCountXZ;
                uint32_t interpNodeCount;
                uint32_t totalFloatsPerSlot;
                uint32_t fixedNoiseCount;
                uint32_t _pad0, _pad1;
              };

              auto *cfg = static_cast<GlobalConfigUBO *>(mapped);
              cfg->cellWidth = m_config.densityCellWidth;
              cfg->cellHeight = m_config.densityCellHeight;
              cfg->cellCountXZ = 16 / m_config.densityCellWidth;
              cfg->interpNodeCount = buildResult.interpTasks.empty() ? 0
                                                                     : buildResult.interpTasks[0].interpNodeCount;

              // Cache2D 配置: 固定 11 + 自定義數量
              constexpr uint32_t FIXED_NOISE_COUNT = 11;
              uint32_t customNoiseCount = m_config.customCache2dCount;
              cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 25;
              cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
              cfg->_pad0 = 0;
              cfg->_pad1 = 0;
              ResourceSystem::instance().unmapBuffer(m_phase1GlobalConfigUBO);
            }
          }

          // 5. ColumnInfo SSBO (供 Phase 2 使用)
          {
            void *mapped = ResourceSystem::instance().mapBuffer(m_columnInfoSSBO);
            if (mapped)
            {
              size_t columnInfoSize = buildResult.columnInfos.size() * COLUMN_INFO_SIZE;
              std::memcpy(mapped, buildResult.columnInfos.data(), columnInfoSize);
              ResourceSystem::instance().unmapBuffer(m_columnInfoSSBO);
            }
          }

          // 绑定 Phase 1 Interp Pipeline 和 Descriptor Sets
          vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase1InterpPipeline);
          VkDescriptorSet phase1InterpSets[2] = {m_phase1InterpDescriptor, m_set1Descriptor};
          vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                  m_phase1InterpPipelineLayout, 0, 2, phase1InterpSets, 0, nullptr);

          // 使用 Indirect Dispatch
          vkCmdDispatchIndirect(m_commandBuffer, m_phase1IndirectBuffer.buffer, 0);

          GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp (flat) dispatched: {} tasks, {} spatial points ({} total corners)",
                       buildResult.interpTasks.size(), buildResult.totalSpatialPoints, buildResult.totalCorners);

          // 更新 Phase 2 InterpLayout UBO
          if (m_interpConfigUBO.isValid())
          {
            struct InterpLayoutUBO
            {
              uint32_t cellCountXZ;
              uint32_t activeCellCountY;
              uint32_t sliceSize;
              uint32_t totalSlices;
              uint32_t minCellY;
              uint32_t cellWidth;
              uint32_t cellHeight;
              uint32_t interpNodeCount;
            };

            void *mapped = ResourceSystem::instance().mapBuffer(m_interpConfigUBO);
            if (mapped)
            {
              auto *layout = static_cast<InterpLayoutUBO *>(mapped);
              uint32_t cellCountXZ = 16 / m_config.densityCellWidth;
              // 使用批次中最大的 Y 范围 (从 ColumnInfo 中推断)
              uint32_t maxActiveCellCountY = 0;
              for (const auto &info : buildResult.columnInfos)
              {
                if (info.activeCellCountY > maxActiveCellCountY)
                  maxActiveCellCountY = info.activeCellCountY;
              }
              layout->cellCountXZ = cellCountXZ;
              layout->activeCellCountY = maxActiveCellCountY;
              layout->sliceSize = (cellCountXZ + 1) * (maxActiveCellCountY + 1);
              layout->totalSlices = cellCountXZ + 1;
              layout->minCellY = 0; // Phase 2 使用 ColumnInfo 中的 minCellY
              layout->cellWidth = m_config.densityCellWidth;
              layout->cellHeight = m_config.densityCellHeight;
              layout->interpNodeCount = m_config.interpolatedNodeCount;
              ResourceSystem::instance().unmapBuffer(m_interpConfigUBO);
            }
          }
        }
      }

      // ========================================================================
      // DEBUG: 在 Phase 1 Interp 之后提交并等待 (分离 Phase 1 和 Phase 2)
      // ========================================================================
      constexpr bool DEBUG_SEPARATE_PHASES = true;
      VkDevice device = core.getDevice();

      auto submitAndWaitPhaseInternal = [&](const char *phaseName) -> GpuResult
      {
        vkEndCommandBuffer(m_commandBuffer);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &m_commandBuffer;

        auto startTime = std::chrono::high_resolution_clock::now();

        VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_fence);
        if (submitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s submit failed: VkResult = %d", phaseName, static_cast<int>(submitResult));
          return GpuResult::ErrorSubmitFailed;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] %s: Submitted, waiting for fence...", phaseName);

        // 等待最多 5 秒
        constexpr uint64_t TIMEOUT_NS = 5000000000ULL;
        VkResult waitResult = vkWaitForFences(device, 1, &m_fence, VK_TRUE, TIMEOUT_NS);

        auto endTime = std::chrono::high_resolution_clock::now();
        double elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();

        if (waitResult == VK_TIMEOUT)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s: TIMEOUT after %.1f ms!", phaseName, elapsedMs);
          waitResult = vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);
          endTime = std::chrono::high_resolution_clock::now();
          elapsedMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
          GPU_LOG_ERROR("[SectionGpuExecutor] %s: Finally completed after %.1f ms", phaseName, elapsedMs);
        }

        if (waitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] %s fence failed: VkResult = %d", phaseName, static_cast<int>(waitResult));
          return GpuResult::ErrorDeviceLost;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] %s: Completed in %.2f ms", phaseName, elapsedMs);

        // 重置 fence 和 command buffer
        vkResetFences(device, 1, &m_fence);
        vkResetCommandBuffer(m_commandBuffer, 0);

        VkCommandBufferBeginInfo beginInfo = {};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

        return GpuResult::Success;
      };

      if (DEBUG_SEPARATE_PHASES && m_phase1InterpPipeline != VK_NULL_HANDLE)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 1 Interp recorded, submitting separately...");
        auto result = submitAndWaitPhaseInternal("Phase 1 Interp");
        if (result != GpuResult::Success)
        {
          return result;
        }
      }

      // ========================================================================
      // Memory Barrier: 等待 Phase 1 (Cache2D + Interp) 写入完成
      // ========================================================================

      VkMemoryBarrier memBarrier = {};
      memBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      memBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      memBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

      vkCmdPipelineBarrier(
          m_commandBuffer,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 1 完成
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 2 开始
          0,
          1, &memBarrier,
          0, nullptr,
          0, nullptr);

      // ========================================================================
      // Phase 2: 扁平化架构 - 使用 FlatTaskBuilder 构建 SectionDensityTask[]
      // ========================================================================

      // 验证 Phase 2 资源
      if (m_phase2Pipeline == VK_NULL_HANDLE)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 2 pipeline not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 使用 FlatTaskBuilder 构建 Phase 2 扁平化任务
      FlatTaskBuilder builder;

      // 配置 NoiseSettings (與 Phase 1 共用)
      FlatTaskBuilderConfig config;
      config.minWorldY = m_config.minWorldY;
      config.worldHeight = m_config.worldHeight;
      config.cellWidth = m_config.densityCellWidth;
      config.cellHeight = m_config.densityCellHeight;
      config.interpNodeCount = m_config.interpolatedNodeCount;
      config.maxWorldY = m_config.maxWorldY;
      config.seaLevel = m_config.seaLevel;
      builder.setConfig(config);

      // 构建扁平化任务 (Phase 2 + Phase 3 任務)
      m_flatTaskResult = builder.build(columns, columnCount, m_regionCache2dPool);

      if (!m_flatTaskResult.success || m_flatTaskResult.densityTasks.empty())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No valid tasks for Phase 2: {}",
                     m_flatTaskResult.errorMessage ? m_flatTaskResult.errorMessage : "no density tasks");
      }
      else
      {
        // 上传 Phase 2 任务数据到 GPU
        // 1. Task SSBO (SectionDensityTask[])
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_phase2TaskSSBO);
          if (mapped)
          {
            size_t taskDataSize = m_flatTaskResult.densityTasks.size() * SECTION_DENSITY_TASK_SIZE;
            std::memcpy(mapped, m_flatTaskResult.densityTasks.data(), taskDataSize);
            ResourceSystem::instance().unmapBuffer(m_phase2TaskSSBO);
          }
        }

        // 2. PrefixSum SSBO (含 header: taskCount, totalItems, prefixSum[])
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_phase2PrefixSumSSBO);
          if (mapped)
          {
            // SSBO 結構: { uint taskCount; uint totalItems; uint prefixSum[]; }
            uint32_t *data = static_cast<uint32_t *>(mapped);

            // Header
            data[0] = static_cast<uint32_t>(m_flatTaskResult.densityTasks.size()); // taskCount
            data[1] = m_flatTaskResult.totalBlocks;                                // totalItems (總 block 數)

            // PrefixSum 數組 (從 offset 2 開始)
            size_t prefixSumCount = m_flatTaskResult.densityPrefixSum.size();
            std::memcpy(&data[2], m_flatTaskResult.densityPrefixSum.data(), prefixSumCount * sizeof(uint32_t));

            ResourceSystem::instance().unmapBuffer(m_phase2PrefixSumSSBO);
          }
        }

        // 3. Indirect Dispatch 缓冲
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_phase2IndirectBuffer);
          if (mapped)
          {
            uint32_t *cmd = static_cast<uint32_t *>(mapped);
            cmd[0] = m_flatTaskResult.densityDispatch.groupCountX;
            cmd[1] = m_flatTaskResult.densityDispatch.groupCountY;
            cmd[2] = m_flatTaskResult.densityDispatch.groupCountZ;
            ResourceSystem::instance().unmapBuffer(m_phase2IndirectBuffer);

            GPU_LOG_DEBUG("[Phase2] Indirect dispatch: {} blocks -> {} groups",
                          m_flatTaskResult.totalBlocks, m_flatTaskResult.densityDispatch.groupCountX);
          }
        }

        // 4. GlobalConfig UBO (Phase 2 专用配置)
        {
          void *mapped = ResourceSystem::instance().mapBuffer(m_phase2GlobalConfigUBO);
          if (mapped)
          {
            // 結構與 shader emitBindingsPhase2() 中的 GlobalConfig 定義一致
            struct Phase2GlobalConfigUBO
            {
              uint32_t cellWidth;
              uint32_t cellHeight;
              uint32_t cellCountXZ;
              uint32_t interpNodeCount;
              uint32_t pointsX;
              uint32_t pointsY;
              uint32_t pointsZ;
              uint32_t totalPoints;
              uint32_t totalFloatsPerSlot;
              uint32_t fixedNoiseCount;
              uint32_t _pad0, _pad1;
            };

            auto *cfg = static_cast<Phase2GlobalConfigUBO *>(mapped);
            uint32_t cellWidth = m_config.densityCellWidth;
            uint32_t cellHeight = m_config.densityCellHeight;
            uint32_t cellCountXZ = 16 / cellWidth;

            cfg->cellWidth = cellWidth;
            cfg->cellHeight = cellHeight;
            cfg->cellCountXZ = cellCountXZ;
            cfg->interpNodeCount = m_config.interpolatedNodeCount;

            // Points per Section
            cfg->pointsX = (16 / cellWidth) + 1;
            cfg->pointsY = (16 / cellHeight) + 1;
            cfg->pointsZ = (16 / cellWidth) + 1;
            cfg->totalPoints = cfg->pointsX * cfg->pointsY * cfg->pointsZ;

            // Cache2D 配置
            constexpr uint32_t FIXED_NOISE_COUNT = 11;
            uint32_t customNoiseCount = m_config.customCache2dCount;
            cfg->totalFloatsPerSlot = (FIXED_NOISE_COUNT + customNoiseCount) * 25;
            cfg->fixedNoiseCount = FIXED_NOISE_COUNT;
            cfg->_pad0 = 0;
            cfg->_pad1 = 0;
            ResourceSystem::instance().unmapBuffer(m_phase2GlobalConfigUBO);
          }
        }

        // 绑定 Phase 2 Pipeline 和 Descriptor Sets
        vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase2Pipeline);
        // Set 0: Phase 2 扁平化任务资源
        vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_phase2PipelineLayout, 0, 1, &m_phase2Descriptor, 0, nullptr);
        // Set 1: 噪声数据 (供 Aquifer/OreVein 噪声计算使用)
        vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_phase2PipelineLayout, 1, 1, &m_set1Descriptor, 0, nullptr);

        // 使用 Indirect Dispatch - 所有 Section 一次性分派
        vkCmdDispatchIndirect(m_commandBuffer, m_phase2IndirectBuffer.buffer, 0);

        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Density (flat) dispatched: {} tasks, {} blocks, {} groups",
                     m_flatTaskResult.densityTasks.size(), m_flatTaskResult.totalBlocks,
                     m_flatTaskResult.densityDispatch.groupCountX);
      }

      // DEBUG: 在 Phase 2 之后分段提交
      if (DEBUG_SEPARATE_PHASES)
      {
        GPU_LOG_INFO("[SectionGpuExecutor] Phase 2 Density recorded, submitting separately...");
        auto result = submitAndWaitPhaseInternal("Phase 2 Density");
        if (result != GpuResult::Success)
        {
          return result;
        }
      }

      return GpuResult::Success;
    }

    // ============================================================================
    // Biome 输出 Readback 实现
    // ============================================================================

    GpuResult SectionGpuExecutor::readbackBiomeResults(
        size_t sectionCount,
        uint16_t *outPalettes,
        uint8_t *outIndices,
        uint16_t *outPaletteSizes)
    {
      if (!m_enableBiomeOutput || !m_biomeOutputSSBO.isValid())
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Biome output not enabled or SSBO invalid");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0)
      {
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map biome output SSBO
      void *mappedData = nullptr;
      vmaMapMemory(allocator, m_biomeOutputSSBO.allocation, &mappedData);

      const uint32_t *gpuBiomeIds = static_cast<const uint32_t *>(mappedData);

      // 处理每个 Section
      for (size_t secIdx = 0; secIdx < sectionCount; secIdx++)
      {
        const uint32_t *sectionBiomes = gpuBiomeIds + secIdx * 64;

        // 构建调色盘: 收集唯一的 biome ID
        uint16_t palette[16] = {0};
        uint8_t indices[64] = {0};
        uint16_t paletteSize = 0;

        for (size_t i = 0; i < 64; i++)
        {
          uint16_t biomeId = static_cast<uint16_t>(sectionBiomes[i]);

          // 查找是否已在调色盘中
          int paletteIdx = -1;
          for (uint16_t p = 0; p < paletteSize; p++)
          {
            if (palette[p] == biomeId)
            {
              paletteIdx = static_cast<int>(p);
              break;
            }
          }

          // 如果不在调色盘中，添加
          if (paletteIdx < 0)
          {
            if (paletteSize < 16)
            {
              palette[paletteSize] = biomeId;
              paletteIdx = static_cast<int>(paletteSize);
              paletteSize++;
            }
            else
            {
              // 调色盘已满，使用最后一个 (罕见情况)
              paletteIdx = 15;
              GPU_LOG_WARN("[SectionGpuExecutor] Biome palette overflow in section %zu", secIdx);
            }
          }

          indices[i] = static_cast<uint8_t>(paletteIdx);
        }

        // 复制结果到输出缓冲区
        if (outPalettes)
        {
          std::memcpy(outPalettes + secIdx * 16, palette, sizeof(palette));
        }
        if (outIndices)
        {
          std::memcpy(outIndices + secIdx * 64, indices, sizeof(indices));
        }
        if (outPaletteSizes)
        {
          outPaletteSizes[secIdx] = paletteSize;
        }
      }

      vmaUnmapMemory(allocator, m_biomeOutputSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Biome readback completed: %zu sections", sectionCount);
      return GpuResult::Success;
    }

    // ============================================================================
    // Density 結果讀取 (用於調試)
    // ============================================================================

    GpuResult SectionGpuExecutor::readbackDensityResults(
        size_t sectionCount,
        float *outDensity,
        size_t samplesPerSection)
    {
      if (!m_densityOutputSSBO.isValid())
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Density output SSBO invalid");
        return GpuResult::ErrorNotInitialized;
      }

      if (sectionCount == 0 || outDensity == nullptr)
      {
        return GpuResult::Success;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map density output SSBO
      void *mappedData = nullptr;
      vmaMapMemory(allocator, m_densityOutputSSBO.allocation, &mappedData);

      const float *gpuDensity = static_cast<const float *>(mappedData);

      // 複製數據
      size_t totalSamples = sectionCount * samplesPerSection;
      std::memcpy(outDensity, gpuDensity, totalSamples * sizeof(float));

      vmaUnmapMemory(allocator, m_densityOutputSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Density readback completed: %zu sections × %zu samples",
                    sectionCount, samplesPerSection);
      return GpuResult::Success;
    }

    // ============================================================================
    // [DEBUG] Interpolated Cache 读取
    // ============================================================================

    size_t SectionGpuExecutor::debugReadbackInterpCache(float *outData, size_t maxFloats)
    {
      if (!m_interpCacheSSBO.isValid())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] InterpCache SSBO invalid");
        return 0;
      }

      if (outData == nullptr || maxFloats == 0)
      {
        return 0;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      // Map interp cache SSBO
      void *mappedData = nullptr;
      VkResult mapResult = vmaMapMemory(allocator, m_interpCacheSSBO.allocation, &mappedData);
      if (mapResult != VK_SUCCESS || mappedData == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map InterpCache SSBO: VkResult=%d", mapResult);
        return 0;
      }

      const float *gpuData = static_cast<const float *>(mappedData);
      size_t ssboFloats = m_interpCacheSSBO.size / sizeof(float);
      size_t copyCount = std::min(maxFloats, ssboFloats);

      std::memcpy(outData, gpuData, copyCount * sizeof(float));

      vmaUnmapMemory(allocator, m_interpCacheSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] InterpCache readback: %zu floats (SSBO size: %zu bytes)",
                    copyCount, m_interpCacheSSBO.size);
      return copyCount;
    }

    // ============================================================================
    // [NOTE] Aquifer/OreVein 噪声 debug 函数已移除
    // 新架构中 Phase 3 直接计算这些噪声，不再使用独立 SSBO
    // ============================================================================

    size_t SectionGpuExecutor::debugReadbackDepthNoise(
        size_t sectionCount, float *outData, size_t samplesPerSection)
    {
      if (!m_depthNoiseSSBO.isValid())
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Depth SSBO invalid or not enabled");
        return 0;
      }

      if (outData == nullptr || sectionCount == 0)
      {
        return 0;
      }

      auto &core = VulkanCore::instance();
      VmaAllocator allocator = core.getVmaAllocator();

      void *mappedData = nullptr;
      VkResult mapResult = vmaMapMemory(allocator, m_depthNoiseSSBO.allocation, &mappedData);
      if (mapResult != VK_SUCCESS || mappedData == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Depth SSBO: VkResult=%d", mapResult);
        return 0;
      }

      const float *gpuData = static_cast<const float *>(mappedData);
      size_t floatsPerSection = samplesPerSection; // 1 noise (depth)
      size_t totalFloats = sectionCount * floatsPerSection;
      size_t ssboFloats = m_depthNoiseSSBO.size / sizeof(float);
      size_t copyCount = std::min(totalFloats, ssboFloats);

      std::memcpy(outData, gpuData, copyCount * sizeof(float));

      vmaUnmapMemory(allocator, m_depthNoiseSSBO.allocation);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Depth readback: %zu floats (%zu sections)",
                    copyCount, sectionCount);
      return copyCount;
    }

    // ============================================================================

    InterpCacheInfo SectionGpuExecutor::getInterpCacheInfo() const
    {
      return m_interpCacheInfo;
    }

    // ============================================================================
    // Phase 3: Block Generation 实现
    // ============================================================================

    GpuResult SectionGpuExecutor::enableBlockGeneration()
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Cannot enable block generation: not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      // 配置 Phase 3
      m_blockGenConfig.cellWidth = m_config.densityCellWidth;
      m_blockGenConfig.cellHeight = m_config.densityCellHeight;
      m_blockGenConfig.updatePointCounts();
      m_blockGenConfig.enableAquifer = m_config.enableAquifer;
      m_blockGenConfig.enableOreVein = m_config.enableOreVein;
      m_blockGenConfig.maxSections = static_cast<uint32_t>(m_config.maxBatchSize);
      m_blockGenConfig.debugDensityMode = m_config.debugDensityMode;

      // Region Pool 是必需的 (Phase 3 只有 Region Cache 模式)
      if (m_regionPool == nullptr)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Region Pool not set, Phase 3 requires Region Pool");
        return GpuResult::ErrorInvalidParameter;
      }
      m_blockGenConfig.useAquiferRegionCache = true;
      // 关键修复: 从 Region Pool 获取自定义噪声数量
      m_blockGenConfig.regionCustomNoiseCount = m_regionPool->getCustomNoiseCount();

      // ========================================================================
      // 验证 IR 存在性
      // ========================================================================

      // 如果启用 Aquifer，验证 Aquifer IR 存在 (或有 InterpCache)
      if (m_config.enableAquifer && m_cacheAnalyzer)
      {
        const auto &cache3dResult = m_cacheAnalyzer->getCache3DResult();

        // 对于每个 Aquifer 噪声，必须满足：有 InterpCache 或 有对应的 IR
        // [0]=barrier, [1]=floodedness, [2]=fluidSpread, [3]=lava
        const char *aquiferNames[4] = {"barrier", "floodedness", "fluidSpread", "lava"};
        const IRType aquiferIRTypes[4] = {IRType::BarrierNoise, IRType::Floodedness, IRType::FluidSpread, IRType::LavaNoise};

        for (int i = 0; i < 4; i++)
        {
          bool hasInterp = (cache3dResult.findFirstInterpSlotForIR(aquiferIRTypes[i]) >= 0);
          bool hasIR = (m_aquiferNoiseIRs[i] != nullptr);

          if (!hasInterp && !hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] Aquifer noise '%s' has no InterpCache and no IR, noise will return 0",
                         aquiferNames[i]);
            // 注意: 这不是致命错误，噪声计算会返回 0 或未定义值
            // 在实际使用中，用户应该提供完整的 IR 或确保 InterpCache 存在
          }
        }
      }

      // 如果启用 OreVein，验证 OreVein IR 存在 (或有 InterpCache)
      if (m_config.enableOreVein && m_cacheAnalyzer)
      {
        const auto &cache3dResult = m_cacheAnalyzer->getCache3DResult();

        const char *oreVeinNames[3] = {"veinToggle", "veinRidged", "veinGap"};
        const IRType oreVeinIRTypes[3] = {IRType::VeinToggle, IRType::VeinRidged, IRType::VeinGap};

        for (int i = 0; i < 3; i++)
        {
          bool hasInterp = (cache3dResult.findFirstInterpSlotForIR(oreVeinIRTypes[i]) >= 0);
          bool hasIR = (m_oreVeinNoiseIRs[i] != nullptr);

          if (!hasInterp && !hasIR)
          {
            GPU_LOG_WARN("[SectionGpuExecutor] OreVein noise '%s' has no InterpCache and no IR, noise will return 0",
                         oreVeinNames[i]);
          }
        }
      }

      // ========================================================================
      // 配置 Phase 3 噪声索引 (新架构: 直接计算噪声)
      // ========================================================================

      // 从 IRCacheAnalyzer 获取 Interpolated Cache 信息
      // 重要：使用 IRCacheAnalyzer 的 irNoiseOffsets (按 IRType 枚举顺序合并)
      // 因为 SectionGpuExecutor::createMergedNoiseIR() 已弃用，现在使用 m_cacheAnalyzer->createMergedNoiseIR()
      if (m_cacheAnalyzer)
      {
        const auto &cache3dResult = m_cacheAnalyzer->getCache3DResult();
        const auto &cache2dResult = m_cacheAnalyzer->getCache2DResult();

        // --- Aquifer 噪声索引 ---
        // 对于每个 Aquifer 噪声，检查是否有 Interpolated 节点：
        // - 如果有 Interpolated，从 Interpolated Cache 读取
        // - 如果没有，使用 NormalNoise 直接计算 (使用 cache2dResult.irNoiseOffsets)
        if (m_config.enableAquifer)
        {
          // BarrierNoise (IRType = 10)
          int barrierInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::BarrierNoise);
          m_blockGenConfig.aquiferBarrierUseInterpCache = (barrierInterpSlot >= 0);
          m_blockGenConfig.aquiferBarrierNoiseIdx = barrierInterpSlot >= 0
                                                        ? static_cast<uint32_t>(barrierInterpSlot)
                                                        : cache2dResult.getNoiseOffset(IRType::BarrierNoise);

          // Floodedness (IRType = 9)
          int floodInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::Floodedness);
          m_blockGenConfig.aquiferFloodednessUseInterpCache = (floodInterpSlot >= 0);
          m_blockGenConfig.aquiferFloodednessNoiseIdx = floodInterpSlot >= 0
                                                            ? static_cast<uint32_t>(floodInterpSlot)
                                                            : cache2dResult.getNoiseOffset(IRType::Floodedness);

          // FluidSpread (IRType = 11)
          int spreadInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::FluidSpread);
          m_blockGenConfig.aquiferSpreadUseInterpCache = (spreadInterpSlot >= 0);
          m_blockGenConfig.aquiferSpreadNoiseIdx = spreadInterpSlot >= 0
                                                       ? static_cast<uint32_t>(spreadInterpSlot)
                                                       : cache2dResult.getNoiseOffset(IRType::FluidSpread);

          // LavaNoise (IRType = 8)
          int lavaInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::LavaNoise);
          m_blockGenConfig.aquiferLavaUseInterpCache = (lavaInterpSlot >= 0);
          m_blockGenConfig.aquiferLavaNoiseIdx = lavaInterpSlot >= 0
                                                     ? static_cast<uint32_t>(lavaInterpSlot)
                                                     : cache2dResult.getNoiseOffset(IRType::LavaNoise);

          GPU_LOG_INFO("[SectionGpuExecutor] Aquifer noise sources:");
          GPU_LOG_INFO("  barrier: %s, idx=%u",
                       m_blockGenConfig.aquiferBarrierUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.aquiferBarrierNoiseIdx);
          GPU_LOG_INFO("  floodedness: %s, idx=%u",
                       m_blockGenConfig.aquiferFloodednessUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.aquiferFloodednessNoiseIdx);
          GPU_LOG_INFO("  spread: %s, idx=%u",
                       m_blockGenConfig.aquiferSpreadUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.aquiferSpreadNoiseIdx);
          GPU_LOG_INFO("  lava: %s, idx=%u",
                       m_blockGenConfig.aquiferLavaUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.aquiferLavaNoiseIdx);
        }

        // --- OreVein 噪声索引 ---
        // 使用 cache2dResult.irNoiseOffsets (按 IRType 枚举顺序)
        if (m_config.enableOreVein)
        {
          // VeinToggle (IRType = 12)
          int toggleInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::VeinToggle);
          m_blockGenConfig.veinToggleUseInterpCache = (toggleInterpSlot >= 0);
          m_blockGenConfig.veinToggleCacheIdx = toggleInterpSlot >= 0
                                                    ? static_cast<uint32_t>(toggleInterpSlot)
                                                    : cache2dResult.getNoiseOffset(IRType::VeinToggle);

          // VeinRidged (IRType = 13)
          int ridgedInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::VeinRidged);
          m_blockGenConfig.veinRidgedUseInterpCache = (ridgedInterpSlot >= 0);
          m_blockGenConfig.veinRidgedCacheIdx = ridgedInterpSlot >= 0
                                                    ? static_cast<uint32_t>(ridgedInterpSlot)
                                                    : cache2dResult.getNoiseOffset(IRType::VeinRidged);

          // VeinGap (IRType = 14)
          int gapInterpSlot = cache3dResult.findFirstInterpSlotForIR(IRType::VeinGap);
          m_blockGenConfig.veinGapUseInterpCache = (gapInterpSlot >= 0);
          m_blockGenConfig.veinGapNoiseIdx = gapInterpSlot >= 0
                                                 ? static_cast<uint32_t>(gapInterpSlot)
                                                 : cache2dResult.getNoiseOffset(IRType::VeinGap);

          GPU_LOG_INFO("[SectionGpuExecutor] OreVein noise sources:");
          GPU_LOG_INFO("  veinToggle: %s, idx=%u",
                       m_blockGenConfig.veinToggleUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.veinToggleCacheIdx);
          GPU_LOG_INFO("  veinRidged: %s, idx=%u",
                       m_blockGenConfig.veinRidgedUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.veinRidgedCacheIdx);
          GPU_LOG_INFO("  veinGap: %s, idx=%u",
                       m_blockGenConfig.veinGapUseInterpCache ? "InterpCache" : "NormalNoise",
                       m_blockGenConfig.veinGapNoiseIdx);
        }

        // --- Interpolated Cache 布局参数 ---
        // 使用 m_interpCacheInfo (在 createPhase1InterpResources 中设置)
        m_blockGenConfig.interpSliceSize = m_interpCacheInfo.sliceSize;
        m_blockGenConfig.interpTotalCorners = m_interpCacheInfo.floatsPerNode; // totalCorners = floatsPerNode = sliceSize * totalSlices
        m_blockGenConfig.interpActiveCellCountY = m_interpCacheInfo.activeCellCountY;
        m_blockGenConfig.interpMinCellY = m_interpCacheInfo.minCellY;
        m_blockGenConfig.interpNodeCount = m_interpCacheInfo.interpNodeCount;
        m_blockGenConfig.interpTotalSlices = m_interpCacheInfo.totalSlices;
        GPU_LOG_INFO("[SectionGpuExecutor] Interp layout: sliceSize=%u, totalCorners=%u, activeCellY=%u, minCellY=%u, nodeCount=%u, totalSlices=%u",
                     m_blockGenConfig.interpSliceSize, m_blockGenConfig.interpTotalCorners,
                     m_blockGenConfig.interpActiveCellCountY, m_blockGenConfig.interpMinCellY,
                     m_blockGenConfig.interpNodeCount, m_blockGenConfig.interpTotalSlices);
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] No cache analyzer, using default noise indices");
      }

      // 更新方块 ID 配置
      m_blockIds.seaLevel = m_config.seaLevel;
      m_blockIds.lavaLevel = m_config.lavaLevel;
      m_blockIds.deepslateY = m_config.deepslateY;
      m_blockIds.minWorldY = m_config.minWorldY;
      m_blockIds.worldSeed = m_config.worldSeed;

      // 创建 Phase 3 资源
      GpuResult result = createPhase3Resources();
      if (result != GpuResult::Success)
      {
        return result;
      }

      m_enableBlockGeneration = true;
      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 Block Generation enabled");
      return GpuResult::Success;
    }

    GpuResult SectionGpuExecutor::createPhase3Resources()
    {
      VkDevice device = VulkanCore::instance().getDevice();

      // Region Pool 检查 (Phase 3 必须使用 Region Cache)
      const bool useRegionCache = (m_regionPool != nullptr);
      if (!useRegionCache)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 requires Region Pool but it's not set");
        return GpuResult::ErrorInvalidParameter;
      }

      // Phase 3 需要完整的噪声计算能力，包括：
      // - Set 0: Phase 3 专用资源 (UBO, Density, Block输出, 缓存访问)
      // - Set 1: 与 Phase 1/2 共享的噪声数据 (NoiseData, SplineData 等)

      // ========================================================================
      // 创建 Phase 3 Set 0 Descriptor Set Layout (扁平化架構)
      // ========================================================================
      // Phase 3 Set 0 bindings:
      // binding 0: SectionParams UBO (包含 region 信息) - 保留用於兼容
      // binding 1: DensityBuffer (Phase 2 输出的 density 数据)
      // binding 2: BlockOutputBuffer (输出)
      // binding 3: RegionPool SSBO (Cache2D 数据)
      // binding 4: Interpolated Cache SSBO (Phase 1 角点缓存)
      // binding 5: CacheAllInCell SSBO (可选)
      // binding 6: TaskBuffer SSBO (扁平化任務列表)
      // binding 7: PrefixSumBuffer SSBO (方塊數量前綴和)

      std::vector<VkDescriptorSetLayoutBinding> phase3Set0Bindings = {
          // binding 0: SectionParams UBO (保留)
          {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 1: DensityBuffer
          {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 2: BlockOutputBuffer
          {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 3: RegionPool SSBO
          {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 4: Interpolated Cache SSBO
          {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 5: CacheAllInCell SSBO (預留)
          {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 6: TaskBuffer SSBO (扁平化任務)
          {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
          // binding 7: PrefixSumBuffer SSBO (前綴和)
          {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
      };

      VkDescriptorSetLayoutCreateInfo set0LayoutInfo = {};
      set0LayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      set0LayoutInfo.bindingCount = static_cast<uint32_t>(phase3Set0Bindings.size());
      set0LayoutInfo.pBindings = phase3Set0Bindings.data();

      if (vkCreateDescriptorSetLayout(device, &set0LayoutInfo, nullptr, &m_phase3SetLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Set 0 layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline Layout (使用两个 Set: Set0 + Set1)
      // ========================================================================
      // Set 1 使用与 Phase 1/2 相同的 m_set1Layout
      // 扁平化架構: 無 Push Constants, taskCount 從 PrefixSum SSBO 讀取

      VkDescriptorSetLayout phase3Layouts[] = {m_phase3SetLayout, m_set1Layout};

      VkPipelineLayoutCreateInfo pipelineLayoutInfo = {};
      pipelineLayoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      pipelineLayoutInfo.setLayoutCount = 2; // Set 0 + Set 1
      pipelineLayoutInfo.pSetLayouts = phase3Layouts;
      pipelineLayoutInfo.pushConstantRangeCount = 0; // 無 Push Constants
      pipelineLayoutInfo.pPushConstantRanges = nullptr;

      if (vkCreatePipelineLayout(device, &pipelineLayoutInfo, nullptr, &m_phase3PipelineLayout) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline layout");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 生成 Phase 3 Shader 代码
      // ========================================================================

      std::string phase3GlslCode = generateBlockGenShader(m_blockIds, m_blockGenConfig);

      GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 shader code (%zu bytes):\n%s",
                    phase3GlslCode.size(), phase3GlslCode.substr(0, 500).c_str());

      // Dump Phase 3 shader to file for debugging
      {
        std::ofstream shaderFile("phase3_block_gen_shader.glsl");
        if (shaderFile.is_open())
        {
          shaderFile << phase3GlslCode;
          shaderFile.close();
          GPU_LOG_INFO("[SectionGpuExecutor] Dumped Phase 3 shader to phase3_block_gen_shader.glsl (%zu bytes)",
                       phase3GlslCode.size());
        }
      }

      // ========================================================================
      // 编译 Shader
      // ========================================================================

      ShaderCompiler shaderCompiler;
      auto spirvResult = shaderCompiler.compile(phase3GlslCode, ShaderType::Compute);

      if (!spirvResult.success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 shader compilation failed: {}",
                      spirvResult.errorMessage.c_str());
        return GpuResult::ErrorShaderCompileFailed;
      }

      // 创建 Shader Module
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = spirvResult.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = spirvResult.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_phase3ShaderModule) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      // ========================================================================
      // 创建 Phase 3 Pipeline (使用 Phase 3 专用 Layout)
      // ========================================================================

      VkComputePipelineCreateInfo pipelineInfo = {};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipelineInfo.stage.module = m_phase3ShaderModule;
      pipelineInfo.stage.pName = "main";
      pipelineInfo.layout = m_phase3PipelineLayout; // 使用 Phase 3 专用 Layout

      if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo,
                                   nullptr, &m_phase3Pipeline) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 pipeline");
        return GpuResult::ErrorPipelineCreateFailed;
      }

      // ========================================================================
      // 创建 Block 输出 SSBO (可读回，用于复制到 outputBuffer)
      // ========================================================================

      // 打包布局: 每个 uint32 存储 2 个 block ID
      //   - 低 16 位: blockId[2n]
      //   - 高 16 位: blockId[2n+1]
      // 每个 section 有 4096 blocks，打包后需要 2048 个 uint32
      size_t blockSsboSize = m_blockGenConfig.maxSections * 4096 * sizeof(uint16_t); // 实际每 block 2 字节

      // 使用 Readback Buffer (Host Visible + Host Cached)
      GpuResult bufferResult = ResourceSystem::instance().createReadbackBuffer(
          blockSsboSize,
          &m_blockOutputSSBO);

      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Block output SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // ========================================================================
      // 创建 Phase 3 扁平化架構 SSBO
      // ========================================================================

      // Task SSBO: SectionBlockTask[maxSections]
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t taskSsboSize = m_blockGenConfig.maxSections * SECTION_BLOCK_TASK_SIZE;
      bufferResult = ResourceSystem::instance().createBuffer(
          taskSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_phase3TaskSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Task SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // PrefixSum SSBO: { taskCount, totalBlocks, prefixSum[maxSections + 1] }
      // 頭部 2 個 uint32 + 前綴和數組
      // 注意: 需要 HostVisible 才能從 CPU 上傳數據
      size_t prefixSumSsboSize = (2 + m_blockGenConfig.maxSections + 1) * sizeof(uint32_t);
      bufferResult = ResourceSystem::instance().createBuffer(
          prefixSumSsboSize,
          BufferUsage::StorageBuffer | BufferUsage::HostVisible,
          &m_phase3PrefixSumSSBO);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 PrefixSum SSBO");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // Indirect Dispatch Buffer: VkDispatchIndirectCommand (12 bytes)
      size_t indirectBufferSize = sizeof(VkDispatchIndirectCommand);
      bufferResult = ResourceSystem::instance().createIndirectBuffer(
          indirectBufferSize, &m_phase3IndirectBuffer);
      if (bufferResult != GpuResult::Success)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Phase 3 Indirect Buffer");
        return GpuResult::ErrorBufferAllocationFailed;
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 扁平化 SSBO 創建: Task={}KB, PrefixSum={}KB, Indirect={}B",
                   taskSsboSize / 1024, prefixSumSsboSize / 1024, indirectBufferSize);

      // ========================================================================
      // 创建 Region Params UBO (保留用於兼容 SectionRegionParams)
      // ========================================================================

      if (useRegionCache)
      {
        size_t regionParamsSize = m_blockGenConfig.maxSections * sizeof(SectionRegionParamsGPU);

        GpuResult uboResult = ResourceSystem::instance().createUniformBuffer(
            regionParamsSize,
            &m_regionParamsUBO);

        if (uboResult != GpuResult::Success)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Failed to create Region Params UBO");
          return GpuResult::ErrorBufferAllocationFailed;
          ;
        }

        GPU_LOG_INFO("[SectionGpuExecutor] Region Params UBO created: {} KB ({} sections × {} bytes)",
                     regionParamsSize / 1024, m_blockGenConfig.maxSections, sizeof(SectionRegionParamsGPU));
      }

      // ========================================================================
      // 分配 Phase 3 Descriptor Set (只有 Set 0，Set 1 与 Phase 1/2 共享)
      // ========================================================================

      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_phase3SetLayout;

      if (vkAllocateDescriptorSets(device, &allocInfo, &m_phase3Descriptor) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Failed to allocate Phase 3 descriptor set");
        return GpuResult::ErrorDescriptorPoolExhausted;
      }

      // ========================================================================
      // 更新 Phase 3 Set 0 Descriptor 绑定
      // ========================================================================
      // Set 0 bindings:
      // binding 0: SectionParams UBO
      // binding 1: DensityBuffer
      // binding 2: BlockOutputBuffer
      // binding 3: RegionPool SSBO
      // binding 4: Interpolated Cache SSBO
      // binding 5: CacheAllInCell SSBO

      std::vector<VkWriteDescriptorSet> writes;
      std::vector<VkDescriptorBufferInfo> bufferInfos;
      bufferInfos.reserve(8);

      // binding 0: SectionParams UBO
      if (m_regionParamsUBO.isValid())
      {
        bufferInfos.push_back({m_regionParamsUBO.buffer, 0, m_regionParamsUBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 1: DensityBuffer (来自 Phase 2 的 DensityOutput SSBO)
      if (m_densityOutputSSBO.isValid())
      {
        bufferInfos.push_back({m_densityOutputSSBO.buffer, 0, m_densityOutputSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 1;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }
      else
      {
        GPU_LOG_WARN("[SectionGpuExecutor] Density output SSBO not available for Phase 3");
      }

      // binding 2: BlockOutputBuffer
      bufferInfos.push_back({m_blockOutputSSBO.buffer, 0, m_blockOutputSSBO.size});
      {
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 2;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 3: RegionPool SSBO
      if (m_regionPool != nullptr)
      {
        VkBuffer regionPoolBuffer = m_regionPool->getBuffer();
        VkDeviceSize regionPoolSize = m_regionPool->getBufferSize();

        if (regionPoolBuffer != VK_NULL_HANDLE)
        {
          bufferInfos.push_back({regionPoolBuffer, 0, regionPoolSize});
          VkWriteDescriptorSet write = {};
          write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          write.dstSet = m_phase3Descriptor;
          write.dstBinding = 3;
          write.descriptorCount = 1;
          write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          write.pBufferInfo = &bufferInfos.back();
          writes.push_back(write);
        }
        else
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Region Pool buffer not available");
        }
      }

      // binding 4: Interpolated Cache SSBO (Phase 1 角点缓存)
      if (m_interpCacheSSBO.isValid())
      {
        bufferInfos.push_back({m_interpCacheSSBO.buffer, 0, m_interpCacheSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 4;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }
      else
      {
        GPU_LOG_DEBUG("[SectionGpuExecutor] Interpolated Cache SSBO not available (may not be needed)");
      }

      // binding 5: CacheAllInCell SSBO (可选)
      if (m_cacheAllInCellSSBO.isValid())
      {
        bufferInfos.push_back({m_cacheAllInCellSSBO.buffer, 0, m_cacheAllInCellSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 5;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }
      else
      {
        GPU_LOG_DEBUG("[SectionGpuExecutor] CacheAllInCell SSBO not available (may not be needed)");
      }

      // binding 6: TaskBuffer SSBO (扁平化任務)
      if (m_phase3TaskSSBO.isValid())
      {
        bufferInfos.push_back({m_phase3TaskSSBO.buffer, 0, m_phase3TaskSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 6;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      // binding 7: PrefixSumBuffer SSBO (前綴和)
      if (m_phase3PrefixSumSSBO.isValid())
      {
        bufferInfos.push_back({m_phase3PrefixSumSSBO.buffer, 0, m_phase3PrefixSumSSBO.size});
        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_phase3Descriptor;
        write.dstBinding = 7;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &bufferInfos.back();
        writes.push_back(write);
      }

      if (!writes.empty())
      {
        vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                               writes.data(), 0, nullptr);
      }

      GPU_LOG_INFO("[SectionGpuExecutor] Phase 3 resources created (扁平化架構):");
      GPU_LOG_INFO("  - Block output SSBO: {} KB ({} sections × 4096 × uint16)",
                   blockSsboSize / 1024, m_blockGenConfig.maxSections);
      GPU_LOG_INFO("  - Task SSBO: {} KB, PrefixSum SSBO: {} KB",
                   m_phase3TaskSSBO.size / 1024, m_phase3PrefixSumSSBO.size / 1024);
      GPU_LOG_INFO("  - Interpolated Cache: {}, CacheAllInCell: {}",
                   m_interpCacheSSBO.isValid() ? "available" : "not available",
                   m_cacheAllInCellSSBO.isValid() ? "available" : "not available");

      return GpuResult::Success;
    }

    // ========================================================================
    // [DEPRECATED] 舊版非扁平化 Phase 3 執行函數
    // ========================================================================
    // 警告: 此函數已廢棄，扁平化版本在 execute() 中實現
    // Pipeline Layout 已不包含 Push Constants，調用此函數會導致 Vulkan 驗證錯誤
    GpuResult SectionGpuExecutor::executePhase3BlockGeneration(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        void *outputBuffer, size_t outputOffset)
    {
      GPU_LOG_ERROR("[SectionGpuExecutor] executePhase3BlockGeneration() is DEPRECATED! "
                    "Use the flat architecture in execute() instead.");
      return GpuResult::ErrorInvalidParameter; // 函數已廢棄，使用無效參數錯誤
    }

    // ========================================================================
    // 以下為已廢棄的舊版 Phase 3 執行程式碼，僅供參考
    // ========================================================================
#if 0  // DEPRECATED CODE - DO NOT COMPILE
    GpuResult SectionGpuExecutor::executePhase3BlockGeneration_DEPRECATED(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        void *outputBuffer, size_t outputOffset)
    {
      if (!m_enableBlockGeneration || !m_phase3Pipeline || !m_phase3Descriptor)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 not enabled or resources not created");
        return GpuResult::ErrorNotInitialized;
      }

      VkDevice device = VulkanCore::instance().getDevice();
      VmaAllocator allocator = VulkanCore::instance().getVmaAllocator();

      // 计算总 Section 数量
      size_t totalSections = 0;
      for (size_t col = 0; col < columnCount; col++)
      {
        totalSections += popcount32(columns[col].getReadySectionMask());
      }

      if (totalSections == 0)
      {
        return GpuResult::Success; // 没有需要处理的 Section
      }

      // Region Cache 模式检查
      // Phase 3 总是需要 SectionRegionParams UBO (包含 sectionWorldY 等坐标信息)
      const bool useRegionCache = m_regionPool != nullptr;

      // ========================================================================
      // Region Cache 模式: 填充 SectionRegionParams UBO
      // ========================================================================
      if (useRegionCache && m_regionParamsUBO.isValid())
      {
        // Map UBO
        void *mappedUBO = nullptr;
        vmaMapMemory(allocator, m_regionParamsUBO.allocation, &mappedUBO);
        SectionRegionParamsGPU *paramsArray = static_cast<SectionRegionParamsGPU *>(mappedUBO);

        uint32_t sectionIdx = 0;
        for (size_t col = 0; col < columnCount; col++)
        {
          const auto &group = columns[col];
          uint32_t readyMask = group.getReadySectionMask();

          // 计算当前 Chunk 所涉及的 4 个 Region
          // Aquifer 采样范围约 32 方块，可能涉及相邻 Region
          int32_t chunkX = group.chunkX;
          int32_t chunkZ = group.chunkZ;

          // 计算当前 Chunk 所在 Region
          RegionPos currentRegion = RegionPos::fromChunk(chunkX, chunkZ);

          // 计算 4 个可能涉及的 Region (2×2 范围)
          // [0]=当前, [1]=X+1, [2]=Z+1, [3]=X+1,Z+1
          RegionPos regions[4];
          regions[0] = currentRegion;
          regions[1] = {currentRegion.x + 1, currentRegion.z};
          regions[2] = {currentRegion.x, currentRegion.z + 1};
          regions[3] = {currentRegion.x + 1, currentRegion.z + 1};

          // 获取 4 个 Region 的 Slot 索引
          int32_t regionSlots[4];
          int32_t regionBaseChunks[8];
          for (int i = 0; i < 4; i++)
          {
            uint32_t slot = m_regionPool->getSlot(regions[i]);
            regionSlots[i] = (slot != REGION_INVALID_SLOT)
                                 ? static_cast<int32_t>(slot)
                                 : -1;
            regionBaseChunks[i * 2] = regions[i].baseChunkX();
            regionBaseChunks[i * 2 + 1] = regions[i].baseChunkZ();
          }

          // 为此 Chunk Column 的每个 Section 填充参数
          for (int secY = 0; secY < SECTIONS_PER_COLUMN; secY++)
          {
            if ((readyMask & (1u << secY)) == 0)
              continue;

            SectionRegionParamsGPU &params = paramsArray[sectionIdx];

            // Section 世界坐标
            params.sectionWorldX = chunkX * 16;
            params.sectionWorldY = m_config.minWorldY + secY * 16;
            params.sectionWorldZ = chunkZ * 16;
            params.taskType = 0; // TODO: 从任务组获取

            // 世界参数
            params.seaLevel = m_config.seaLevel;
            params.minWorldY = m_config.minWorldY;
            params.maxWorldY = m_config.maxWorldY;
            params.coarseSurfaceY = 64; // TODO: 从 VE 获取粗粒度表面

            // Chunk 坐标
            params.currentChunkX = chunkX;
            params.currentChunkZ = chunkZ;
            params.sectionIndex = sectionIdx;
            params.columnSlotIdx = static_cast<uint32_t>(col); // Column 在批次中的索引

            // Region 参数 (同一 Column 共享)
            std::memcpy(params.regionSlots, regionSlots, sizeof(regionSlots));
            std::memcpy(params.regionBaseChunks, regionBaseChunks, sizeof(regionBaseChunks));

            sectionIdx++;
          }
        }

        vmaUnmapMemory(allocator, m_regionParamsUBO.allocation);

        GPU_LOG_DEBUG("[SectionGpuExecutor] Filled Region Params UBO for %u sections",
                      sectionIdx);
      }

      // ========================================================================
      // 记录 Command Buffer
      // ========================================================================

      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkBeginCommandBuffer(m_commandBuffer, &beginInfo);

      // 绑定 Phase 3 Pipeline 和 Descriptor Sets (Set 0 + Set 1)
      vkCmdBindPipeline(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase3Pipeline);
      VkDescriptorSet phase3Sets[] = {m_phase3Descriptor, m_set1Descriptor};
      vkCmdBindDescriptorSets(m_commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_phase3PipelineLayout, 0, 2, phase3Sets, 0, nullptr);

      // 为每个 Section 发送 Push Constants (只有 sectionIndex) 并 Dispatch
      uint32_t sectionIdx = 0;

      for (size_t col = 0; col < columnCount; col++)
      {
        const auto &group = columns[col];
        uint32_t readyMask = group.getReadySectionMask();

        for (int secY = 0; secY < SECTIONS_PER_COLUMN; secY++)
        {
          if ((readyMask & (1u << secY)) == 0)
            continue;

          // Push Constants: 只需要 sectionIndex (4 bytes)
          uint32_t pushSectionIndex = sectionIdx;
          vkCmdPushConstants(m_commandBuffer, m_phase3PipelineLayout,
                             VK_SHADER_STAGE_COMPUTE_BIT,
                             0, sizeof(uint32_t), &pushSectionIndex);

          // 1 个工作组 (256 线程)，每线程处理 16 个方块
          vkCmdDispatch(m_commandBuffer, 1, 1, 1);

          sectionIdx++;
        }
      }

      // ========================================================================
      // 内存屏障: 确保 Compute Shader 写入完成后再访问
      // ========================================================================

      VkMemoryBarrier memoryBarrier = {};
      memoryBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      memoryBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      memoryBarrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;

      vkCmdPipelineBarrier(m_commandBuffer,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                           VK_PIPELINE_STAGE_HOST_BIT,
                           0, 1, &memoryBarrier, 0, nullptr, 0, nullptr);

      vkEndCommandBuffer(m_commandBuffer);

      // ========================================================================
      // 提交并等待
      // ========================================================================

      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_commandBuffer;

      vkResetFences(device, 1, &m_fence);

      VkQueue computeQueue = VulkanCore::instance().getComputeQueue();
      vkQueueSubmit(computeQueue, 1, &submitInfo, m_fence);
      vkWaitForFences(device, 1, &m_fence, VK_TRUE, UINT64_MAX);

      // ========================================================================
      // 复制到 outputBuffer (Block SSBO → SectionData.blocks[])
      // ========================================================================

      if (outputBuffer != nullptr)
      {
        auto &core = VulkanCore::instance();
        VmaAllocator allocator = core.getVmaAllocator();

        // Map Block Output SSBO
        void *mappedBlocks = nullptr;
        vmaMapMemory(allocator, m_blockOutputSSBO.allocation, &mappedBlocks);

        // GPU 输出的是 uint32_t (避免 16-bit storage 扩展要求)
        const uint32_t *gpuBlocks = static_cast<const uint32_t *>(mappedBlocks);
        uint8_t *outData = static_cast<uint8_t *>(outputBuffer) + outputOffset;

        // 遍历每个 Section，复制 blocks[] 到对应的 SectionData
        // SectionData 布局: Header (128 bytes) + blocks[4096] (8192 bytes) + ...
        // GPU 布局: [sectionIdx * 4096 + blockIdx] 为 uint32
        // 需要转换为 uint16 并复制

        constexpr size_t SECTION_DATA_SIZE = 12416; // SectionData 总大小
        constexpr size_t BLOCKS_OFFSET = 128;       // Header 大小

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < columnCount; col++)
        {
          const auto &group = columns[col];
          uint32_t readyMask = group.getReadySectionMask();

          for (int secY = 0; secY < SECTIONS_PER_COLUMN; secY++)
          {
            if ((readyMask & (1u << secY)) == 0)
              continue;

            // GPU SSBO 偏移: sectionIdx * 2048 (打包模式: 每个 uint32 存 2 个 block ID)
            // 4096 个 block IDs / 2 = 2048 个 uint32
            const uint32_t *srcBlocks = gpuBlocks + outputSectionIdx * 2048;

            // OutputBuffer 偏移: sectionIdx * SECTION_DATA_SIZE + BLOCKS_OFFSET
            uint8_t *dstSection = outData + outputSectionIdx * SECTION_DATA_SIZE;
            uint16_t *dstBlocks = reinterpret_cast<uint16_t *>(dstSection + BLOCKS_OFFSET);

            // 解包 2048 个 uint32 到 4096 个 uint16 block IDs
            // 每个 uint32 包含 2 个 16-bit block ID: low 16 bits + high 16 bits
            for (size_t i = 0; i < 2048; i++)
            {
              uint32_t packed = srcBlocks[i];
              dstBlocks[i * 2] = static_cast<uint16_t>(packed & 0xFFFF);             // low 16 bits
              dstBlocks[i * 2 + 1] = static_cast<uint16_t>((packed >> 16) & 0xFFFF); // high 16 bits
            }

            outputSectionIdx++;
          }
        }

        vmaUnmapMemory(allocator, m_blockOutputSSBO.allocation);

        GPU_LOG_DEBUG("[SectionGpuExecutor] Copied %u sections to output buffer",
                      outputSectionIdx);
      }

      GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 block generation: %zu sections completed",
                    totalSections);

      return GpuResult::Success;
    }
#endif // DEPRECATED CODE - DO NOT COMPILE

#endif // CRUST_USE_VULKAN

  } // namespace gpu
} // namespace crust
