/**
 * @file AquiferGridGpuExecutor.h
 * @brief Phase 2.5 Aquifer Grid GPU 執行器
 *
 * =============================================================================
 * 設計目標
 * =============================================================================
 *
 * 在 Phase 3 Block Generation 之前，預計算 Aquifer 水體網格:
 * 1. 遍歷 Aquifer 網格點 (16×12×16 間距)
 * 2. 在每個網格中心計算 FluidStatus
 * 3. 輸出到 SSBO 供 Phase 3 讀取
 *
 * =============================================================================
 * 原版 Aquifer 工作原理
 * =============================================================================
 *
 * Aquifer.java 中:
 * - 網格間距: X=16, Y=12, Z=16 blocks
 * - 每個網格生成一個隨機偏移的中心點
 * - 在中心點計算 FluidStatus (包含 floodedness, spread, lava, erosion, depth)
 * - Phase 3 找最近的 3 個中心點進行插值
 *
 * =============================================================================
 * 噪聲數據來源 - 統一使用 IR 編譯模式
 * =============================================================================
 *
 * 所有 6 個 Aquifer 相關 IR 都使用 compileDensityFunctionBody() 編譯:
 * - LavaNoise (IRType::LavaNoise)
 * - Floodedness (IRType::Floodedness)
 * - BarrierNoise (IRType::BarrierNoise)
 * - FluidSpread (IRType::FluidSpread)
 * - Erosion (IRType::Erosion) - 2D 氣候噪聲
 * - Depth (IRType::Depth) - 3D 深度函數
 *
 * IR 編譯模式 (m_inPhase2=false) 自動跳過 Cache2D 讀取。
 * 噪聲偏移量從 IRCacheAnalyzer::Cache2DAnalysisResult::irNoiseOffsets[] 獲取。
 *
 * =============================================================================
 */

#ifndef CRUST_AQUIFER_GRID_GPU_EXECUTOR_H
#define CRUST_AQUIFER_GRID_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/FlatTaskStructures.h"
#include "gpu/WorldgenBufferLayout.h"
#include "gpu/IRCacheAnalyzer.h"
#include "gpu/ResourceSystem.h" // 需要 GpuBuffer 的完整定義

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <vector>
#include <memory>
#include <string>

namespace crust
{
  // 前向聲明
  namespace generator
  {
    struct DensityIR;
  }

  namespace gpu
  {

    // 前向聲明
    class GpuRegionCache2DPool;

    /**
     * @brief Aquifer Grid 執行器配置
     *
     * 注意: 世界參數必須從 WorldgenPipelineSpec 顯式設置
     */
    struct AquiferGridConfig
    {
      // 世界參數 - 必須設置
      int32_t minWorldY;
      int32_t maxWorldY;
      int32_t seaLevel;
      int32_t lavaLevel;

      // Aquifer positionalRandomFactory 種子 (從 Java 傳入)
      uint32_t factorySeedLoX = 0;
      uint32_t factorySeedLoY = 0;
      uint32_t factorySeedHiX = 0;
      uint32_t factorySeedHiY = 0;

      // 最大批次大小
      uint32_t maxColumnsPerBatch = 256;
      uint32_t maxSectionsPerBatch = 256;

      uint32_t taskSSBOBinding = WorldgenDescriptorBindings::Aquifer::TASKS;
      uint32_t prefixSumSSBOBinding = WorldgenDescriptorBindings::Aquifer::PREFIX_SUM;
      uint32_t outputSSBOBinding = WorldgenDescriptorBindings::Aquifer::OUTPUT;
      uint32_t regionPoolBinding = WorldgenDescriptorBindings::Aquifer::REGION_POOL;
      uint32_t noiseDataBinding = WorldgenDescriptorBindings::Aquifer::NOISE_DATA;
      uint32_t columnInfoBinding = WorldgenDescriptorBindings::Aquifer::COLUMN_INFO;
    };

