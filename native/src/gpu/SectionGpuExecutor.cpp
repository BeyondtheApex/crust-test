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

      if (columnCount == 0 || columnCount > m_layout.maxColumnsPerBatch)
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

      if (totalSections > m_layout.maxSectionsPerBatch)
      {
        return GpuResult::ErrorInvalidParameter;
      }

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 等待上一次执行完成
      VkResult fenceWaitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, UINT64_MAX);
      if (fenceWaitResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkWaitForFences failed: VkResult = %d", static_cast<int>(fenceWaitResult));
        return GpuResult::ErrorSubmitFailed;
      }

      VkResult fenceResetResult = vkResetFences(device, 1, &m_res->fence);
      if (fenceResetResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[SectionGpuExecutor] vkResetFences failed: VkResult = %d", static_cast<int>(fenceResetResult));
        return GpuResult::ErrorSubmitFailed;
      }

      // 录制 Command Buffer
      VkCommandBufferBeginInfo beginInfo = {};
      beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

      vkResetCommandBuffer(m_res->commandBuffer, 0);
      vkBeginCommandBuffer(m_res->commandBuffer, &beginInfo);

#if !CRUST_GPU_DEBUG_READBACK
      // Production 模式: 刷新待初始化的 SkipSamplingY slot
      if (m_regionCache2dPool && m_regionCache2dPool->hasPendingSkipSamplingYInit())
      {
        m_regionCache2dPool->flushPendingSkipSamplingYInit(m_res->commandBuffer);
      }
