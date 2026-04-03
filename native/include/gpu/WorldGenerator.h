/**
 * @file WorldGenerator.h
 * @brief 統一的 GPU 世界生成器
 *
 * 將 VE 預計算、Section 密度計算、方塊生成整合為單一可配置的類。
 * 基於 test_section_gpu_executor.cpp 的 ExecuteWithRealIRs 測試流程。
 *
 * 設計原則:
 * - 所有配置通過 WorldGeneratorConfig 統一管理
 * - 所有 IR 通過 setXxxIR() 方法傳入
 * - 初始化順序由內部管理，對外部透明
 */

#pragma once

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/IRCacheAnalyzer.h"
#include "generator/density_ir.h"
#include <memory>
#include <array>
#include <vector>
#include <functional>

namespace crust
{
  // 前向聲明 (memory/SectionData.h)
  struct SectionHeader;

  namespace gpu
  {

    // ============================================================================
    // 統一配置結構
    // ============================================================================

    /**
     * @struct WorldGeneratorConfig
     * @brief 世界生成器的統一配置
     *
     * 所有參數都應從遊戲 (Java) 端傳入，不應使用硬編碼默認值。
     *
     * 【重要】調用者必須顯式設置所有世界參數，沒有默認值。
     */
    struct WorldGeneratorConfig
    {
      // ========================================================================
      // 世界高度參數 (來自 DimensionType + NoiseGeneratorSettings) - 必須設置
      // ========================================================================

      /// 世界最小 Y (方塊坐標)
      /// Java 來源: DimensionType.minY()
      int32_t minY; // Overworld = -64

      /// 世界最大 Y (方塊坐標)
      /// Java 來源: DimensionType.minY() + DimensionType.height()
      int32_t maxY; // Overworld = 320

      /// 世界高度 (方塊數)
      /// Java 來源: DimensionType.height()
      int32_t height; // Overworld = 384

      /// 海平面高度
      /// Java 來源: NoiseGeneratorSettings.seaLevel()
      int32_t seaLevel; // Overworld = 63

      /// 岩漿層高度 (通常為 minY + 10)
      /// Java 來源: Aquifer.LAVA_AT_N 或計算得出
      int32_t lavaLevel; // Overworld = -54

      // ========================================================================
      // 噪聲尺寸參數 (來自 NoiseSettings) - 必須設置
      // ========================================================================

      /// 水平噪聲大小 (1-4, cellWidth = noiseSizeHorizontal * 4)
      /// Java 來源: noiseSettings().sizeDegrees().horizontal()
      uint32_t noiseSizeHorizontal; // Overworld = 1

      /// 垂直噪聲大小 (1-4, cellHeight = noiseSizeVertical * 4)
      /// Java 來源: noiseSettings().sizeDegrees().vertical()
      uint32_t noiseSizeVertical; // Overworld = 2

      /// 生態群系採樣步長
      uint32_t biomeSampleStep = 4;

      // ========================================================================
      // 種子和 ID 配置
      // ========================================================================

      /// 世界種子
      int64_t worldSeed = 0;

      /// Aquifer positionalRandomFactory 種子
      struct
      {
        uint32_t loX = 0;
        uint32_t loY = 0;
        uint32_t hiX = 0;
        uint32_t hiY = 0;
      } aquiferSeeds;

      /// OreVein positionalRandomFactory 種子
      struct
      {
        uint32_t loX = 0;
        uint32_t loY = 0;
        uint32_t hiX = 0;
        uint32_t hiY = 0;
      } oreVeinSeeds;

      // ========================================================================
      // 功能開關
      // ========================================================================

      /// 是否啟用 Aquifer (水/岩漿生成)
      bool enableAquifer = true;

      /// 是否啟用 OreVein (大型礦脈生成)
      bool enableOreVein = true;

      /// 是否啟用 Biome 輸出
      bool enableBiomeOutput = true;

      /// 是否啟用方塊生成 (Phase 3)
      bool enableBlockGeneration = true;

      // ========================================================================
      // 批處理配置
      // ========================================================================

      /// Region Pool 容量 (每個 slot = 4×4 chunks 的 Cache2D 數據)
      /// 最低要求: maxChunksPerCall * MAX_REGIONS_PER_SECTION (6)
      /// 在 initialize() 中會自動 clamp 到此下限
      uint32_t regionPoolCapacity = 256;

      /// 每次 executeSections() 調用的最大 chunk 數量
      /// 用於計算 regionPoolCapacity 的下限
      uint32_t maxChunksPerCall = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;

      /// VE 批處理大小 (每批處理的 Region 數量)
      uint32_t veBatchSize = 16;