    /**
     * @brief Aquifer Grid 任務構建結果
     */
    struct AquiferGridBuildResult
    {
      std::vector<AquiferGridTask> tasks;
      std::vector<uint32_t> prefixSum;  ///< 前綴和 [0, ..., totalGridPoints]
      uint32_t totalGridPoints = 0;     ///< 總網格點數
      IndirectDispatchCommand dispatch; ///< Indirect dispatch 參數
      bool success = false;
    };

    /**
     * @brief Phase 2.5 Aquifer Grid GPU 執行器
     *
     * 負責在 Phase 2 (Density) 和 Phase 3 (Block Gen) 之間
     * 預計算 Aquifer 水體網格的 FluidStatus。
     */
    class AquiferGridGpuExecutor
    {
    public:
      AquiferGridGpuExecutor() = default;
      ~AquiferGridGpuExecutor();

      // 禁止複製
      AquiferGridGpuExecutor(const AquiferGridGpuExecutor &) = delete;
      AquiferGridGpuExecutor &operator=(const AquiferGridGpuExecutor &) = delete;

      /**
       * @brief 初始化執行器
       * @param config 配置
       * @param analyzer IR 緩存分析器（用於獲取 IR 和噪聲偏移量）
       * @param noiseDataSSBO 合併後的噪聲數據 SSBO (Set 1, binding 0)
       * @param regionPool Region Cache2D Pool (用於讀取表面高度)
       * @return 是否成功
       *
       * 內部會從 analyzer 獲取：
       * - 6 個 Aquifer 相關 IR: LavaNoise, Floodedness, BarrierNoise, FluidSpread, Erosion, Depth
       * - 對應的噪聲偏移量: irNoiseOffsets[IRType::X]
       *
       * 所有 IR 使用獨立編譯模式 (m_inPhase2=false)，跳過 Cache2D 讀取。
       */
      GpuResult initialize(
          const AquiferGridConfig &config,
          const IRCacheAnalyzer &analyzer,
          const GpuBuffer &noiseDataSSBO,
          const GpuBuffer &columnInfoSSBO,
          const GpuBuffer &endIslandSSBO,
          GpuRegionCache2DPool *regionPool);

      /**
       * @brief 關閉執行器，釋放資源
       */
      void shutdown();

      /**
       * @brief 是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // Size accessors (for SectionFrameRing to read during frame creation)
      const GpuBuffer& getTaskSSBO() const { return m_taskSSBO; }
      const GpuBuffer& getPrefixSumSSBO() const { return m_prefixSumSSBO; }
      const GpuBuffer& getIndirectSSBO() const { return m_indirectSSBO; }
      VkDescriptorSetLayout getDescriptorSetLayout() const { return m_descriptorSetLayout; }
      VkDescriptorSet getDescriptorSet() const { return m_descriptorSet; }

      /**
       * @brief 構建 Aquifer Grid 任務
       * @param columns Column 任務組
       * @param columnCount Column 數量
       * @param regionPool Region Cache2D Pool
       * @return 任務構建結果
       */
      AquiferGridBuildResult buildTasks(
          const struct ChunkColumnTaskGroup *columns,
          size_t columnCount,
          GpuRegionCache2DPool *regionPool);

      /**
       * @brief 提交並執行 Aquifer Grid 計算
       * @param buildResult 任務構建結果
       * @param commandBuffer Vulkan 命令緩衝區
       * @return 是否成功
       */
      GpuResult execute(
          const AquiferGridBuildResult &buildResult,
          VkCommandBuffer commandBuffer);

      /**
       * @brief 獲取 Aquifer Grid 輸出 SSBO
       * Phase 3 需要綁定此 SSBO 來讀取預計算的 FluidStatus
       */
      const GpuBuffer &getOutputSSBO() const { return m_outputSSBO; }

