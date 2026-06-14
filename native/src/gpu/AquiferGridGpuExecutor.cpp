/**
 * @file AquiferGridGpuExecutor.cpp
 * @brief Phase 2.5 Aquifer Grid GPU 執行器實現
 *
 * =============================================================================
 * 設計概述
 * =============================================================================
 *
 * 原版 Minecraft Aquifer.java 行為:
 * 1. 網格間距: X=16, Y=12, Z=16 blocks
 * 2. 偏移量: gridX(x) = (x - 5) >> 4, gridY(y) = floorDiv(y + 1, 12), gridZ(z) = (z - 5) >> 4
 * 3. 中心點隨機化: fromGridX(gx, rand.nextInt(10)), fromGridY(gy, rand.nextInt(9)), ...
 * 4. 每個 Chunk 需要訪問的網格範圍: 2×3×2 鄰域 (dx∈[0,1], dy∈[-1,1], dz∈[0,1])
 *
 * 任務調度設計:
 * 1. 每個 Column 生成一個 AquiferGridTask
 * 2. 根據 sectionMask 計算 Y 區間 (minGridY, maxGridY)
 * 3. 網格點數 = gridSizeX × gridSizeY × gridSizeZ
 * 4. 使用 PrefixSum + Indirect Dispatch 進行彈性任務分配
 *
 * =============================================================================
 * Erosion/Depth IR 編譯
 * =============================================================================
 *
 * 使用 compileDensityFunctionBody() 編譯 erosion 和 depth IR:
 * - 設置 m_inPhase2=false，自動跳過 Cache2D 讀取
 * - 使用 irNoiseOffsets[IRType::Erosion/Depth] 作為噪聲偏移量
 * - 生成的函數重命名為 computeErosionIR() 和 computeDepthIR()
 *
 * =============================================================================
 */

#include "gpu/AquiferGridGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/GpuCommon.h" // GPU_LOG_ERROR 等
#include "gpu/ir_compiler.h"
#include "gpu/ShaderBuilder.h"
#include "gpu/WorldgenShaderSources.h"
#include "gpu/SectionBatchQueue.h" // for ChunkColumnTaskGroup
#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "generator/density_ir.h"
#include <cstring>

#ifdef CRUST_USE_VULKAN

namespace crust
{
  namespace gpu
  {

    // ========================================================================
    // 本地常量 (不與 FlatTaskStructures.h 重複的)
    // ========================================================================
    // 注意: AQUIFER_X_SPACING, AQUIFER_Y_SPACING, AQUIFER_Z_SPACING
    // 已在 FlatTaskStructures.h 中定義

    /// 原版 Aquifer 網格範圍常量
    constexpr int AQUIFER_X_RANGE = 10;
    constexpr int AQUIFER_Y_RANGE = 9;
    constexpr int AQUIFER_Z_RANGE = 10;
    constexpr int SAMPLE_OFFSET_X = -5;
    constexpr int SAMPLE_OFFSET_Z = -5;

    /// 每個 Chunk 需要訪問的網格範圍
    /// dx∈[0,1], dy∈[-1,1], dz∈[0,1] = 2×3×2 = 12 個鄰居網格
    /// 加上邊界擴展，實際範圍為 3×N×3 (N 由 Y 區間決定)
    constexpr int GRID_EXTEND_X = 2; // 額外 2 個網格 (左右各 1)
    constexpr int GRID_EXTEND_Z = 2; // 額外 2 個網格 (前後各 1)

    /// Compute Shader 工作組大小
    constexpr uint32_t AQUIFER_GRID_LOCAL_SIZE = 64;

    // ========================================================================
    // 輔助函數
    // ========================================================================

    /// 原版 gridX 計算
    static inline int gridX(int x)
    {
      return (x + SAMPLE_OFFSET_X) >> 4;
    }

    /// 原版 gridY 計算 (使用 floorDiv)
    static inline int gridY(int y)
    {
      return (y >= 0) ? y / AQUIFER_Y_SPACING
                      : (y - AQUIFER_Y_SPACING + 1) / AQUIFER_Y_SPACING;
    }

    static inline uint32_t maxGridPointsPerColumn(const AquiferGridConfig &config)
    {
      // Keep this formula identical to buildTasks()/FlatTaskBuilder. The full
      // world-height column is the worst case for the fixed-size output SSBO.
      const int minGridY = gridY(config.minWorldY + 1) - 1;
      const int maxGridY = gridY(config.maxWorldY + 1) + 1;
      const int gridSizeY = maxGridY - minGridY + 1;
      if (gridSizeY <= 0)
      {
        return 0;
      }

      constexpr uint32_t gridSizeX = 3;
      constexpr uint32_t gridSizeZ = 3;
      return gridSizeX * static_cast<uint32_t>(gridSizeY) * gridSizeZ;
    }

    /// 原版 gridZ 計算
    static inline int gridZ(int z)
    {
      return (z + SAMPLE_OFFSET_Z) >> 4;
    }

    /// 從網格索引計算方塊坐標
    static inline int fromGridX(int gx, int offset)
    {
      return (gx << 4) + offset;
    }

    static inline int fromGridY(int gy, int offset)
    {
      return gy * AQUIFER_Y_SPACING + offset;
    }

    static inline int fromGridZ(int gz, int offset)
    {
      return (gz << 4) + offset;
    }

    // ========================================================================
    // 構造/析構
    // ========================================================================