#endif

      // 两阶段调度模式
      // Execute Phase 1 Interp (如果有 Interpolated 节点)
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段
      GPU_LOG_DEBUG("[SectionGpuExecutor] ===== BATCH START: %zu columns, %zu sections =====", columnCount, totalSections);
      {
        auto result = executeTwoPhaseDispatch(columns, columnCount);
        if (result != GpuResult::Success)
        {
          vkEndCommandBuffer(m_res->commandBuffer);
          return result;
        }
      }

      // ========================================================================
      // Phase 3: Block Generation (扁平化架構 - Indirect Dispatch)
      // ========================================================================

      if (m_enableBlockGeneration && m_phase3Pipeline != VK_NULL_HANDLE &&
          m_res->phase3Descriptor != VK_NULL_HANDLE &&
          m_res->phase3TaskSSBO.isValid() && m_res->phase3PrefixSumSSBO.isValid())
      {
        VmaAllocator allocator = core.getVmaAllocator();

        // ====================================================================
        // 構建 Phase 3 扁平化任務 (使用 FlatTaskBuilder 的數據)
        // ====================================================================
        // 注意: Phase 3 任務是基於 Phase 2 任務構建的
        // 從 m_res->flatTaskResult 獲取 blockGenTasks 和 blockGenPrefixSum

        if (m_res->flatTaskResult.blockGenTasks.empty())
        {
          GPU_LOG_WARN("[SectionGpuExecutor] Phase 3: No block generation tasks available");
        }
        else
        {
          // 上傳 Task SSBO
          void *mappedTask = ResourceSystem::instance().mapBuffer(m_res->phase3TaskSSBO);
          if (mappedTask != nullptr)
          {
            size_t taskDataSize = m_res->flatTaskResult.blockGenTasks.size() * sizeof(SectionBlockTask);
            std::memcpy(mappedTask, m_res->flatTaskResult.blockGenTasks.data(), taskDataSize);
            ResourceSystem::instance().unmapBuffer(m_res->phase3TaskSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Task SSBO");
          }

          // 上傳 PrefixSum SSBO (帶元數據頭部)
          // 布局: { taskCount, totalBlocks, prefixSum[taskCount + 1] }
          void *mappedPrefixSum = ResourceSystem::instance().mapBuffer(m_res->phase3PrefixSumSSBO);
          if (mappedPrefixSum != nullptr)
          {
            uint32_t *prefixSumData = static_cast<uint32_t *>(mappedPrefixSum);

            // 頭部: taskCount, totalBlocks
            prefixSumData[0] = static_cast<uint32_t>(m_res->flatTaskResult.blockGenTasks.size()); // taskCount
            prefixSumData[1] = m_res->flatTaskResult.totalBlockGenBlocks;                         // totalBlocks

            // 前綴和數組 (從偏移 2 開始)
            size_t prefixSumArraySize = m_res->flatTaskResult.blockGenPrefixSum.size() * sizeof(uint32_t);
            std::memcpy(&prefixSumData[2], m_res->flatTaskResult.blockGenPrefixSum.data(), prefixSumArraySize);
            ResourceSystem::instance().unmapBuffer(m_res->phase3PrefixSumSSBO);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 PrefixSum SSBO");
          }

          // 上傳 Indirect Dispatch 參數
          void *mappedIndirect = ResourceSystem::instance().mapBuffer(m_res->phase3IndirectBuffer);
          if (mappedIndirect != nullptr)
          {
            VkDispatchIndirectCommand indirectCmd;
            indirectCmd.x = m_res->flatTaskResult.blockGenDispatch.groupCountX;
            indirectCmd.y = m_res->flatTaskResult.blockGenDispatch.groupCountY;
            indirectCmd.z = m_res->flatTaskResult.blockGenDispatch.groupCountZ;
            std::memcpy(mappedIndirect, &indirectCmd, sizeof(indirectCmd));
            ResourceSystem::instance().unmapBuffer(m_res->phase3IndirectBuffer);
          }
          else
          {
            GPU_LOG_ERROR("[SectionGpuExecutor] Failed to map Phase 3 Indirect Buffer");
          }

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 扁平化任務: %zu tasks, %u blocks, dispatch=(%u,%u,%u)",
                        m_res->flatTaskResult.blockGenTasks.size(),
                        m_res->flatTaskResult.totalBlockGenBlocks,
                        m_res->flatTaskResult.blockGenDispatch.groupCountX,
                        m_res->flatTaskResult.blockGenDispatch.groupCountY,
                        m_res->flatTaskResult.blockGenDispatch.groupCountZ);
        }

        // 注意: 舊的 Region Params UBO (SectionRegionParamsGPU) 已移除
        // Phase 3 現在使用扁平化 Task 結構 (SectionBlockTask)，其中包含 RegionSlotParams

        // 清零 Block Output SSBO (打包模式需要初始化為 0，因為使用 atomicOr)
        vkCmdFillBuffer(m_res->commandBuffer, m_res->blockOutputSSBO.buffer, 0,
                        m_res->blockOutputSSBO.size, 0);

        // Fill → Shader 內存屏障
        VkMemoryBarrier fillBarrier = {};
        fillBarrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        fillBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        fillBarrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;

        vkCmdPipelineBarrier(m_res->commandBuffer,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &fillBarrier, 0, nullptr, 0, nullptr);

        // ====================================================================
        // Phase 2 + Phase 2.5 → Phase 3 Buffer Memory Barriers
        //
        // Phase 3 需要讀取:
        //   1. Phase 2 輸出: m_res->densityOutputSSBO (Density 採樣值)
        //   2. Phase 2.5 輸出: AquiferGrid SSBO (FluidStatus)
        //
        // 注意: Phase 1.5 (Biome) 輸出是獨立的，Phase 3 可選擇讀取或不讀取
        // ====================================================================
        std::vector<VkBufferMemoryBarrier> phase3Barriers;

        // Barrier 1: Density Output (Phase 2 → Phase 3)
        if (m_res->densityOutputSSBO.isValid())
        {
          VkBufferMemoryBarrier densityBarrier = {};
          densityBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
          densityBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
          densityBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
          densityBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          densityBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
          densityBarrier.buffer = m_res->densityOutputSSBO.buffer;
          densityBarrier.offset = 0;
          densityBarrier.size = VK_WHOLE_SIZE;
          phase3Barriers.push_back(densityBarrier);
        }

        // Barrier 2: Aquifer Grid (Phase 2.5 → Phase 3)
        if (m_phase25Initialized && m_aquiferGridExecutor && m_aquiferGridExecutor->isInitialized())
        {
          const auto &aquiferSSBO = m_aquiferGridExecutor->getOutputSSBO();
          if (aquiferSSBO.isValid())
          {
            VkBufferMemoryBarrier aquiferBarrier = {};
            aquiferBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            aquiferBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            aquiferBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            aquiferBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            aquiferBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            aquiferBarrier.buffer = aquiferSSBO.buffer;
            aquiferBarrier.offset = 0;
            aquiferBarrier.size = VK_WHOLE_SIZE;
            phase3Barriers.push_back(aquiferBarrier);
          }

          // Phase 2.5 also writes skipSamplingAboveY into RegionCache2DPool.
          // Phase 3 reads that value before aquifer interpolation, so make the
          // RegionPool writes visible along with the AquiferGrid SSBO.
          if (m_regionCache2dPool && m_regionCache2dPool->isInitialized())
          {
            VkBufferMemoryBarrier regionPoolBarrier = {};
            regionPoolBarrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            regionPoolBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            regionPoolBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            regionPoolBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            regionPoolBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            regionPoolBarrier.buffer = m_regionCache2dPool->getBuffer();
            regionPoolBarrier.offset = 0;
            regionPoolBarrier.size = static_cast<VkDeviceSize>(m_regionCache2dPool->getBufferSize());
            phase3Barriers.push_back(regionPoolBarrier);
          }
        }

        if (!phase3Barriers.empty())
        {
#if !CRUST_GPU_DEBUG_READBACK
          // Production 模式: 使用 VkEvent + WaitEvents
          // Phase 3 只等待 Phase 2 和 Phase 2.5，不等待 Phase 1.5
          // 這樣 Phase 1.5 (Biome) 可以完全獨立並行執行
          std::vector<VkEvent> waitEvents;
          if (m_res->phase2CompleteEvent != VK_NULL_HANDLE)
          {
            waitEvents.push_back(m_res->phase2CompleteEvent);
          }
          if (m_res->phase25CompleteEvent != VK_NULL_HANDLE)
          {
            waitEvents.push_back(m_res->phase25CompleteEvent);
          }

          if (!waitEvents.empty())
          {
            vkCmdWaitEvents(
                m_res->commandBuffer,
                static_cast<uint32_t>(waitEvents.size()), waitEvents.data(),
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 2/2.5 寫入完成
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, // Phase 3 讀取開始
                0, nullptr,                           // 無全局 Memory Barrier
                static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                0, nullptr);

            GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 VkEvent WaitEvents: %zu events, %zu buffer barriers",
                          waitEvents.size(), phase3Barriers.size());
          }
          else
          {
            // Fallback: 如果沒有 Event，使用 Pipeline Barrier
            vkCmdPipelineBarrier(m_res->commandBuffer,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0,
                                 0, nullptr,
                                 static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                                 0, nullptr);
          }
#else
          // Debug 模式: 使用 Pipeline Barrier (等待所有 compute shader，便於調試)
          vkCmdPipelineBarrier(m_res->commandBuffer,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                               0,
                               0, nullptr,
                               static_cast<uint32_t>(phase3Barriers.size()), phase3Barriers.data(),
                               0, nullptr);

          GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 Barriers: %zu buffers (Density + Aquifer)",
                        phase3Barriers.size());
