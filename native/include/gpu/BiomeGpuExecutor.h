/**
 * @file BiomeGpuExecutor.h
 * @brief Phase 1.5 Biome GPU 執行器
 *
 * =============================================================================
 * 功能
 * =============================================================================
 *
 * Phase 1.5: 獨立的 Biome 計算階段
 * - 輸入: RegionCache2DPool (2D Climate 參數) + Depth IR
 * - 輸出: 每 Section 64 個 biome ID (4×4×4 quarts)
 * - 可與 Phase 1/2/3 並行執行
 *
 * =============================================================================
 * 採樣網格
 * =============================================================================
 *
 * 每 Section 64 個採樣點 (4×4×4 quarts)
 * 一個線程負責一個 quart 點
 *
 * Quart 布局: Y-Z-X 順序
 * idx = qLocalY * 16 + qLocalZ * 4 + qLocalX
 *
 * =============================================================================
 */

#ifndef CRUST_BIOME_GPU_EXECUTOR_H
#define CRUST_BIOME_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/ResourceSystem.h" // GpuBuffer
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/IRCacheAnalyzer.h"
#include "gpu/biome_bvh.h"
#include "gpu/FlatTaskStructures.h" // BiomeSectionTask, BiomeTaskBuildResult
#include "gpu/WorldgenBufferLayout.h"
#include "generator/density_ir.h"
#include <memory>
#include <vector>
#include <cstdint>

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 配置結構
    // ============================================================================

    /**
     * @brief Biome 執行器配置
     *
     * 注意: 世界高度參數必須從 WorldgenPipelineSpec 顯式設置
     */
    struct BiomeGpuExecutorConfig
    {
      /// 世界 Y 範圍 - 必須設置
      int32_t minWorldY;
      int32_t maxWorldY;

      /// 海平面 - 必須設置
      int32_t seaLevel;

      /// 自定義噪聲數量 (從 Cache2D 分析獲取)
      uint32_t customNoiseCount = 0;

      /// BVH 搜索棧大小
      uint32_t bvhStackSize = 32;

      WorldgenBufferLayout bufferLayout;
    };

    // ============================================================================
    // 注意: BiomeSectionTask 和 BiomeTaskBuildResult 定義在 FlatTaskStructures.h
    // ============================================================================

    // 前向聲明
    struct FlatTaskBuildResult;

    // ============================================================================
    // BiomeGpuExecutor 類
    // ============================================================================

