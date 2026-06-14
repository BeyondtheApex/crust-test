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
#include "gpu/VerticalExistenceGpuExecutor.h"

// [DEBUG] 启用此宏导出 Density Shader 代码
#define DEBUG_DUMP_DENSITY_SHADER

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/PipelineSystem.h"
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "gpu/ir_compiler.h"
#include "gpu/gpu_data_layout.h"
#include "gpu/biome_bvh.h"
#include "gpu/SectionSchedulingHelper.h"
#include "generator/density_ir.h"
#include "world/ChunkColumn.h"
#include <sstream>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <fstream>
#include <chrono>
#include <algorithm>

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
      if (m_res->fence != VK_NULL_HANDLE)
      {
        vkDestroyFence(device, m_res->fence, nullptr);
        m_res->fence = VK_NULL_HANDLE;
      }

#if !CRUST_GPU_DEBUG_READBACK
      // 釋放 VkEvent
      if (m_res->phase1CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase1CompleteEvent, nullptr);
        m_res->phase1CompleteEvent = VK_NULL_HANDLE;
      }
      if (m_res->phase2CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase2CompleteEvent, nullptr);
        m_res->phase2CompleteEvent = VK_NULL_HANDLE;
      }
      if (m_res->phase25CompleteEvent != VK_NULL_HANDLE)
      {
        vkDestroyEvent(device, m_res->phase25CompleteEvent, nullptr);
        m_res->phase25CompleteEvent = VK_NULL_HANDLE;
      }