    AquiferGridGpuExecutor::~AquiferGridGpuExecutor()
    {
      shutdown();
    }

    // ========================================================================
    // 初始化
    // ========================================================================

    GpuResult AquiferGridGpuExecutor::initialize(
        const AquiferGridConfig &config,
        const IRCacheAnalyzer &analyzer,
        const GpuBuffer &noiseDataSSBO,
        const GpuBuffer &columnInfoSSBO,
        const GpuBuffer &endIslandSSBO,
        GpuRegionCache2DPool *regionPool)
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[AquiferGridGpuExecutor] Already initialized");
        return GpuResult::Success;
      }

      m_config = config;
      m_regionPool = regionPool;

      const auto &irSet = analyzer.getIRSet();
      const auto &cache2dResult = analyzer.getCache2DResult();

      // 從 analyzer 獲取噪聲偏移量
      m_lavaNoise_offset = cache2dResult.getNoiseOffset(IRType::LavaNoise);
      m_floodedness_offset = cache2dResult.getNoiseOffset(IRType::Floodedness);
      m_barrierNoise_offset = cache2dResult.getNoiseOffset(IRType::BarrierNoise);
      m_fluidSpread_offset = cache2dResult.getNoiseOffset(IRType::FluidSpread);
      m_erosion_offset = cache2dResult.getNoiseOffset(IRType::Erosion);
      m_depth_offset = cache2dResult.getNoiseOffset(IRType::Depth);

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Noise offsets: "
                   "lava=%u, flood=%u, barrier=%u, spread=%u, erosion=%u, depth=%u",
                   m_lavaNoise_offset, m_floodedness_offset, m_barrierNoise_offset,
                   m_fluidSpread_offset, m_erosion_offset, m_depth_offset);

      // 編譯所有 Aquifer IR (使用獨立編譯模式，跳過 Cache2D)
      // 所有 IR 必須可用，不允許使用默認實現

      if (!compileAquiferIR(irSet.get(IRType::LavaNoise), IRType::LavaNoise,
                            m_lavaNoise_offset, "computeLavaNoise", m_compiledLavaNoise))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] LavaNoise IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileAquiferIR(irSet.get(IRType::Floodedness), IRType::Floodedness,
                            m_floodedness_offset, "computeFloodedness", m_compiledFloodedness))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Floodedness IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileAquiferIR(irSet.get(IRType::BarrierNoise), IRType::BarrierNoise,
                            m_barrierNoise_offset, "computeBarrierNoise", m_compiledBarrierNoise))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] BarrierNoise IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileAquiferIR(irSet.get(IRType::FluidSpread), IRType::FluidSpread,
                            m_fluidSpread_offset, "computeFluidSpread", m_compiledFluidSpread))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] FluidSpread IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileAquiferIR(irSet.get(IRType::Erosion), IRType::Erosion,
                            m_erosion_offset, "computeErosion", m_compiledErosion))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Erosion IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      if (!compileAquiferIR(irSet.get(IRType::Depth), IRType::Depth,
                            m_depth_offset, "computeDepth", m_compiledDepth))
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Depth IR not available - IR compilation is mandatory");
        return GpuResult::ErrorInvalidParameter;
      }

      // 檢測編譯後的 IR 是否引用 EndIsland / BlendedNoise / PerlinSimplex
      {
        auto allIR = m_compiledLavaNoise + m_compiledFloodedness + m_compiledBarrierNoise
                   + m_compiledFluidSpread + m_compiledErosion + m_compiledDepth;
        m_needsEndIsland = (allIR.find("computeEndIsland") != std::string::npos);
        m_needsBlended = (allIR.find("sampleBlendedNoise") != std::string::npos);
        m_needsPerlinSimplex = (allIR.find("samplePerlinSimplex") != std::string::npos);
        if (m_needsEndIsland)
        {
          GPU_LOG_INFO("[AquiferGridGpuExecutor] EndIsland SSBO required (End dimension detected)");
          m_endIslandSSBORef = endIslandSSBO;
        }
        if (m_needsBlended)
          GPU_LOG_INFO("[AquiferGridGpuExecutor] BlendedNoise required (detected in IR)");
        if (m_needsPerlinSimplex)
          GPU_LOG_INFO("[AquiferGridGpuExecutor] PerlinSimplex required (detected in IR)");
      }

      // 創建 Vulkan 資源
      GpuResult result = createSSBOs();
      if (result != GpuResult::Success)
        return result;

      result = createDescriptors(noiseDataSSBO, columnInfoSSBO, endIslandSSBO);
      if (result != GpuResult::Success)
        return result;

      result = createShader();
      if (result != GpuResult::Success)
        return result;

      result = createPipeline();
      if (result != GpuResult::Success)
        return result;

      m_initialized = true;
      GPU_LOG_INFO("[AquiferGridGpuExecutor] Initialized successfully");
      return GpuResult::Success;
    }

    void AquiferGridGpuExecutor::shutdown()
    {
      if (!m_initialized)
        return;

      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      vkDeviceWaitIdle(device);

      // 釋放 Pipeline
      if (m_pipeline != VK_NULL_HANDLE)
      {
        vkDestroyPipeline(device, m_pipeline, nullptr);
        m_pipeline = VK_NULL_HANDLE;
      }

      // 釋放 Pipeline Layout
      if (m_pipelineLayout != VK_NULL_HANDLE)
      {
        vkDestroyPipelineLayout(device, m_pipelineLayout, nullptr);
        m_pipelineLayout = VK_NULL_HANDLE;
      }

      // 釋放 Shader Module
      if (m_shaderModule != VK_NULL_HANDLE)
      {
        vkDestroyShaderModule(device, m_shaderModule, nullptr);
        m_shaderModule = VK_NULL_HANDLE;
      }

      // 釋放 Descriptor Pool (會自動釋放其中的 Descriptor Sets)
      if (m_descriptorPool != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorPool(device, m_descriptorPool, nullptr);
        m_descriptorPool = VK_NULL_HANDLE;
        m_descriptorSet = VK_NULL_HANDLE;
      }

      // 釋放 Descriptor Set Layout
      if (m_descriptorSetLayout != VK_NULL_HANDLE)
      {
        vkDestroyDescriptorSetLayout(device, m_descriptorSetLayout, nullptr);
        m_descriptorSetLayout = VK_NULL_HANDLE;
      }

      // 釋放 SSBOs
      auto &resources = ResourceSystem::instance();
      resources.destroyBuffer(m_taskSSBO);
      resources.destroyBuffer(m_prefixSumSSBO);
      resources.destroyBuffer(m_outputSSBO);
      resources.destroyBuffer(m_indirectSSBO);

      m_initialized = false;
      GPU_LOG_INFO("[AquiferGridGpuExecutor] Shutdown complete");
    }

    // ========================================================================
    // 任務構建
    // ========================================================================

    AquiferGridBuildResult AquiferGridGpuExecutor::buildTasks(
        const ChunkColumnTaskGroup *columns,
        size_t columnCount,
        GpuRegionCache2DPool *regionPool)
    {
      AquiferGridBuildResult result;

      if (columns == nullptr || columnCount == 0)
      {
        result.success = true;
        return result;
      }

      if (columnCount > m_config.maxColumnsPerBatch)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Column count %zu exceeds maxColumnsPerBatch=%u",
                      columnCount, m_config.maxColumnsPerBatch);
        result.success = false;
        return result;
      }

      result.tasks.reserve(columnCount);
      result.prefixSum.reserve(columnCount + 1);
      result.prefixSum.push_back(0);

      uint32_t currentGridPointOffset = 0;

      for (size_t i = 0; i < columnCount; i++)
      {
        const auto &col = columns[i];
        uint32_t sectionMask = col.getReadySectionMask();

        if (sectionMask == 0)
        {
          // 空任務
          AquiferGridTask task;
          task.columnIdx = static_cast<uint32_t>(i);
          task.gridPointCount = 0;
          result.tasks.push_back(task);
          result.prefixSum.push_back(currentGridPointOffset);
          continue;
        }

        // 計算 Section Y 區間 (修復: 正確處理 section 0)
        int minSectionY = -1, maxSectionY = -1;
        for (int s = 0; s < 24; s++)
        {
          if (sectionMask & (1u << s))
          {
            if (minSectionY < 0)
              minSectionY = s;
            maxSectionY = s;
          }
        }

        // 計算方塊 Y 區間
        int minBlockY = m_config.minWorldY + minSectionY * 16;
        int maxBlockY = m_config.minWorldY + (maxSectionY + 1) * 16;

        // 計算網格 Y 區間
        // 根據原版 Aquifer.java 構造函數 (line 134-141):
        // minGridY = gridY(minY + 1) + (-1) = floorDiv(minY + 1 + 1, 12) - 1 = floorDiv(minY + 2, 12) - 1
        // 但原版 gridY(y) = floorDiv(y, 12)，所以：
        // minGridY = floorDiv(minY + 1, 12) - 1
        // maxGridY = floorDiv(minY + height + 1, 12) + 1
        // 其中 minY + height = maxY
        int minGridY = gridY(minBlockY + 1) - 1;
        int maxGridY = gridY(maxBlockY + 1) + 1;
        int gridSizeY = maxGridY - minGridY + 1;

        // 網格 X/Z 範圍
        // 根據原版 Aquifer.java 構造函數 (line 125-133):
        // minGridX = gridX(chunkMinBlockX + (-5)) + 0 = gridX(chunkX*16 - 5)
        // maxGridX = gridX(chunkMaxBlockX + (-5)) + 1 = gridX(chunkX*16 + 15 - 5) + 1 = gridX(chunkX*16 + 10) + 1
        // gridSizeX = maxGridX - minGridX + 1
        // 對於 chunkX=0: minGridX = gridX(-5) = -1, maxGridX = gridX(10)+1 = 0+1 = 1
        // gridSizeX = 1 - (-1) + 1 = 3 ✓
        int gridSizeX = 3;
        int gridSizeZ = 3;

        // 網格點總數
        uint32_t gridPointCount = static_cast<uint32_t>(gridSizeX * gridSizeY * gridSizeZ);

        // 構建任務
        AquiferGridTask task;
        task.columnIdx = static_cast<uint32_t>(i);
        task.gridPointCount = gridPointCount;

        task.minGridY = minGridY;
        task.maxGridY = maxGridY;
        task.gridOutputOffset = currentGridPointOffset;
        task.sectionMask = sectionMask;

        // 注意: RegionSlotParams 現在通過 columnIdx 從 ColumnInfo SSBO 讀取
        // 不再在 task 中重複存儲

        // 高精度坐標 (與 Phase 1 相同)
        double worldX = static_cast<double>(col.chunkX) * 16.0;
        double worldZ = static_cast<double>(col.chunkZ) * 16.0;
        task.absIntX = static_cast<int32_t>(worldX);
        task.absIntZ = static_cast<int32_t>(worldZ);
        task.absIntY = m_config.minWorldY;
        task.absFracX = 0.0f;
        task.absFracY = 0.0f;
        task.absFracZ = 0.0f;

        result.tasks.push_back(task);
        currentGridPointOffset += gridPointCount;
        result.prefixSum.push_back(currentGridPointOffset);
      }

      result.totalGridPoints = currentGridPointOffset;

      // 計算 Indirect Dispatch 參數
      result.dispatch.computeFromTotalItems(result.totalGridPoints, AQUIFER_GRID_LOCAL_SIZE);

      result.success = true;

      GPU_LOG_DEBUG("[AquiferGridGpuExecutor] Built %zu tasks with %u grid points",
                    result.tasks.size(), result.totalGridPoints);

      return result;
    }

    // ========================================================================
    // 執行
    // ========================================================================

    GpuResult AquiferGridGpuExecutor::execute(
        const AquiferGridBuildResult &buildResult,
        VkCommandBuffer commandBuffer)
    {
      return executeWithResources(buildResult, commandBuffer, m_taskSSBO, m_prefixSumSSBO,
                                  m_outputSSBO, m_indirectSSBO, m_descriptorSet);
    }

    GpuResult AquiferGridGpuExecutor::executeWithResources(
        const AquiferGridBuildResult &buildResult,
        VkCommandBuffer commandBuffer,
        GpuBuffer &taskSSBO,
        GpuBuffer &prefixSumSSBO,
        GpuBuffer &outputSSBO,
        GpuBuffer &indirectSSBO,
        VkDescriptorSet descriptorSet)
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      if (!buildResult.success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Refusing to execute failed build result");
        return GpuResult::ErrorInvalidParameter;
      }

      if (buildResult.totalGridPoints == 0)
      {
        return GpuResult::Success; // 無任務
      }

      auto &resources = ResourceSystem::instance();

      const VkDeviceSize requiredTaskSize =
          static_cast<VkDeviceSize>(buildResult.tasks.size() * sizeof(AquiferGridTask));
      const VkDeviceSize requiredPrefixSize =
          static_cast<VkDeviceSize>(8 + buildResult.prefixSum.size() * sizeof(uint32_t));
      const VkDeviceSize requiredOutputSize =
          static_cast<VkDeviceSize>(buildResult.totalGridPoints) * sizeof(AquiferGridPoint);

      if (requiredTaskSize > taskSSBO.size ||
          requiredPrefixSize > prefixSumSSBO.size ||
          requiredOutputSize > outputSSBO.size)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] SSBO capacity exceeded: "
                      "tasks required=%zu available=%zu, prefix required=%zu available=%zu, "
                      "output required=%zu available=%zu",
                      static_cast<size_t>(requiredTaskSize), static_cast<size_t>(taskSSBO.size),
                      static_cast<size_t>(requiredPrefixSize), static_cast<size_t>(prefixSumSSBO.size),
                      static_cast<size_t>(requiredOutputSize), static_cast<size_t>(outputSSBO.size));
        return GpuResult::ErrorInvalidParameter;
      }

      // ========================================================================
      // 1. 上傳任務數據到 Task SSBO
      // ========================================================================
      {
        void *mapped = resources.mapBuffer(taskSSBO);
        if (mapped)
        {
          size_t taskDataSize = buildResult.tasks.size() * sizeof(AquiferGridTask);
          std::memcpy(mapped, buildResult.tasks.data(), taskDataSize);
          resources.unmapBuffer(taskSSBO);
        }
        else
        {
          GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to map Task SSBO");
          return GpuResult::ErrorUnknown;
        }
      }

      // ========================================================================
      // 2. 上傳 PrefixSum 數據 (帶 header)
      // ========================================================================
      {
        void *mapped = resources.mapBuffer(prefixSumSSBO);
        if (mapped)
        {
          uint32_t *data = static_cast<uint32_t *>(mapped);
          // Header
          data[0] = static_cast<uint32_t>(buildResult.tasks.size()); // taskCount
          data[1] = buildResult.totalGridPoints;                     // totalItems
          // PrefixSum 數組 (從 offset 2 開始)
          std::memcpy(&data[2], buildResult.prefixSum.data(),
                      buildResult.prefixSum.size() * sizeof(uint32_t));
          resources.unmapBuffer(prefixSumSSBO);
        }
        else
        {
          GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to map PrefixSum SSBO");
          return GpuResult::ErrorUnknown;
        }
      }

      // ========================================================================
      // 3. 上傳 Indirect Dispatch 參數
      // ========================================================================
      {
        void *mapped = resources.mapBuffer(indirectSSBO);
        if (mapped)
        {
          uint32_t *cmd = static_cast<uint32_t *>(mapped);
          cmd[0] = buildResult.dispatch.groupCountX;
          cmd[1] = buildResult.dispatch.groupCountY;
          cmd[2] = buildResult.dispatch.groupCountZ;
          resources.unmapBuffer(indirectSSBO);

          GPU_LOG_DEBUG("[AquiferGridGpuExecutor] Indirect dispatch: %u grid points -> (%u, %u, %u) groups",
                        buildResult.totalGridPoints,
                        cmd[0], cmd[1], cmd[2]);
        }
        else
        {
          GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to map Indirect Buffer");
          return GpuResult::ErrorUnknown;
        }
      }

      // ========================================================================
      // 4. 綁定 Pipeline 和 Descriptor Set
      // ========================================================================
      vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, m_pipeline);
      vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                              m_pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);

      // ========================================================================
      // 5. Indirect Dispatch
      // ========================================================================
      vkCmdDispatchIndirect(commandBuffer, indirectSSBO.buffer, indirectSSBO.offset);

      GPU_LOG_DEBUG("[AquiferGridGpuExecutor] Phase 2.5 dispatched: %zu tasks, %u grid points",
                    buildResult.tasks.size(), buildResult.totalGridPoints);

      return GpuResult::Success;
    }

    // ========================================================================
    // Debug 讀取
    // ========================================================================