      // Per-frame resource swap (for SectionCommandRecorder during command recording)
      void setPerFrameBuffers(const GpuBuffer& task, const GpuBuffer& prefixSum,
                              const GpuBuffer& output, const GpuBuffer& indirect,
                              VkDescriptorSet descriptorSet) {
          m_taskSSBO = task;
          m_prefixSumSSBO = prefixSum;
          m_outputSSBO = output;
          m_indirectSSBO = indirect;
          m_descriptorSet = descriptorSet;
      }

#if CRUST_GPU_DEBUG_READBACK
      /**
       * @brief [Debug] 讀取 Aquifer Grid 輸出數據
       * @param buildResult 構建結果（用於獲取任務信息）
       * @param outData 輸出數據緩衝區
       * @return 是否成功
       *
       * 僅在 CRUST_GPU_DEBUG_READBACK=1 時可用
       */
      GpuResult debugReadOutput(
          const AquiferGridBuildResult &buildResult,
          std::vector<AquiferGridPoint> &outData);
#endif

    private:
      // 配置
      AquiferGridConfig m_config;
      GpuRegionCache2DPool *m_regionPool = nullptr;

      // IR 噪聲偏移量（從 analyzer 獲取）
      // 這些偏移量用於 GLSL 中的 sampleNormalNoise / IR 編譯
      uint32_t m_lavaNoise_offset = 0;
      uint32_t m_floodedness_offset = 0;
      uint32_t m_barrierNoise_offset = 0;
      uint32_t m_fluidSpread_offset = 0;
      uint32_t m_erosion_offset = 0;
      uint32_t m_depth_offset = 0;

      // 編譯好的 IR GLSL 代碼
      // 所有 Aquifer IR 都使用獨立編譯模式 (m_inPhase2=false)
      std::string m_compiledLavaNoise;    ///< IRType::LavaNoise
      std::string m_compiledFloodedness;  ///< IRType::Floodedness
      std::string m_compiledBarrierNoise; ///< IRType::BarrierNoise
      std::string m_compiledFluidSpread;  ///< IRType::FluidSpread
      std::string m_compiledErosion;      ///< IRType::Erosion
      std::string m_compiledDepth;        ///< IRType::Depth

      bool m_needsEndIsland = false;  ///< 編譯後的 IR 是否引用 EndIsland
      bool m_needsBlended = false;     ///< 編譯後的 IR 是否引用 BlendedNoise
      bool m_needsPerlinSimplex = false; ///< 編譯後的 IR 是否引用 PerlinSimplex
      bool m_initialized = false;

#ifdef CRUST_USE_VULKAN
      // Vulkan 資源
      VkShaderModule m_shaderModule = VK_NULL_HANDLE;
      VkPipeline m_pipeline = VK_NULL_HANDLE;
      VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout m_descriptorSetLayout = VK_NULL_HANDLE;
      VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;

      // SSBO
      GpuBuffer m_taskSSBO;      ///< AquiferGridTask[]
      GpuBuffer m_prefixSumSSBO; ///< PrefixSum
      GpuBuffer m_outputSSBO;    ///< AquiferGridPoint[]
      GpuBuffer m_indirectSSBO;  ///< IndirectDispatchCommand
      GpuBuffer m_endIslandSSBORef; ///< EndIsland 數據 (引用外部 buffer)
#endif

      // 私有方法
      GpuResult createShader();
      GpuResult createPipeline();
      GpuResult createDescriptors(const GpuBuffer &noiseDataSSBO, const GpuBuffer &columnInfoSSBO, const GpuBuffer &endIslandSSBO);
      GpuResult createSSBOs();

      /**
       * @brief 編譯單個 IR 為 GLSL 函數
       * @param ir IR 指針
       * @param irType IR 類型
       * @param noiseOffset 噪聲數據偏移量
       * @param functionName 生成的 GLSL 函數名
       * @param outCode 輸出編譯後的 GLSL 代碼
       * @return 是否成功
       */
      bool compileAquiferIR(const generator::DensityIR *ir,
                            IRType irType,
                            uint32_t noiseOffset,
                            const char *functionName,
                            std::string &outCode);
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_AQUIFER_GRID_GPU_EXECUTOR_H