#endif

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
      resources.destroyBuffer(m_noiseDataSSBO);
      resources.destroyBuffer(m_splineDataSSBO);
      resources.destroyBuffer(m_blendedNoiseSSBO);
      resources.destroyBuffer(m_endIslandSSBO);
      resources.destroyBuffer(m_perlinSimplexSSBO);

      // 释放 Descriptor Set Layouts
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
      // m_res->phase2Descriptor 由 m_descriptorPool 管理，无需单独释放

      resources.destroyBuffer(m_res->densityOutputSSBO);

      // 释放 Beardifier 变体资源
      if (m_phase2BeardifierShaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_phase2BeardifierShaderModule, nullptr);
        m_phase2BeardifierShaderModule = VK_NULL_HANDLE;
      }
      if (m_phase2BeardifierPipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_phase2BeardifierPipeline, nullptr);
        m_phase2BeardifierPipeline = VK_NULL_HANDLE;
      }
      if (m_beardifierSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_beardifierSetLayout, nullptr);
        m_beardifierSetLayout = VK_NULL_HANDLE;
      }
      if (m_phase2BeardifierPipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_phase2BeardifierPipelineLayout, nullptr);
        m_phase2BeardifierPipelineLayout = VK_NULL_HANDLE;
      }
      resources.destroyBuffer(m_res->beardifierSSBO);
      m_hasBeardifier = false;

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
      // m_res->phase1InterpDescriptor 由 m_descriptorPool 管理，无需单独释放

      // 扁平化架构的新资源
      resources.destroyBuffer(m_res->phase1TaskSSBO);
      resources.destroyBuffer(m_res->phase1PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase1IndirectBuffer);
      resources.destroyBuffer(m_res->phase1GlobalConfigUBO);
      resources.destroyBuffer(m_res->columnInfoSSBO);

      // Phase 2 扁平化架构资源
      resources.destroyBuffer(m_res->phase2TaskSSBO);
      resources.destroyBuffer(m_res->phase2PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase2IndirectBuffer);
      resources.destroyBuffer(m_res->phase2GlobalConfigUBO);

      resources.destroyBuffer(m_res->interpCacheSSBO);
      resources.destroyBuffer(m_res->cacheAllInCellSSBO);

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
      // m_res->phase3Descriptor 由 m_descriptorPool 管理,无需单独释放
      m_res->phase3Descriptor = VK_NULL_HANDLE;
      resources.destroyBuffer(m_res->blockOutputSSBO);
      // 注意: 舊的 m_regionParamsUBO 已移除

      // 释放 Phase 3 扁平化架構 SSBO
      resources.destroyBuffer(m_res->phase3TaskSSBO);
      resources.destroyBuffer(m_res->phase3PrefixSumSSBO);
      resources.destroyBuffer(m_res->phase3IndirectBuffer);

      m_enableBlockGeneration = false;

      // 釋放 Phase 2.5 Aquifer Grid 執行器
      if (m_aquiferGridExecutor)
      {
        m_aquiferGridExecutor->shutdown();
        m_aquiferGridExecutor.reset();
      }
      m_phase25Initialized = false;

      // 釋放 Phase 1.5 Biome 執行器
      if (m_biomeGpuExecutor)
      {
        m_biomeGpuExecutor->shutdown();
        m_biomeGpuExecutor.reset();
      }
      m_phase15Initialized = false;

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
    // BiomeSearchTree 设置
    // ============================================================================

    void SectionGpuExecutor::setBiomeSearchTree(BiomeSearchTree tree)
    {
      m_biomeSearchTree = std::move(tree);
      GPU_LOG_INFO("[SectionGpuExecutor] Set BiomeSearchTree: {} entries",
                   m_biomeSearchTree.entries.size());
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
      if (m_res->phase1InterpDescriptor != VK_NULL_HANDLE && pool && pool->isInitialized())
      {
        VkDevice device = VulkanCore::instance().getDevice();

        VkDescriptorBufferInfo cache2dInfo = {pool->getBuffer(), 0,
                                              static_cast<VkDeviceSize>(pool->getBufferSize())};

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = m_res->phase1InterpDescriptor;
        write.dstBinding = WorldgenDescriptorBindings::Phase1::REGION_POOL;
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
      m_layout = config.bufferLayout;
      if (m_layout.maxColumnsPerBatch == 0)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] Missing WorldgenBufferLayout; initialize through WorldGenerator/WorldgenInitDesc");
        return GpuResult::ErrorInvalidParameter;
      }
      GPU_LOG_INFO("Initializing SectionGpuExecutor...");
      GPU_LOG_INFO("[SectionGpuExecutor] Config: enableBiomeOutput={}, biomeSearchTree.entries.size={}",
                   m_config.enableBiomeOutput, ir.biomeSearchTree.entries.size());

      // 存儲 BiomeSearchTree 以供後續 Phase 1.5 初始化使用
      m_biomeSearchTree = ir.biomeSearchTree;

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
      // 使用 IRCacheAnalyzer 的合并 IR
      // 这确保了与 VE 阶段使用相同的数据合并顺序 (按 IRType 枚举顺序)
      // ========================================================================
      if (!m_cacheAnalyzer)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] setCacheAnalysis() must be called before initialize()");
        return GpuResult::ErrorInvalidParameter;
      }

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
        // Climate array: [Temperature, Vegetation, Continentalness, Erosion, Depth, Offset(unused)]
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

      if (!m_mergedNoiseIR)
      {
        GPU_LOG_ERROR("Failed to create merged noise IR");
        return GpuResult::ErrorInvalidParameter;
      }
      result = uploadNoiseData(*m_mergedNoiseIR);
      if (result != GpuResult::Success)
        return result;

      // 注意: Biome BVH 和输出 SSBO 已移至 Phase 1.5 BiomeGpuExecutor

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

    // ============================================================================
    // 创建 Pipeline Layout
    // ============================================================================

    // ============================================================================
    // 创建 Buffers
    // ============================================================================

    // ============================================================================
    // 上传噪声数据
    // ============================================================================

    // 辅助函数：更新 Set 1 描述符
    // ============================================================================
    // Execute
    // ============================================================================

    // ============================================================================
    // 两阶段调度实现
    // ============================================================================

    // ========================================================================
    // submitBatchAsync: 非阻塞提交
    // ========================================================================
    // ========================================================================
    // Beardifier 数据上传
    // ========================================================================

#endif // CRUST_USE_VULKAN

  } // namespace gpu
} // namespace crust