#if CRUST_GPU_DEBUG_READBACK
    GpuResult AquiferGridGpuExecutor::debugReadOutput(
        const AquiferGridBuildResult &buildResult,
        std::vector<AquiferGridPoint> &outData)
    {
      if (!m_initialized)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor::debugReadOutput] Not initialized");
        return GpuResult::ErrorNotInitialized;
      }

      if (buildResult.totalGridPoints == 0)
      {
        outData.clear();
        return GpuResult::Success;
      }

      auto &resources = ResourceSystem::instance();

      const VkDeviceSize requiredOutputSize =
          static_cast<VkDeviceSize>(buildResult.totalGridPoints) * sizeof(AquiferGridPoint);
      if (requiredOutputSize > m_outputSSBO.size)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor::debugReadOutput] Output SSBO too small: "
                      "required=%zu available=%zu",
                      static_cast<size_t>(requiredOutputSize), static_cast<size_t>(m_outputSSBO.size));
        return GpuResult::ErrorInvalidParameter;
      }

      // Map 輸出 SSBO
      void *mapped = resources.mapBuffer(m_outputSSBO);
      if (!mapped)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor::debugReadOutput] Failed to map Output SSBO");
        return GpuResult::ErrorUnknown;
      }

      // 讀取數據
      outData.resize(buildResult.totalGridPoints);
      std::memcpy(outData.data(), mapped, buildResult.totalGridPoints * sizeof(AquiferGridPoint));

      resources.unmapBuffer(m_outputSSBO);

      GPU_LOG_DEBUG("[AquiferGridGpuExecutor::debugReadOutput] Read %u grid points",
                    buildResult.totalGridPoints);

      return GpuResult::Success;
    }