#endif
        }

        // 綁定 Phase 3 Pipeline 和 Descriptor Sets (Set 0 + Set 1)
        vkCmdBindPipeline(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_phase3Pipeline);
        VkDescriptorSet phase3Sets[] = {m_res->phase3Descriptor, m_set1Descriptor};
        vkCmdBindDescriptorSets(m_res->commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                m_phase3PipelineLayout, 0, 2, phase3Sets, 0, nullptr);

        // 無 Push Constants: taskCount 從 PrefixSum SSBO 讀取

        // Indirect Dispatch (扁平化架構)
        vkCmdDispatchIndirect(m_res->commandBuffer, m_res->phase3IndirectBuffer.buffer, 0);

        uint32_t taskCount = static_cast<uint32_t>(m_res->flatTaskResult.blockGenTasks.size());
        GPU_LOG_DEBUG("[SectionGpuExecutor] Phase 3 block generation (扁平化): %u tasks, %u blocks",
                      taskCount, m_res->flatTaskResult.totalBlockGenBlocks);
      }

      vkEndCommandBuffer(m_res->commandBuffer);

      // 提交执行
      VkSubmitInfo submitInfo = {};
      submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submitInfo.commandBufferCount = 1;
      submitInfo.pCommandBuffers = &m_res->commandBuffer;

      VkResult submitResult = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, m_res->fence);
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
        VkResult waitResult = vkWaitForFences(device, 1, &m_res->fence, VK_TRUE, UINT64_MAX);
        if (waitResult != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[SectionGpuExecutor] Phase 3 vkWaitForFences failed: VkResult = %d", static_cast<int>(waitResult));
          m_deviceLost = (waitResult == VK_ERROR_DEVICE_LOST);
          return GpuResult::ErrorDeviceLost;
        }

        VmaAllocator allocator = core.getVmaAllocator();

        // Map Block Output SSBO
        void *mappedBlocks = nullptr;
        vmaMapMemory(allocator, m_res->blockOutputSSBO.allocation, &mappedBlocks);

        // GPU 输出的是打包的 uint16 (每个 uint32 存储 2 个 block ID)
        // 布局与 CPU 端 uint16 数组兼容，可以直接 memcpy
        const uint16_t *gpuBlocks = static_cast<const uint16_t *>(mappedBlocks);
        uint8_t *outData = static_cast<uint8_t *>(outputBuffer) + outputOffset;

        // 遍历每个 Section，复制 blocks[] 到对应的 SectionData
        // SectionData 布局: Header (128 bytes) + blocks[4096] (8192 bytes) + ...
        // GPU 打包布局: [sectionIdx * 4096 + blockIdx] 直接是 uint16

        const size_t sectionDataSize = m_layout.sectionOutputStride;
        const size_t blocksOffset = m_layout.sectionBlockOffset;
        const size_t blocksSize = m_layout.sectionBlockBytes;

        uint32_t outputSectionIdx = 0;
        for (size_t col = 0; col < columnCount; col++)
        {
          const auto &group = columns[col];
          uint32_t readyMask = group.getReadySectionMask();

          for (uint32_t secY = 0; secY < m_layout.sectionsPerColumn; secY++)
          { // SECTIONS_PER_COLUMN
            if ((readyMask & (1u << secY)) == 0)
              continue;

            const uint16_t *srcBlocks = gpuBlocks + outputSectionIdx * m_layout.blocksPerSection;

            // OutputBuffer 偏移: sectionIdx * SECTION_DATA_SIZE + BLOCKS_OFFSET
            uint8_t *dstSection = outData + outputSectionIdx * sectionDataSize;
            uint16_t *dstBlocks = reinterpret_cast<uint16_t *>(dstSection + blocksOffset);

            // 直接 memcpy (打包布局与 uint16[] 兼容)
            std::memcpy(dstBlocks, srcBlocks, blocksSize);

            outputSectionIdx++;
          }
        }

        vmaUnmapMemory(allocator, m_res->blockOutputSSBO.allocation);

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
      if (m_initialized && m_res->fence != VK_NULL_HANDLE)
      {
        auto &core = VulkanCore::instance();
        VkResult result = vkWaitForFences(core.getDevice(), 1, &m_res->fence, VK_TRUE, UINT64_MAX);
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

    // ========================================================================
    // submitBatchAsync: 非阻塞提交
    // ========================================================================
    uint32_t SectionGpuExecutor::submitBatchAsync(
        const ChunkColumnTaskGroup *columns, size_t columnCount,
        const VEBatchData *veData,
        bool isBeardifierBatch)
    {
      if (!m_multiFrameInitialized || m_deviceLost)
        return UINT32_MAX;

      uint32_t frameIdx = m_currentFrame;
      auto &frame = m_frames[frameIdx];
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 如果此幀仍在途,等待它完成 (背壓控制)
      if (frame.submitted)
      {
        if (m_useTimelineSemaphore && frame.timelineSemaphore != VK_NULL_HANDLE)
        {
          core.waitSemaphoreValue(frame.timelineSemaphore, frame.timelineValue);
        }
        else
        {
          vkWaitForFences(device, 1, &frame.res.fence, VK_TRUE, UINT64_MAX);
        }
        resetFrameSubmitState(frame);
        if (m_framesInFlight > 0)
          m_framesInFlight--;
      }

      // Unpin 上一次此 slot 使用的 region slots (fence 已完成, GPU 不再讀取)
      unpinFrameRegionSlots(frame, m_regionCache2dPool);

      // ================================================================
      // 填充 VE 每幀參數 (fence 已等待完畢, 可安全寫入)
      // ================================================================
      if (veData && veData->regionCount > 0 && frame.veParamsBuffer.isValid())
      {
        auto &resources = ResourceSystem::instance();
        void *mapped = resources.mapBuffer(frame.veParamsBuffer);
        if (mapped)
        {
          std::memcpy(mapped, veData->params,
                      veData->regionCount * sizeof(VerticalScanParamsUBO));
          resources.unmapBuffer(frame.veParamsBuffer);
          // Flush for non-coherent host-visible memory
          vmaFlushAllocation(core.getVmaAllocator(), frame.veParamsBuffer.allocation, 0, VK_WHOLE_SIZE);
        }
        frame.veRegionCount = veData->regionCount;
        frame.needsCrossFrameVESync = veData->needsCrossFrameVESync;
        GPU_LOG_DEBUG("[TripleBuffer] Frame %u: VE params filled (%zu regions)",
                      frameIdx, veData->regionCount);
      }
      else
      {
        frame.veRegionCount = 0;
        frame.needsCrossFrameVESync = (veData && veData->needsCrossFrameVESync);
      }

      // 保存 Column 元數據 (用於 readback 映射)
      frame.columns.assign(columns, columns + columnCount);
      frame.totalSections = 0;
      for (size_t i = 0; i < columnCount; i++)
        frame.totalSections += columns[i].countReadySections();

      // ================================================================
      // Pin 本幀使用的 Region Pool slots (防止被後續幀的 allocateSlot 驅逐)
      // ================================================================
      if (m_regionCache2dPool)
      {
        std::unordered_set<uint32_t> usedSlots;
        // VE 新分配的 slots
        if (veData && veData->regionCount > 0)
        {
          for (size_t i = 0; i < veData->regionCount; i++)
          {
            if (veData->params[i].regionSlot >= 0)
              usedSlots.insert(static_cast<uint32_t>(veData->params[i].regionSlot));
          }
        }
        // 本幀 columns 引用的 region slots (Phase 1/2/3 會讀取)
        for (size_t i = 0; i < columnCount; i++)
        {
          uint32_t slot = m_regionCache2dPool->getSlotFromChunk(
              columns[i].chunkX, columns[i].chunkZ);
          if (slot != REGION_INVALID_SLOT)
            usedSlots.insert(slot);
        }
        if (!usedSlots.empty())
        {
          frame.pinnedRegionSlots.assign(usedSlots.begin(), usedSlots.end());
          m_regionCache2dPool->pinSlots(frame.pinnedRegionSlots.data(),
                                        frame.pinnedRegionSlots.size());
          GPU_LOG_DEBUG("[TripleBuffer] Frame %u: pinned %zu region slots",
                        frameIdx, frame.pinnedRegionSlots.size());
        }
      }

      // 錄制命令
      GpuResult result = recordFrameCommands(frameIdx, columns, columnCount, isBeardifierBatch);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[TripleBuffer] recordFrameCommands failed for frame %u", frameIdx);
        abortFrameSubmit(frame, m_regionCache2dPool);
        return UINT32_MAX;
      }

      // Transfer Queue 模式: 拷贝命令在独立 command buffer 上录制
      if (m_useTransferQueue && frame.transferCommandPool != VK_NULL_HANDLE)
      {
        result = recordTransferCommands(frameIdx);
        if (result != GpuResult::Success)
        {
          GPU_LOG_ERROR("[TripleBuffer] recordTransferCommands failed for frame %u", frameIdx);
          abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }
      }

      // ================================================================
      // 提交 Compute Queue
      // ================================================================
      if (m_useTimelineSemaphore && frame.timelineSemaphore != VK_NULL_HANDLE)
      {
        // Timeline Semaphore: Compute 完成后信号 value+1
        // Transfer Queue (如果有) 等待 value+1, 完成后信号 value+2
        uint64_t computeSignalValue = frame.timelineValue + 1;

        VkTimelineSemaphoreSubmitInfo timelineInfo = {};
        timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        timelineInfo.signalSemaphoreValueCount = 1;
        timelineInfo.pSignalSemaphoreValues = &computeSignalValue;

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.pNext = &timelineInfo;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;
        submitInfo.signalSemaphoreCount = 1;
        submitInfo.pSignalSemaphores = &frame.timelineSemaphore;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, VK_NULL_HANDLE);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit (timeline) failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          abortFrameSubmit(frame, m_regionCache2dPool);
          return UINT32_MAX;
        }

        if (m_useTransferQueue && frame.transferCommandBuffer != VK_NULL_HANDLE &&
            frame.transferCommandPool != VK_NULL_HANDLE)
        {
          // Transfer Queue: 等待 Compute 完成 (value+1), 然后执行 copy, 完成后信号 value+2
          uint64_t transferWaitValue = computeSignalValue;
          uint64_t transferSignalValue = computeSignalValue + 1;
          VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

          VkTimelineSemaphoreSubmitInfo transferTimelineInfo = {};
          transferTimelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
          transferTimelineInfo.waitSemaphoreValueCount = 1;
          transferTimelineInfo.pWaitSemaphoreValues = &transferWaitValue;
          transferTimelineInfo.signalSemaphoreValueCount = 1;
          transferTimelineInfo.pSignalSemaphoreValues = &transferSignalValue;

          VkSubmitInfo transferSubmit = {};
          transferSubmit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          transferSubmit.pNext = &transferTimelineInfo;
          transferSubmit.waitSemaphoreCount = 1;
          transferSubmit.pWaitSemaphores = &frame.timelineSemaphore;
          transferSubmit.pWaitDstStageMask = &waitStage;
          transferSubmit.commandBufferCount = 1;
          transferSubmit.pCommandBuffers = &frame.transferCommandBuffer;
          transferSubmit.signalSemaphoreCount = 1;
          transferSubmit.pSignalSemaphores = &frame.timelineSemaphore;

          vr = vkQueueSubmit(core.getTransferQueue(), 1, &transferSubmit, VK_NULL_HANDLE);
          if (vr != VK_SUCCESS)
          {
            GPU_LOG_ERROR("[TripleBuffer] Transfer queue submit failed: %d", (int)vr);
            // Transfer 失敗: staging buffer 不會收到 copy, 標記此幀數據不可用
            frame.timelineValue = computeSignalValue;
            frame.transferFailed = true;
          }
          else
          {
            frame.timelineValue = transferSignalValue;
            frame.transferSubmitted = true;
          }
        }
        else
        {
          // 无 Transfer Queue: value+1 就是最终值 (copy 在 compute CB 尾部)
          frame.timelineValue = computeSignalValue;
        }
      }
      else
      {
        // Fallback: 传统 Fence 模式
        vkResetFences(device, 1, &frame.res.fence);

        VkSubmitInfo submitInfo = {};
        submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &frame.res.commandBuffer;

        VkResult vr = vkQueueSubmit(core.getComputeQueue(), 1, &submitInfo, frame.res.fence);
        if (vr != VK_SUCCESS)
        {
          GPU_LOG_ERROR("[TripleBuffer] vkQueueSubmit failed: %d", (int)vr);
          m_deviceLost = (vr == VK_ERROR_DEVICE_LOST);
          abortFrameSubmit(frame, m_regionCache2dPool);
          if (restoreSignaledFrameFence(frame, device) != GpuResult::Success)
          {
            GPU_LOG_ERROR("[TripleBuffer] Failed to restore signaled fence after submit failure");
          }
          return UINT32_MAX;
        }
      }

      frame.submitted = true;
      m_framesInFlight++;

      // 推進到下一幀
      m_currentFrame = (m_currentFrame + 1) % m_frameCount;

      GPU_LOG_DEBUG("[TripleBuffer] Frame %u submitted (%zu sections), next=%u, inFlight=%u",
                    frameIdx, frame.totalSections, m_currentFrame, m_framesInFlight);
      return frameIdx;
    }

    // ========================================================================
    // Beardifier 数据上传
    // ========================================================================

    bool SectionGpuExecutor::uploadBeardifierData(
        uint32_t frameIndex,
        const void *rigids, uint32_t rigidCount,
        const void *junctions, uint32_t junctionCount)
    {
      if (!m_hasBeardifier || frameIndex >= MAX_FRAMES_IN_FLIGHT)
        return false;

      auto &frame = m_frames[frameIndex];
      if (!frame.res.beardifierSSBO.isValid())
        return false;

      // SSBO 布局: Header(16B) + BeardifierRigid[rigidCount] + BeardifierJunction[junctionCount]
      constexpr size_t HEADER_SIZE = 16;
      size_t rigidBytes = rigidCount * sizeof(BeardifierRigid);
      size_t junctionBytes = junctionCount * sizeof(BeardifierJunction);
      size_t totalSize = HEADER_SIZE + rigidBytes + junctionBytes;

      if (totalSize > frame.res.beardifierSSBO.size)
      {
        GPU_LOG_ERROR("[Beardifier] Data exceeds SSBO capacity: {} > {}", totalSize, frame.res.beardifierSSBO.size);
        return false;
      }

      // Map & write
      auto *mapped = static_cast<uint8_t *>(ResourceSystem::instance().mapBuffer(frame.res.beardifierSSBO));
      if (!mapped)
        return false;

      // Header: [pieceCount, junctionCount, _pad0, _pad1]
      auto *header = reinterpret_cast<uint32_t *>(mapped);
      header[0] = rigidCount;
      header[1] = junctionCount;
      header[2] = 0;
      header[3] = 0;

      // Rigids
      if (rigidCount > 0 && rigids)
        memcpy(mapped + HEADER_SIZE, rigids, rigidBytes);

      // Junctions
      if (junctionCount > 0 && junctions)
        memcpy(mapped + HEADER_SIZE + rigidBytes, junctions, junctionBytes);

      ResourceSystem::instance().unmapBuffer(frame.res.beardifierSSBO);
      return true;
    }

#endif // CRUST_USE_VULKAN

  } // namespace gpu
} // namespace crust
