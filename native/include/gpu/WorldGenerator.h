/**
 * @file WorldGenerator.h
 * @brief 統一的 GPU 世界生成器
 *
 * 將 VE 預計算、Section 密度計算、方塊生成整合為單一可配置的類。
 * 基於 test_section_gpu_executor.cpp 的 ExecuteWithRealIRs 測試流程。
 *
 * 設計原則:
 * - GPU 內部配置以 WorldgenPipelineSpec 作為唯一事實來源
 * - 新初始化入口使用 WorldgenInitDesc 一次性提交 spec、IR、block ids 和 biome tree
 */

#pragma once

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/IRCacheAnalyzer.h"
#include "gpu/WorldgenBufferLayout.h"
#include "gpu/WorldgenPipelineSpec.h"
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

    /**
     * @struct WorldgenInitDesc
     * @brief New canonical initialization payload for GPU worldgen.
     *
     * Runtime code should initialize through this descriptor. The legacy
     * setConfig/setIR/setBlockIds flow is kept as an adapter and converted into
     * this descriptor before any GPU resources are created.
     */
    struct WorldgenInitDesc
    {
      WorldgenPipelineSpec spec;
      WorldGeneratorBlockIds blockIds;
      std::array<const generator::DensityIR *, static_cast<size_t>(WorldGeneratorIRType::Count)> irs = {};
      generator::BiomeSearchTree biomeSearchTree;
    };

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
     * Preferred flow:
     * 1. Build a WorldgenPipelineSpec and WorldgenInitDesc.
     * 2. Call initialize(desc).
     * 3. Call executeSectionsPipelined().
     *
     */
    class WorldGenerator
    {
    public:
      WorldGenerator();
      ~WorldGenerator();

      // 禁止拷貝
      WorldGenerator(const WorldGenerator &) = delete;
      WorldGenerator &operator=(const WorldGenerator &) = delete;

      /**
       * @brief 获取 canonical pipeline spec.
       */
      const WorldgenPipelineSpec &getPipelineSpec() const { return m_spec; }

      /**
       * @brief 获取 buffer layout derived from the spec.
       */
      const WorldgenBufferLayout &getBufferLayout() const { return m_layout; }

      // ========================================================================
      // 初始化
      // ========================================================================

      /**
       * @brief Initialize from the canonical worldgen descriptor.
       */
      GpuResult initialize(WorldgenInitDesc desc);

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
      bool initTripleBuffering(uint32_t frameCount = 0);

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

      WorldGeneratorBlockIds m_blockIds;
      WorldgenPipelineSpec m_spec;
      WorldgenBufferLayout m_layout;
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