      /// 每批次最大 Chunk (Column) 數量 (以 chunk 為單位計數)
      /// 所有 batch size 統一從 SectionBatchLimits::MAX_COLUMNS_PER_BATCH 派生
      uint32_t chunkBatchSize = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;

      // ========================================================================
      // 派生值計算
      // ========================================================================

      uint32_t cellWidth() const { return noiseSizeHorizontal * 4; }
      uint32_t cellHeight() const { return noiseSizeVertical * 4; }
      int32_t sectionsPerColumn() const { return height / 16; }
      int32_t minSectionY() const { return minY / 16; }
      int32_t maxSectionY() const { return (maxY - 1) / 16; }
    };

    // ============================================================================
    // 方塊 ID 配置 (從 BlockStateRegistry 獲取)
    // ============================================================================

    /**
     * @struct WorldGeneratorBlockIds
     * @brief 方塊狀態 ID 映射
     */
    struct WorldGeneratorBlockIds
    {
      uint16_t air = 0;
      uint16_t stone = 1;
      uint16_t bedrock = 2;
      uint16_t water = 3;
      uint16_t lava = 4;
      uint16_t deepslate = 5;
      uint16_t copperOre = 0;
      uint16_t rawCopperBlock = 0;
      uint16_t granite = 0;
      uint16_t deepslateIronOre = 0;
      uint16_t rawIronBlock = 0;
      uint16_t tuff = 0;
    };

    // ============================================================================
    // IR 類型索引 (與 IRCacheAnalyzer::IRType 對應)
    // ============================================================================

    /**
     * @enum WorldGeneratorIRType
     * @brief 所有需要的 DensityFunction IR 類型
     *
     * 必須與 IRCacheAnalyzer::IRType 保持一致！
     */
    enum class WorldGeneratorIRType : uint32_t
    {
      // VE 階段 2D 噪聲 (0-6)
      Temperature = 0,
      Humidity = 1, // = Vegetation
      Continentalness = 2,
      Erosion = 3,
      Ridges = 4,
      ShiftX = 5,
      ShiftZ = 6,

      // 表面高度 (2D)
      InitialDensity = 7, // = PreliminarySurfaceLevel

      // Aquifer 相關 (8-11)
      LavaNoise = 8,
      Floodedness = 9,
      BarrierNoise = 10,
      FluidSpread = 11,

      // OreVein (12-14)
      VeinToggle = 12,
      VeinRidged = 13,
      VeinGap = 14,

      // 主密度函數 (15)
      FinalDensity = 15,

      // 3D Climate 函數 (16)
      Depth = 16,

      // 總數
      Count = 17
    };

    // VE IR 數量 (0-9, Temperature ~ Floodedness)
    constexpr uint32_t VE_IR_COUNT = 10;

    // ============================================================================
    // WorldGenerator 類
    // ============================================================================

    // 前向聲明
    class ChunkColumn;
    class Section;

    /**
     * @class WorldGenerator
     * @brief 統一的 GPU 世界生成器
     *
     * 使用流程:
     * 1. 創建實例並設置配置: setConfig()
     * 2. 設置方塊 ID: setBlockIds()
     * 3. 設置所有 IR: setIR()
     * 4. 初始化: initialize()
     * 5. 執行 VE 預計算: executeVE()
     * 6. 執行 Section 生成: executeSections()
     */
    class WorldGenerator
    {
    public:
      WorldGenerator();
      ~WorldGenerator();

      // 禁止拷貝
      WorldGenerator(const WorldGenerator &) = delete;
      WorldGenerator &operator=(const WorldGenerator &) = delete;

      // ========================================================================
      // 配置設置 (必須在 initialize() 之前調用)
      // ========================================================================

      /**
       * @brief 設置生成器配置
       * @param config 統一配置
       */
      void setConfig(const WorldGeneratorConfig &config);

      /**
       * @brief 獲取當前配置
       */
      const WorldGeneratorConfig &getConfig() const { return m_config; }

      /**
       * @brief 設置方塊 ID 映射
       * @param blockIds 方塊 ID 配置
       */
      void setBlockIds(const WorldGeneratorBlockIds &blockIds);

      /**
       * @brief 設置單個 IR
       * @param type IR 類型
       * @param ir IR 指針 (所有權由調用者管理)
       * @return 是否成功
       */
      bool setIR(WorldGeneratorIRType type, const generator::DensityIR *ir);

      /**
       * @brief 批量設置 VE IRs (0-9)
       * @param veIRs VE_IR_COUNT 個 IR 指針數組
       */
      void setVEIRs(const generator::DensityIR *veIRs[VE_IR_COUNT]);

      /**
       * @brief 設置 BiomeSearchTree
       * @param tree BiomeSearchTree (移動語義)
       */
      void setBiomeSearchTree(generator::BiomeSearchTree tree);