#endif // CRUST_GPU_DEBUG_READBACK

    // ========================================================================
    // IR 編譯 - 統一方法
    // IR 編譯 - 統一方法
    // ========================================================================

    bool AquiferGridGpuExecutor::compileAquiferIR(
        const generator::DensityIR *ir,
        IRType irType,
        uint32_t noiseOffset,
        const char *functionName,
        std::string &outCode)
    {
      outCode.clear();

      if (!ir || ir->nodes.empty())
      {
        GPU_LOG_DEBUG("[AquiferGridGpuExecutor] IR %d is empty or null", static_cast<int>(irType));
        return false;
      }

      // 使用 compileDensityFunctionBody (設置 m_inPhase2=false，自動跳過 Cache2D)
      DensityIRCompiler compiler;
      IRCompileResult result = compiler.compileDensityFunctionBody(*ir, noiseOffset);

      if (!result.success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to compile IR %d: %s",
                      static_cast<int>(irType), result.errorMessage.c_str());
        return false;
      }

      // 重命名函數: computeDensity -> functionName
      std::string code = result.glslCode;
      size_t pos = code.find("float computeDensity(");
      if (pos != std::string::npos)
      {
        std::string replacement = std::string("float ") + functionName + "(";
        code.replace(pos, 21, replacement);
      }

      outCode = code;
      GPU_LOG_INFO("[AquiferGridGpuExecutor] Compiled %s: %u nodes, offset=%u",
                   functionName, result.nodeCount, noiseOffset);
      return true;
    }

    // ========================================================================
    // 私有方法 - Vulkan 資源創建
    // ========================================================================

    GpuResult AquiferGridGpuExecutor::createShader()
    {
      // 計算 Region Pool 衍生值
      uint32_t customNoiseCount = m_regionPool ? m_regionPool->getCustomNoiseCount() : 0;
      uint32_t slotSizeUints = 0;
      uint32_t skipSamplingYOffsetUints = 0;
      if (m_regionPool)
      {
        slotSizeUints = static_cast<uint32_t>(m_regionPool->getSlotSize() / sizeof(uint32_t));
        skipSamplingYOffsetUints = static_cast<uint32_t>(m_regionPool->getSkipSamplingYOffset() / sizeof(uint32_t));
      }
      else
      {
        slotSizeUints = static_cast<uint32_t>(calcRegionSlotSize(0) / sizeof(uint32_t));
        skipSamplingYOffsetUints = static_cast<uint32_t>(calcSkipSamplingYOffset(0) / sizeof(uint32_t));
      }

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Region Pool customNoiseCount: %u", customNoiseCount);

      WorldgenShaderBuildDescriptor desc;
      desc.shaderName = "worldgen.aquifer_grid";
      desc.rootSourceName = "worldgen/aquifer_grid.comp.glsl.in";
      desc.shaderType = ShaderType::Compute;
      desc.entryPoint = "main";
      desc.dumpGlsl = true;
      desc.dumpGlslPath = "aquifer_grid_shader.glsl";
      desc.preprocessOptions.emitLineMarkers = false;

      desc.virtualSource(
          "worldgen/generated/aquifer_lava_noise.glsl",
          m_compiledLavaNoise,
          "generated:aquifer_lava_noise_ir");
      desc.virtualSource(
          "worldgen/generated/aquifer_floodedness.glsl",
          m_compiledFloodedness,
          "generated:aquifer_floodedness_ir");
      desc.virtualSource(
          "worldgen/generated/aquifer_barrier_noise.glsl",
          m_compiledBarrierNoise,
          "generated:aquifer_barrier_noise_ir");
      desc.virtualSource(
          "worldgen/generated/aquifer_fluid_spread.glsl",
          m_compiledFluidSpread,
          "generated:aquifer_fluid_spread_ir");
      desc.virtualSource(
          "worldgen/generated/aquifer_erosion.glsl",
          m_compiledErosion,
          "generated:aquifer_erosion_ir");
      desc.virtualSource(
          "worldgen/generated/aquifer_depth.glsl",
          m_compiledDepth,
          "generated:aquifer_depth_ir");

      // 設置模板變量 (通過 ${VAR} 注入)
      desc.define("CUSTOM_NOISE_COUNT", std::to_string(customNoiseCount));
      desc.define("CACHE2D_SLOT_SIZE_UINTS", std::to_string(slotSizeUints));
      desc.define("REGION_SKIP_SAMPLING_Y_OFFSET_UINTS", std::to_string(skipSamplingYOffsetUints));
      // 世界參數
      desc.define("WORLD_MIN_Y", std::to_string(m_config.minWorldY));
      desc.define("WORLD_MAX_Y", std::to_string(m_config.maxWorldY));
      desc.define("SEA_LEVEL", std::to_string(m_config.seaLevel));
      desc.define("LAVA_LEVEL", std::to_string(m_config.lavaLevel));
      // 工廠種子
      desc.define("AQUIFER_FACTORY_SEED_LO_X", std::to_string(m_config.factorySeedLoX));
      desc.define("AQUIFER_FACTORY_SEED_LO_Y", std::to_string(m_config.factorySeedLoY));
      desc.define("AQUIFER_FACTORY_SEED_HI_X", std::to_string(m_config.factorySeedHiX));
      desc.define("AQUIFER_FACTORY_SEED_HI_Y", std::to_string(m_config.factorySeedHiY));
      // 工作組大小
      desc.define("LOCAL_SIZE", "64");
      // Bindings
      desc.define("TASK_BINDING", std::to_string(m_config.taskSSBOBinding));
      desc.define("PREFIX_SUM_BINDING", std::to_string(m_config.prefixSumSSBOBinding));
      desc.define("OUTPUT_BINDING", std::to_string(m_config.outputSSBOBinding));
      desc.define("REGION_POOL_BINDING", std::to_string(m_config.regionPoolBinding));
      desc.define("NOISE_DATA_BINDING", std::to_string(m_config.noiseDataBinding));
      desc.define("COLUMN_INFO_BINDING", std::to_string(m_config.columnInfoBinding));
      desc.define("END_ISLAND_BINDING", "6");
      // 條件性依賴
      desc.define("NEEDS_END_ISLAND", m_needsEndIsland ? "1" : "0");
      desc.define("NEEDS_BLENDED", m_needsBlended ? "1" : "0");
      desc.define("NEEDS_PERLIN_SIMPLEX", m_needsPerlinSimplex ? "1" : "0");

      // 構建 Shader
      ShaderBuilder shaderBuilder;
      ShaderBuildResult buildResult = shaderBuilder.build(makeWorldgenShaderBuildRequest(desc));
      if (!buildResult.success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Shader build failed: {}", buildResult.errorMessage);
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Shader built: glslHash={}, spirvHash={}, spirvBytes={}",
                   buildResult.glslHash.c_str(),
                   buildResult.spirvHash.c_str(),
                   buildResult.spirvCode.size() * sizeof(uint32_t));

      // 創建 Shader Module
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();
      VkShaderModuleCreateInfo moduleInfo = {};
      moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      moduleInfo.codeSize = buildResult.spirvCode.size() * sizeof(uint32_t);
      moduleInfo.pCode = buildResult.spirvCode.data();

      if (vkCreateShaderModule(device, &moduleInfo, nullptr, &m_shaderModule) != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create shader module");
        return GpuResult::ErrorShaderCompileFailed;
      }

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Shader module created successfully");
      return GpuResult::Success;
    }

    GpuResult AquiferGridGpuExecutor::createPipeline()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // ========================================================================
      // 創建 Pipeline Layout
      // ========================================================================
      VkPipelineLayoutCreateInfo layoutInfo = {};
      layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
      layoutInfo.setLayoutCount = 1;
      layoutInfo.pSetLayouts = &m_descriptorSetLayout;
      layoutInfo.pushConstantRangeCount = 0;
      layoutInfo.pPushConstantRanges = nullptr;

      VkResult vkResult = vkCreatePipelineLayout(device, &layoutInfo, nullptr, &m_pipelineLayout);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Pipeline Layout: %d", vkResult);
        return GpuResult::ErrorUnknown;
      }

      // ========================================================================
      // 創建 Compute Pipeline
      // ========================================================================
      VkComputePipelineCreateInfo pipelineInfo = {};
      pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
      pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
      pipelineInfo.stage.module = m_shaderModule;
      pipelineInfo.stage.pName = "main";
      pipelineInfo.layout = m_pipelineLayout;

      vkResult = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipeline);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Compute Pipeline: %d", vkResult);
        return GpuResult::ErrorUnknown;
      }

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Pipeline created successfully");
      return GpuResult::Success;
    }

    GpuResult AquiferGridGpuExecutor::createDescriptors(const GpuBuffer &noiseDataSSBO, const GpuBuffer &columnInfoSSBO, const GpuBuffer &endIslandSSBO)
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // ========================================================================
      // 創建 Descriptor Set Layout
      // Bindings (Set 0):
      //   0: TaskSSBO (readonly storage)
      //   1: PrefixSumSSBO (readonly storage)
      //   2: OutputSSBO (writeonly storage)
      //   3: RegionPoolSSBO (storage, coherent for atomic ops)
      //   4: NoiseDataSSBO (readonly storage)
      //   5: ColumnInfoSSBO (readonly storage) - shared RegionSlotParams
      //   6: EndIslandSSBO (readonly storage) - optional, only for End dimension
      // ========================================================================
      const uint32_t NUM_BINDINGS = m_needsEndIsland ? 7u : 6u;
      VkDescriptorSetLayoutBinding bindings[7] = {};

      // Binding 0: Task SSBO
      bindings[0].binding = m_config.taskSSBOBinding;
      bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[0].descriptorCount = 1;
      bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 1: PrefixSum SSBO
      bindings[1].binding = m_config.prefixSumSSBOBinding;
      bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[1].descriptorCount = 1;
      bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 2: Output SSBO
      bindings[2].binding = m_config.outputSSBOBinding;
      bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[2].descriptorCount = 1;
      bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 3: Region Pool SSBO
      bindings[3].binding = m_config.regionPoolBinding;
      bindings[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[3].descriptorCount = 1;
      bindings[3].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 4: NoiseData SSBO
      bindings[4].binding = m_config.noiseDataBinding;
      bindings[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[4].descriptorCount = 1;
      bindings[4].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 5: ColumnInfo SSBO (shared RegionSlotParams)
      bindings[5].binding = m_config.columnInfoBinding;
      bindings[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[5].descriptorCount = 1;
      bindings[5].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

      // Binding 6: EndIsland SSBO (optional, only for End dimension)
      if (m_needsEndIsland)
      {
        bindings[6].binding = 6;
        bindings[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[6].descriptorCount = 1;
        bindings[6].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
      }

      VkDescriptorSetLayoutCreateInfo layoutInfo = {};
      layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
      layoutInfo.bindingCount = NUM_BINDINGS;
      layoutInfo.pBindings = bindings;

      VkResult vkResult = vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &m_descriptorSetLayout);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Descriptor Set Layout: %d", vkResult);
        return GpuResult::ErrorUnknown;
      }

      // ========================================================================
      // 創建 Descriptor Pool
      // ========================================================================
      VkDescriptorPoolSize poolSizes[1] = {};
      poolSizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      poolSizes[0].descriptorCount = NUM_BINDINGS; // 6 個 SSBO

      VkDescriptorPoolCreateInfo poolInfo = {};
      poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
      poolInfo.maxSets = 1;
      poolInfo.poolSizeCount = 1;
      poolInfo.pPoolSizes = poolSizes;

      vkResult = vkCreateDescriptorPool(device, &poolInfo, nullptr, &m_descriptorPool);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Descriptor Pool: %d", vkResult);
        return GpuResult::ErrorUnknown;
      }

      // ========================================================================
      // 分配 Descriptor Set
      // ========================================================================
      VkDescriptorSetAllocateInfo allocInfo = {};
      allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
      allocInfo.descriptorPool = m_descriptorPool;
      allocInfo.descriptorSetCount = 1;
      allocInfo.pSetLayouts = &m_descriptorSetLayout;

      vkResult = vkAllocateDescriptorSets(device, &allocInfo, &m_descriptorSet);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to allocate Descriptor Set: %d", vkResult);
        return GpuResult::ErrorUnknown;
      }

      // ========================================================================
      // 更新 Descriptor Set
      // ========================================================================
      VkDescriptorBufferInfo taskInfo = {m_taskSSBO.buffer, 0, m_taskSSBO.size};
      VkDescriptorBufferInfo prefixSumInfo = {m_prefixSumSSBO.buffer, 0, m_prefixSumSSBO.size};
      VkDescriptorBufferInfo outputInfo = {m_outputSSBO.buffer, 0, m_outputSSBO.size};

      // Region Pool (如果有)
      VkDescriptorBufferInfo regionPoolInfo = {};
      if (m_regionPool && m_regionPool->isInitialized())
      {
        regionPoolInfo.buffer = m_regionPool->getBuffer();
        regionPoolInfo.offset = 0;
        regionPoolInfo.range = m_regionPool->getBufferSize();
      }
      else
      {
        // Dummy binding (使用 Task SSBO 作為占位)
        regionPoolInfo = taskInfo;
      }

      // NoiseData SSBO
      VkDescriptorBufferInfo noiseInfo = {noiseDataSSBO.buffer, 0, noiseDataSSBO.size};

      // ColumnInfo SSBO
      VkDescriptorBufferInfo columnInfo = {columnInfoSSBO.buffer, 0, columnInfoSSBO.size};

      // EndIsland SSBO (optional)
      VkDescriptorBufferInfo endIslandInfo = {};
      if (m_needsEndIsland && endIslandSSBO.isValid())
      {
        endIslandInfo = {endIslandSSBO.buffer, 0, endIslandSSBO.size};
      }

      VkWriteDescriptorSet writes[7] = {};

      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = m_descriptorSet;
      writes[0].dstBinding = m_config.taskSSBOBinding;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[0].pBufferInfo = &taskInfo;

      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = m_descriptorSet;
      writes[1].dstBinding = m_config.prefixSumSSBOBinding;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pBufferInfo = &prefixSumInfo;

      writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[2].dstSet = m_descriptorSet;
      writes[2].dstBinding = m_config.outputSSBOBinding;
      writes[2].descriptorCount = 1;
      writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[2].pBufferInfo = &outputInfo;

      writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[3].dstSet = m_descriptorSet;
      writes[3].dstBinding = m_config.regionPoolBinding;
      writes[3].descriptorCount = 1;
      writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[3].pBufferInfo = &regionPoolInfo;

      writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[4].dstSet = m_descriptorSet;
      writes[4].dstBinding = m_config.noiseDataBinding;
      writes[4].descriptorCount = 1;
      writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[4].pBufferInfo = &noiseInfo;

      writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[5].dstSet = m_descriptorSet;
      writes[5].dstBinding = m_config.columnInfoBinding;
      writes[5].descriptorCount = 1;
      writes[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[5].pBufferInfo = &columnInfo;

      if (m_needsEndIsland)
      {
        writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[6].dstSet = m_descriptorSet;
        writes[6].dstBinding = 6;
        writes[6].descriptorCount = 1;
        writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[6].pBufferInfo = &endIslandInfo;
      }

      vkUpdateDescriptorSets(device, NUM_BINDINGS, writes, 0, nullptr);

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Descriptors created and updated successfully");
      return GpuResult::Success;
    }

    GpuResult AquiferGridGpuExecutor::createSSBOs()
    {
      auto &resources = ResourceSystem::instance();

      // 計算所需大小
      // Task SSBO: 每個 Column 一個 AquiferGridTask
      VkDeviceSize taskSize =
          static_cast<VkDeviceSize>(m_config.maxColumnsPerBatch) * sizeof(AquiferGridTask);

      // PrefixSum SSBO: header (8 bytes) + prefixSum[maxColumns + 1] (4 bytes each)
      VkDeviceSize prefixSumSize = 8 + (m_config.maxColumnsPerBatch + 1) * sizeof(uint32_t);

      // Output SSBO: AquiferGridPoint × 最大網格點數。
      // Must match buildTasks()/FlatTaskBuilder exactly. For a vanilla
      // -64..320 world this is 3×35×3 = 315 points per column.
      const uint32_t maxPointsPerColumn = maxGridPointsPerColumn(m_config);
      if (maxPointsPerColumn == 0)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Invalid Aquifer output capacity for worldY=[%d,%d]",
                      m_config.minWorldY, m_config.maxWorldY);
        return GpuResult::ErrorInvalidParameter;
      }
      VkDeviceSize outputSize =
          static_cast<VkDeviceSize>(m_config.maxColumnsPerBatch) *
          maxPointsPerColumn *
          sizeof(AquiferGridPoint);

      // Indirect Dispatch Buffer: VkDispatchIndirectCommand (12 bytes)
      VkDeviceSize indirectSize = sizeof(uint32_t) * 3;

      GPU_LOG_INFO("[AquiferGridGpuExecutor] Creating SSBOs: task=%zu, prefixSum=%zu, output=%zu, indirect=%zu, maxPointsPerColumn=%u",
                   (size_t)taskSize, (size_t)prefixSumSize, (size_t)outputSize, (size_t)indirectSize,
                   maxPointsPerColumn);

      // 創建 Task SSBO (Host Visible，需要 CPU 上傳任務)
      GpuResult result = resources.createBuffer(
          taskSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible,
          &m_taskSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Task SSBO");
        return result;
      }

      // 創建 PrefixSum SSBO (Host Visible)
      result = resources.createBuffer(
          prefixSumSize,
          BufferUsage::StorageBuffer | BufferUsage::TransferDst | BufferUsage::HostVisible,
          &m_prefixSumSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create PrefixSum SSBO");
        return result;
      }

      // 創建 Output SSBO (Debug 模式使用 ReadbackBuffer 可讀回，Production 使用 DeviceLocal)
#if CRUST_GPU_DEBUG_READBACK
      result = resources.createReadbackBuffer(outputSize, &m_outputSSBO);
#else
      result = resources.createStorageBuffer(outputSize, &m_outputSSBO);
#endif
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Output SSBO");
        return result;
      }

      // 創建 Indirect Dispatch Buffer (Host Visible)
      result = resources.createIndirectBuffer(indirectSize, &m_indirectSSBO);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[AquiferGridGpuExecutor] Failed to create Indirect Buffer");
        return result;
      }

      GPU_LOG_INFO("[AquiferGridGpuExecutor] SSBOs created successfully");
      return GpuResult::Success;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