#ifdef CRUST_USE_VULKAN

    // 前向聲明
    struct ChunkColumnTaskGroup;

    /**
     * @brief Phase 1.5 Biome GPU 執行器
     *
     * 負責計算每個 Section 的 64 個 biome ID
     */
    class BiomeGpuExecutor
    {
    public:
      BiomeGpuExecutor() = default;
      ~BiomeGpuExecutor();

      // 禁止拷貝
      BiomeGpuExecutor(const BiomeGpuExecutor &) = delete;
      BiomeGpuExecutor &operator=(const BiomeGpuExecutor &) = delete;

      /**
       * @brief 初始化執行器
       * @param config 配置
       * @param depthIR Depth IR (可為 nullptr，使用默認公式)
       * @param cache2dResult Cache2D 分析結果 (獲取噪聲偏移)
       * @param biomeSearchTree Biome BVH 搜索樹
       * @return 初始化結果
       */
      GpuResult initialize(
          const BiomeGpuExecutorConfig &config,
          const generator::DensityIR *depthIR,
          const Cache2DAnalysisResult &cache2dResult,
          const generator::BiomeSearchTree &biomeSearchTree);

      /**
       * @brief 關閉並釋放資源
       */
      void shutdown();

      /**
       * @brief 檢查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // Size accessors (for SectionFrameRing to read during frame creation)
      const GpuBuffer& getTaskSSBO() const { return m_taskSSBO; }
      const GpuBuffer& getPrefixSumSSBO() const { return m_prefixSumSSBO; }
      const GpuBuffer& getGlobalConfigUBO() const { return m_globalConfigUBO; }
      const GpuBuffer& getIndirectBuffer() const { return m_indirectBuffer; }
      VkDescriptorSetLayout getSetLayout() const { return m_setLayout; }
      const GpuBuffer& getBiomeBVHSSBO() const { return m_biomeBVHSSBO; }
      const GpuBuffer& getColumnInfoSSBO() const { return m_columnInfoSSBO; }
      VkDescriptorSet getDescriptorSet() const { return m_descriptorSet; }

      /**
       * @brief 執行 Biome 計算 (使用 FlatTaskBuildResult)
       * @param buildResult FlatTaskBuilder 構建的結果
       * @param commandBuffer 命令緩衝區
       * @param regionPool Region Cache2D Pool
       * @return 執行結果
       */
      GpuResult execute(
          const FlatTaskBuildResult &buildResult,
          VkCommandBuffer commandBuffer,
          GpuRegionCache2DPool *regionPool);

      /**
       * @brief 上傳任務數據到 GPU
       * @param buildResult FlatTaskBuilder 構建的結果
       * @return 上傳結果
       */
      GpuResult uploadTasks(const FlatTaskBuildResult &buildResult);

      /**
       * @brief 讀取 Biome 結果
       * @param sectionCount Section 數量
       * @param outBiomes 輸出 biome ID 數組 (每 Section 64 個)
       * @return 讀取結果
       */
      GpuResult readbackResults(
          size_t sectionCount,
          uint32_t *outBiomes);

      /**
       * @brief 獲取 Biome 輸出 SSBO
       */
      const GpuBuffer &getBiomeOutputSSBO() const { return m_biomeOutputSSBO; }

      // Per-frame resource swap (for SectionCommandRecorder during command recording)
      void setPerFrameBuffers(const GpuBuffer& task, const GpuBuffer& prefixSum,
                              const GpuBuffer& columnInfo, const GpuBuffer& globalConfig,
                              const GpuBuffer& biomeOutput, const GpuBuffer& indirect,
                              VkDescriptorSet descriptorSet) {
          m_taskSSBO = task;
          m_prefixSumSSBO = prefixSum;
          m_columnInfoSSBO = columnInfo;
          m_globalConfigUBO = globalConfig;
          m_biomeOutputSSBO = biomeOutput;
          m_indirectBuffer = indirect;
          m_descriptorSet = descriptorSet;
      }

      /**
       * @brief 設置 Region Cache2D Pool 引用
       * @note 此函數會立即更新 descriptor set 的 binding 3
       */
      void setRegionCache2DPool(GpuRegionCache2DPool *pool);

    private:
      // 創建 Shader
      GpuResult createShader(const generator::BiomeSearchTree &biomeSearchTree);

      // 創建 Pipeline
      GpuResult createPipeline();

      // 創建 SSBO 緩衝區
      GpuResult createBuffers();

      // 更新 Descriptor Set
      GpuResult updateDescriptors();

      // 編譯 Depth IR
      bool compileDepthIR(
          const generator::DensityIR *depthIR,
          uint32_t noiseOffset,
          std::string &outCode);

      // 配置
      BiomeGpuExecutorConfig m_config;
      WorldgenBufferLayout m_layout;
      bool m_initialized = false;

      // Depth IR 編譯代碼
      std::string m_compiledDepthCode;
      bool m_hasDepthIR = false;

      // Vulkan 資源
      VkShaderModule m_shaderModule = VK_NULL_HANDLE;
      VkPipeline m_pipeline = VK_NULL_HANDLE;
      VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
      VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSet m_descriptorSet = VK_NULL_HANDLE;

      // SSBO 緩衝區
      GpuBuffer m_taskSSBO;        ///< BiomeSectionTask[]
      GpuBuffer m_prefixSumSSBO;   ///< 前綴和
      GpuBuffer m_columnInfoSSBO;  ///< ColumnInfo[] (與 Phase 2 共用)
      GpuBuffer m_globalConfigUBO; ///< 全局配置
      GpuBuffer m_biomeOutputSSBO; ///< Biome 輸出 (uint[])
      GpuBuffer m_indirectBuffer;  ///< Indirect Dispatch
      GpuBuffer m_biomeBVHSSBO;    ///< Biome BVH 數據

      // Region Pool 引用 (不擁有)
      GpuRegionCache2DPool *m_regionPool = nullptr;

      // Cache2D 分析結果引用 (不擁有，用於 Depth IR 編譯)
      const Cache2DAnalysisResult *m_cache2dAnalysis = nullptr;

      // 噪聲偏移量
      uint32_t m_depthNoiseOffset = 0;
    };

#endif // CRUST_USE_VULKAN

  } // namespace gpu
} // namespace crust

#endif // CRUST_BIOME_GPU_EXECUTOR_H