      // ========================================================================
      // 初始化
      // ========================================================================

      /**
       * @brief 初始化生成器
       *
       * 執行順序:
       * 1. IRCacheAnalyzer 分析所有 IR
       * 2. 初始化 VE Executor
       * 3. 初始化 Region Pool
       * 4. 初始化 Section Executor
       *
       * @return 成功返回 GpuResult::Success
       */
      GpuResult initialize();

      /**
       * @brief 檢查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      /**
       * @brief 關閉並釋放資源
       */
      void shutdown();

      // ========================================================================
      // VE 執行
      // ========================================================================

      /**
       * @struct VERegionRequest
       * @brief VE 計算請求 (Region 級別)
       */
      struct VERegionRequest
      {
        int32_t regionX;
        int32_t regionZ;
        uint32_t slotIndex; // 由 executeVE 填充
      };

      /**
       * @brief 執行 VE 預計算
       *
       * @param regions 需要計算的 Region 列表
       * @return 成功計算的 Region 數量
       */
      size_t executeVE(std::vector<VERegionRequest> &regions);

      /**
       * @brief 等待 VE 執行完成
       */
      void waitVEIdle();

      // ========================================================================
      // Section 執行
      // ========================================================================

      /**
       * @struct SectionRequest
       * @brief Section 生成請求
       */
      struct SectionRequest
      {
        int32_t chunkX;
        int32_t chunkZ;
        int32_t sectionY;
        uint16_t *outputBlocks;      // 4096 方塊輸出 (直寫 SectionData.blocks)
        uint16_t *outputBiomes;      // 64 生態群系 raw ID 輸出 (legacy, 可選)
        SectionHeader *outputHeader; // Biome palette/indices 直寫目標 (可選)
      };

      /**
       * @brief 執行 Section 生成
       *
       * @param requests Section 請求列表
       * @return 成功完成數量
       */
      size_t executeSections(const std::vector<SectionRequest> &requests);

      /**
       * @brief 執行 Section 生成 (三重緩衝流水線版本)
       *
       * 使用 SectionGpuExecutor 的三重緩衝 API，
       * GPU 計算與 CPU 讀回重疊執行，大幅提升吞吐量。
       *
       * @param requests Section 請求列表
       * @return 成功完成數量
       */
      size_t executeSectionsPipelined(const std::vector<SectionRequest> &requests);

      /**
       * @brief 初始化三重緩衝資源 (在首次使用 executeSectionsPipelined 前呼叫)
       * @param frameCount 幀數 (2 或 3)
       * @return 是否成功
       */
      bool initTripleBuffering(uint32_t frameCount = 3);

      /**
       * @brief 等待 Section 執行完成
       */
      void waitSectionIdle();

      // ========================================================================
      // 資源訪問
      // ========================================================================

      /**
       * @brief 獲取 Region Pool
       */
      GpuRegionCache2DPool *getRegionPool() { return m_regionPool.get(); }

      /**
       * @brief 獲取 VE Executor
       */
      VerticalExistenceGpuExecutor *getVEExecutor() { return m_veExecutor.get(); }

      /**
       * @brief 獲取 Section Executor
       */
      SectionGpuExecutor *getSectionExecutor() { return m_sectionExecutor.get(); }

      /**
       * @brief 獲取 Cache Analyzer 結果
       */
      const IRCacheAnalyzer *getCacheAnalyzer() const { return m_cacheAnalyzer.get(); }

    private:
      // ========================================================================
      // 內部初始化方法
      // ========================================================================

      bool initCacheAnalyzer();
      bool initVEExecutor();
      bool initRegionPool();
      bool initSectionExecutor();
      void buildBlockIds();

      // ========================================================================
      // 配置
      // ========================================================================

      WorldGeneratorConfig m_config;
      WorldGeneratorBlockIds m_blockIds;
      bool m_initialized = false;

      // ========================================================================
      // IR 存儲 (指針由外部管理)
      // ========================================================================

      std::array<const generator::DensityIR *, static_cast<size_t>(WorldGeneratorIRType::Count)> m_irs = {};

      // BiomeSearchTree (擁有所有權)
      generator::BiomeSearchTree m_biomeSearchTree;

      // ========================================================================
      // 執行器
      // ========================================================================

      std::unique_ptr<IRCacheAnalyzer> m_cacheAnalyzer;
      std::unique_ptr<VerticalExistenceGpuExecutor> m_veExecutor;
      std::unique_ptr<GpuRegionCache2DPool> m_regionPool;
      std::unique_ptr<SectionGpuExecutor> m_sectionExecutor;
    };

  } // namespace gpu
} // namespace crust
