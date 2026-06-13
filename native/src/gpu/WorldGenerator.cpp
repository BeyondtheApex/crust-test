/**
 * @file WorldGenerator.cpp
 * @brief 統一的 GPU 世界生成器實現
 */

#include "gpu/WorldGenerator.h"
#include "gpu/SectionSchedulingHelper.h"
#include "gpu/SectionBatchQueue.h"
#include "memory/SectionData.h"
#include "Logger.h"
#include <algorithm>
#include <atomic>
#include <future>
#include <unordered_map>
#include <unordered_set>

namespace crust
{
  namespace gpu
  {

    static constexpr const char *LOG_CAT = "WorldGenerator";

    // ============================================================================
    // 構造與析構
    // ============================================================================

    WorldGenerator::WorldGenerator()
    {
      m_irs.fill(nullptr);
    }

    WorldGenerator::~WorldGenerator()
    {
      shutdown();
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult WorldGenerator::initialize(WorldgenInitDesc desc)
    {
      if (m_initialized)
      {
        LOG_WARN(LOG_CAT, "Already initialized");
        return GpuResult::Success;
      }

      LOG_INFO(LOG_CAT, "Initializing WorldGenerator...");

      std::string specError;
      if (!desc.spec.validate(&specError))
      {
        LOG_ERROR(LOG_CAT, "Invalid WorldgenPipelineSpec: %s", specError.c_str());
        return GpuResult::ErrorInvalidParameter;
      }

      m_spec = desc.spec;
      m_spec.maxSectionsPerBatch =
          m_spec.maxColumnsPerBatch * static_cast<uint32_t>(m_spec.sectionsPerColumn());
      m_layout = WorldgenBufferLayout::fromSpec(m_spec);
      std::string layoutError;
      if (!m_layout.validate(m_spec, &layoutError))
      {
        LOG_ERROR(LOG_CAT, "Invalid WorldgenBufferLayout: %s", layoutError.c_str());
        return GpuResult::ErrorInvalidParameter;
      }

      m_blockIds = desc.blockIds;
      m_irs = desc.irs;
      m_biomeSearchTree = std::move(desc.biomeSearchTree);

      // Step 1: IRCacheAnalyzer
      if (!initCacheAnalyzer())
      {
        LOG_ERROR(LOG_CAT, "Failed to initialize IRCacheAnalyzer");
        return GpuResult::ErrorInvalidParameter;
      }

      // Step 2: VE Executor
      if (!initVEExecutor())
      {
        LOG_ERROR(LOG_CAT, "Failed to initialize VE Executor");
        return GpuResult::ErrorInvalidParameter;
      }

      // Step 3: Region Pool
      if (!initRegionPool())
      {
        LOG_ERROR(LOG_CAT, "Failed to initialize Region Pool");
        return GpuResult::ErrorInvalidParameter;
      }

      // Step 4: Section Executor
      if (!initSectionExecutor())
      {
        LOG_ERROR(LOG_CAT, "Failed to initialize Section Executor");
        return GpuResult::ErrorInvalidParameter;
      }

      m_initialized = true;
      LOG_INFO(LOG_CAT, "WorldGenerator initialized successfully");
      return GpuResult::Success;
    }

    void WorldGenerator::shutdown()
    {
      if (!m_initialized)
        return;

      LOG_INFO(LOG_CAT, "Shutting down WorldGenerator...");

      m_sectionExecutor.reset();
      m_regionPool.reset();
      m_veExecutor.reset();
      m_cacheAnalyzer.reset();

      m_initialized = false;
      LOG_INFO(LOG_CAT, "WorldGenerator shutdown complete");
    }

    // ============================================================================
    // 內部初始化方法
    // ============================================================================

    bool WorldGenerator::initCacheAnalyzer()
    {
      LOG_INFO(LOG_CAT, "[Step 1] Initializing IRCacheAnalyzer...");

      m_cacheAnalyzer = std::make_unique<IRCacheAnalyzer>();

      // 構建 IRSet
      IRSet irSet{};

      // VE IRs (0-9)
      for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
      {
        if (m_irs[i])
        {
          irSet.set(static_cast<IRType>(i), m_irs[i]);
        }
      }

      // FinalDensity
      auto finalDensityIdx = static_cast<uint32_t>(WorldGeneratorIRType::FinalDensity);
      if (m_irs[finalDensityIdx])
      {
        irSet.set(IRType::FinalDensity, m_irs[finalDensityIdx]);
      }

      // Depth (Climate 3D)
      auto depthIdx = static_cast<uint32_t>(WorldGeneratorIRType::Depth);
      if (m_irs[depthIdx])
      {
        irSet.set(IRType::Depth, m_irs[depthIdx]);
      }

      // Aquifer IRs
      auto barrierIdx = static_cast<uint32_t>(WorldGeneratorIRType::BarrierNoise);
      auto floodednessIdx = static_cast<uint32_t>(WorldGeneratorIRType::Floodedness);
      auto fluidSpreadIdx = static_cast<uint32_t>(WorldGeneratorIRType::FluidSpread);
      auto lavaIdx = static_cast<uint32_t>(WorldGeneratorIRType::LavaNoise);
      if (m_irs[barrierIdx])
        irSet.set(IRType::BarrierNoise, m_irs[barrierIdx]);
      if (m_irs[floodednessIdx])
        irSet.set(IRType::Floodedness, m_irs[floodednessIdx]);
      if (m_irs[fluidSpreadIdx])
        irSet.set(IRType::FluidSpread, m_irs[fluidSpreadIdx]);
      if (m_irs[lavaIdx])
        irSet.set(IRType::LavaNoise, m_irs[lavaIdx]);

      // OreVein IRs
      auto veinToggleIdx = static_cast<uint32_t>(WorldGeneratorIRType::VeinToggle);
      auto veinRidgedIdx = static_cast<uint32_t>(WorldGeneratorIRType::VeinRidged);
      auto veinGapIdx = static_cast<uint32_t>(WorldGeneratorIRType::VeinGap);
      if (m_irs[veinToggleIdx])
        irSet.set(IRType::VeinToggle, m_irs[veinToggleIdx]);
      if (m_irs[veinRidgedIdx])
        irSet.set(IRType::VeinRidged, m_irs[veinRidgedIdx]);
      if (m_irs[veinGapIdx])
        irSet.set(IRType::VeinGap, m_irs[veinGapIdx]);

      // 執行分析
      if (!m_cacheAnalyzer->analyze(irSet))
      {
        LOG_ERROR(LOG_CAT, "IRCacheAnalyzer analysis failed");
        return false;
      }

      LOG_INFO(LOG_CAT, "IRCacheAnalyzer complete: %u custom Cache2D entries",
               m_cacheAnalyzer->getCustomCache2DCount());
      m_spec.customCache2dCount = m_cacheAnalyzer->getCustomCache2DCount();
      return true;
    }

    bool WorldGenerator::initVEExecutor()
    {
      LOG_INFO(LOG_CAT, "[Step 2] Initializing VE Executor...");

      m_veExecutor = std::make_unique<VerticalExistenceGpuExecutor>();

      // 設置緩存分析
      m_veExecutor->setCacheAnalysis(
          &m_cacheAnalyzer->getCache2DResult(),
          m_cacheAnalyzer->getIRSet());

      // 配置
      VerticalExistenceExecutorConfig veConfig;
      veConfig.minWorldY = m_spec.minY;
      veConfig.maxWorldY = m_spec.maxY;
      veConfig.seaLevel = m_spec.seaLevel;
      // VE maxBatchSize 足够覆盖一次 chunk batch 所需的所有 regions
      // 最坏情况: chunkBatchSize 个 chunks 各自在不同 region → chunkBatchSize 个 regions
      veConfig.maxBatchSize = static_cast<int32_t>(m_spec.maxColumnsPerBatch);

      // 構建 VE IR 數組
      const generator::DensityIR *veIRs[VerticalExistenceGpuExecutor::IR_COUNT];
      for (uint32_t i = 0; i < VE_IR_COUNT && i < VerticalExistenceGpuExecutor::IR_COUNT; ++i)
      {
        veIRs[i] = m_irs[i];
      }

      auto result = m_veExecutor->initialize(veIRs, veConfig);
      if (result != GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "VE Executor initialization failed: %d", static_cast<int>(result));
        return false;
      }

      LOG_INFO(LOG_CAT, "VE Executor initialized");
      return true;
    }

    bool WorldGenerator::initRegionPool()
    {
      LOG_INFO(LOG_CAT, "[Step 3] Initializing Region Pool...");

      // 確保 regionPoolCapacity 不小於最壞情況下限:
      // max(maxColumnsPerCall, maxColumnsPerBatch) * MAX_REGIONS_PER_SECTION
      // 每 chunk 最多依賴 6 個 region，pool 必須覆蓋一次外部調用與一次 GPU batch 的最壞情況。
      uint32_t maxChunks = std::max(m_spec.maxColumnsPerCall, m_spec.maxColumnsPerBatch);
      uint32_t minCapacity = maxChunks * MAX_REGIONS_PER_SECTION;
      if (m_spec.regionPoolCapacity < minCapacity)
      {
        LOG_WARN(LOG_CAT,
                 "regionPoolCapacity (%u) < worst-case minimum (%u = %u chunks * %u regions). "
                 "Clamping to %u to prevent LRU eviction of in-use regions.",
                 m_spec.regionPoolCapacity, minCapacity,
                 maxChunks, MAX_REGIONS_PER_SECTION, minCapacity);
        m_spec.regionPoolCapacity = minCapacity;
      }

      uint32_t customCache2dCount = m_spec.customCache2dCount;
      m_regionPool = std::make_unique<GpuRegionCache2DPool>();

      if (!m_regionPool->initialize(m_spec.regionPoolCapacity, customCache2dCount))
      {
        LOG_ERROR(LOG_CAT, "Region Pool initialization failed");
        return false;
      }

      // 綁定到 VE Executor
      m_veExecutor->setRegionCache2DPool(m_regionPool.get());

      LOG_INFO(LOG_CAT, "Region Pool initialized: capacity=%u, customCache2D=%u",
               m_spec.regionPoolCapacity, customCache2dCount);
      return true;
    }

    bool WorldGenerator::initSectionExecutor()
    {
      LOG_INFO(LOG_CAT, "[Step 4] Initializing Section Executor...");

      // 運行時校驗: chunkBatchSize 不能超過編譯時 SSBO 上限
      if (m_spec.maxColumnsPerBatch > SectionBatchLimits::MAX_COLUMNS_PER_BATCH)
      {
        LOG_WARN(LOG_CAT, "chunkBatchSize (%u) > MAX_COLUMNS_PER_BATCH (%u), clamping",
                 m_spec.maxColumnsPerBatch, SectionBatchLimits::MAX_COLUMNS_PER_BATCH);
        m_spec.maxColumnsPerBatch = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
      }
      m_spec.maxSectionsPerBatch =
          m_spec.maxColumnsPerBatch * static_cast<uint32_t>(m_spec.sectionsPerColumn());

      auto finalDensityIdx = static_cast<uint32_t>(WorldGeneratorIRType::FinalDensity);
      const generator::DensityIR *finalDensityIR = m_irs[finalDensityIdx];
      if (!finalDensityIR)
      {
        LOG_ERROR(LOG_CAT, "FinalDensity IR not set");
        return false;
      }

      m_sectionExecutor = std::make_unique<SectionGpuExecutor>();

      // 設置緩存分析器
      m_sectionExecutor->setCacheAnalysis(m_cacheAnalyzer.get());
      m_sectionExecutor->setRegionCache2DPool(m_regionPool.get());
      m_sectionExecutor->setRegionPool(m_regionPool.get());

      // 設置 Aquifer/OreVein IRs
      const generator::DensityIR *aquiferIRs[4] = {
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::BarrierNoise)],
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::Floodedness)],
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::FluidSpread)],
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::LavaNoise)]};
      const generator::DensityIR *oreVeinIRs[3] = {
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinToggle)],
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinRidged)],
          m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinGap)]};
      if (!aquiferIRs[0] || !aquiferIRs[1] || !aquiferIRs[2] || !aquiferIRs[3])
      {
        LOG_ERROR(LOG_CAT, "Aquifer is required by the validated GPU worldgen pipeline, but one or more aquifer IRs are missing");
        return false;
      }
      if (!oreVeinIRs[0] || !oreVeinIRs[1] || !oreVeinIRs[2])
      {
        LOG_ERROR(LOG_CAT, "OreVein is required by the validated GPU worldgen pipeline, but one or more ore vein IRs are missing");
        return false;
      }
      if (m_biomeSearchTree.entries.empty())
      {
        LOG_ERROR(LOG_CAT, "Biome output is required by the validated GPU worldgen pipeline, but BiomeSearchTree is empty");
        return false;
      }

      m_spec.densityOutputChannelCount = 3u;
      m_layout = WorldgenBufferLayout::fromSpec(m_spec);
      std::string layoutError;
      if (!m_layout.validate(m_spec, &layoutError))
      {
        LOG_ERROR(LOG_CAT, "Invalid WorldgenBufferLayout after IR feature detection: %s", layoutError.c_str());
        return false;
      }

      m_sectionExecutor->setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);

      // 設置 Climate IR (depth)
      auto depthIdx = static_cast<uint32_t>(WorldGeneratorIRType::Depth);
      if (m_irs[depthIdx])
      {
        const generator::DensityIR *climateIRs[6] = {
            nullptr,         // temperature - Cache2D
            nullptr,         // humidity - Cache2D
            nullptr,         // continentalness - Cache2D
            nullptr,         // erosion - Cache2D
            m_irs[depthIdx], // depth - 3D IR
            nullptr          // weirdness - Cache2D
        };
        m_sectionExecutor->setClimateIRs(climateIRs);
      }

      // 配置
      SectionGpuExecutorConfig config;
      config.minWorldY = m_spec.minY;
      config.maxWorldY = m_spec.maxY;
      config.worldHeight = m_spec.height;
      config.seaLevel = m_spec.seaLevel;
      config.maxBatchSize = static_cast<int32_t>(m_spec.maxColumnsPerBatch);
      config.densityCellWidth = static_cast<int32_t>(m_spec.cellWidth());
      config.densityCellHeight = static_cast<int32_t>(m_spec.cellHeight());
      config.noiseSizeHorizontal = m_spec.noiseSizeHorizontal;
      config.noiseSizeVertical = m_spec.noiseSizeVertical;
      config.useTwoPhaseDispatch = m_spec.options.useTwoPhaseDispatch;
      config.enableBlockGeneration = true;
      config.enableAquifer = true;
      config.enableOreVein = true;
      config.enableBiomeOutput = true;
      config.lavaLevel = m_spec.lavaLevel;
      config.customCache2dCount = m_spec.customCache2dCount;
      config.bufferLayout = m_layout;

      auto result = m_sectionExecutor->initialize(*finalDensityIR, config);
      if (result != GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "Section Executor initialization failed: %d", static_cast<int>(result));
        return false;
      }

      // 設置 BiomeSearchTree (如果有)
      if (!m_biomeSearchTree.entries.empty())
      {
        m_sectionExecutor->setBiomeSearchTree(std::move(m_biomeSearchTree));
      }

      // 構建並設置 Block IDs
      buildBlockIds();

      // 設置 VE Executor 引用 (供三重緩衝 VE 整合使用)
      m_sectionExecutor->setVEExecutor(m_veExecutor.get());

      LOG_INFO(LOG_CAT, "Section Executor initialized: cellSize=%ux%u, aquifer=%s, oreVein=%s, biome=%s",
               config.densityCellWidth, config.densityCellHeight,
               config.enableAquifer ? "YES" : "NO",
               config.enableOreVein ? "YES" : "NO",
               config.enableBiomeOutput ? "YES" : "NO");
      return true;
    }

    void WorldGenerator::buildBlockIds()
    {
      BlockGenBlockIds ids;
      ids.air = m_blockIds.air;
      ids.stone = m_blockIds.stone;
      ids.bedrock = m_blockIds.bedrock;
      ids.water = m_blockIds.water;
      ids.lava = m_blockIds.lava;
      ids.copperOre = m_blockIds.copperOre;
      ids.rawCopperBlock = m_blockIds.rawCopperBlock;
      ids.granite = m_blockIds.granite;
      ids.deepslateIronOre = m_blockIds.deepslateIronOre;
      ids.rawIronBlock = m_blockIds.rawIronBlock;
      ids.tuff = m_blockIds.tuff;

      ids.seaLevel = m_spec.seaLevel;
      ids.lavaLevel = m_spec.lavaLevel;
      ids.minWorldY = m_spec.minY;
      ids.worldSeed = m_spec.worldSeed;

      ids.factorySeedLoX = m_spec.aquiferSeeds.loX;
      ids.factorySeedLoY = m_spec.aquiferSeeds.loY;
      ids.factorySeedHiX = m_spec.aquiferSeeds.hiX;
      ids.factorySeedHiY = m_spec.aquiferSeeds.hiY;

      ids.oreFactorySeedLoX = m_spec.oreVeinSeeds.loX;
      ids.oreFactorySeedLoY = m_spec.oreVeinSeeds.loY;
      ids.oreFactorySeedHiX = m_spec.oreVeinSeeds.hiX;
      ids.oreFactorySeedHiY = m_spec.oreVeinSeeds.hiY;

      m_sectionExecutor->setBlockIds(ids);
      m_sectionExecutor->enableBlockGeneration();
    }

    // ============================================================================
    // VE 執行
    // ============================================================================

    size_t WorldGenerator::executeVE(std::vector<VERegionRequest> &regions)
    {
      if (!m_initialized || !m_veExecutor || !m_regionPool)
      {
        LOG_ERROR(LOG_CAT, "executeVE: Not initialized");
        return 0;
      }

      if (regions.empty())
        return 0;

      size_t successCount = 0;

      // 批量處理
      for (size_t i = 0; i < regions.size(); i += m_spec.veBatchSize)
      {
        size_t batchEnd = std::min(i + m_spec.veBatchSize, regions.size());
        size_t batchSize = batchEnd - i;

        std::vector<VerticalExistenceRequest> veRequests(batchSize);
        std::vector<std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION>> outputStorage(batchSize);

        for (size_t j = 0; j < batchSize; ++j)
        {
          auto &req = regions[i + j];
          RegionPos rp{req.regionX, req.regionZ};

          // 分配 Region Slot
          uint32_t slot = m_regionPool->allocateSlot(rp);
          if (slot == REGION_INVALID_SLOT)
          {
            LOG_WARN(LOG_CAT, "Failed to allocate slot for region (%d, %d)", rp.x, rp.z);
            continue;
          }
          req.slotIndex = slot;

          // 設置請求
          veRequests[j].regionX = rp.x;
          veRequests[j].regionZ = rp.z;
          veRequests[j].regionSlot = static_cast<int32_t>(slot);
          for (uint32_t k = 0; k < VE_CHUNKS_PER_REGION; ++k)
          {
            veRequests[j].outputs[k] = &outputStorage[j][k];
          }
        }

        // 執行
        GpuResult result = m_veExecutor->execute(veRequests.data(), batchSize);
        if (result == GpuResult::Success)
        {
          successCount += batchSize;
        }
        else
        {
          LOG_WARN(LOG_CAT, "VE batch execution failed");
        }
      }

      return successCount;
    }

    void WorldGenerator::waitVEIdle()
    {
      if (m_veExecutor)
      {
        m_veExecutor->waitIdle();
      }
    }

    // ============================================================================
    // Section 執行
    // ============================================================================

    size_t WorldGenerator::executeSections(const std::vector<SectionRequest> &requests)
    {
      if (!m_initialized || !m_sectionExecutor || !m_veExecutor || !m_regionPool)
      {
        LOG_ERROR(LOG_CAT, "executeSections: Not initialized");
        return 0;
      }

      if (requests.empty())
        return 0;

      // ========================================================================
      // Step 1: 按 Chunk 列分組 SectionRequest
      // ========================================================================
      struct ChunkColumn
      {
        int32_t chunkX;
        int32_t chunkZ;
        uint32_t sectionMask = 0;
        std::array<SectionRequest const *, WorldgenRules::MAX_BACKEND_SECTIONS_PER_COLUMN> sectionRequests = {};
      };

      auto chunkKey = [](int32_t cx, int32_t cz) -> int64_t
      {
        return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
      };

      std::unordered_map<int64_t, ChunkColumn> chunkMap;
      for (const auto &req : requests)
      {
        int64_t key = chunkKey(req.chunkX, req.chunkZ);
        auto &col = chunkMap[key];
        col.chunkX = req.chunkX;
        col.chunkZ = req.chunkZ;

        // sectionY 轉換為 bit index (Y=-64 -> bit 0)
        int32_t bitIndex = req.sectionY - m_spec.minSectionY();
        if (bitIndex >= 0 && bitIndex < m_spec.sectionsPerColumn())
        {
          col.sectionMask |= (1u << bitIndex);
          col.sectionRequests[bitIndex] = &req;
        }
      }

      // ========================================================================
      // Step 2: 計算所需 Region 並檢查缺失
      // ========================================================================
      auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
      {
        return (static_cast<int64_t>(rx) << 32) | static_cast<uint32_t>(rz);
      };

      std::unordered_set<int64_t> missingRegions;
      std::unordered_set<int64_t> allRegions;

      for (const auto &[key, col] : chunkMap)
      {
        SectionRegionDependency dep = SectionSchedulingHelper::computeDependency(
            col.chunkX, col.chunkZ, 0, m_regionPool.get());

        for (uint32_t i = 0; i < dep.regionCount; i++)
        {
          int64_t rkey = regionKey(dep.requiredRegions[i].x, dep.requiredRegions[i].z);
          allRegions.insert(rkey);
          if (dep.regionSlots[i] == REGION_INVALID_SLOT)
          {
            missingRegions.insert(rkey);
          }
        }
      }

      // ========================================================================
      // Step 2.5: Touch 所有已存在的 region，防止 Step 3 分配時 LRU 驅逐
      // ========================================================================
      for (int64_t rkey : allRegions)
      {
        if (missingRegions.count(rkey) == 0)
        {
          RegionPos rp;
          rp.x = static_cast<int32_t>(rkey >> 32);
          rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);
          uint32_t slot = m_regionPool->getSlot(rp);
          if (slot != REGION_INVALID_SLOT)
          {
            m_regionPool->touchSlot(slot);
          }
        }
      }

      // ========================================================================
      // Step 3: 執行缺失的 VE 計算 (GPU 直接寫入 Region Pool SSBO)
      // ========================================================================
      // VE readback 已廢棄: VE shader 直接寫入 Region Pool SSBO,
      // Section shader 從同一 SSBO 讀取。CPU 端不再需要 VE 輸出數據。

      if (!missingRegions.empty())
      {
        LOG_DEBUG(LOG_CAT, "executeSections: %zu missing regions, executing VE...",
                  missingRegions.size());

        std::vector<RegionPos> regionsToCompute;
        regionsToCompute.reserve(missingRegions.size());
        for (int64_t rkey : missingRegions)
        {
          RegionPos rp;
          rp.x = static_cast<int32_t>(rkey >> 32);
          rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);
          regionsToCompute.push_back(rp);
        }

        // 批量執行 VE
        for (size_t i = 0; i < regionsToCompute.size(); i += m_spec.veBatchSize)
        {
          size_t batchEnd = std::min(i + m_spec.veBatchSize, regionsToCompute.size());
          size_t batchSize = batchEnd - i;

          std::vector<VerticalExistenceRequest> veRequests(batchSize);

          for (size_t j = 0; j < batchSize; ++j)
          {
            RegionPos &rp = regionsToCompute[i + j];

            // 分配 Region Slot
            uint32_t slot = m_regionPool->allocateSlot(rp);
            if (slot == REGION_INVALID_SLOT)
            {
              LOG_WARN(LOG_CAT, "Failed to allocate slot for region (%d, %d)", rp.x, rp.z);
              continue;
            }

            // 設置 VE 請求 (outputs 不再需要, GPU 直接寫入 Region Pool)
            veRequests[j].regionX = rp.x;
            veRequests[j].regionZ = rp.z;
            veRequests[j].regionSlot = static_cast<int32_t>(slot);
            for (uint32_t k = 0; k < VE_CHUNKS_PER_REGION; ++k)
            {
              veRequests[j].outputs[k] = nullptr;
            }
          }

          // 執行 VE 批次
          GpuResult result = m_veExecutor->execute(veRequests.data(), batchSize);
          if (result != GpuResult::Success)
          {
            LOG_WARN(LOG_CAT, "VE batch execution failed");
          }
          m_veExecutor->waitIdle();
        }
      }

      // ========================================================================
      // Step 4: 構建 ChunkColumnTaskGroup 並執行 Section
      // ========================================================================
      // 使用與 SectionGpuExecutor 相同的 SectionData 兼容輸出佈局
      // 佈局: Header(128) + blocks[4096](8192) + block_light(2048) + sky_light(2048)
      const size_t BLOCK_READBACK_OFFSET = m_layout.sectionBlockOffset;
      const size_t BLOCK_READBACK_SIZE = m_layout.sectionBlockBytes;
      const size_t SECTION_STRIDE = m_layout.sectionOutputStride;
      // chunkBatchSize 是每批次最大 chunk (column) 數量
      const size_t maxChunksPerBatch = m_layout.maxColumnsPerBatch;
      std::vector<uint8_t> outputBuffer(SECTION_STRIDE * maxChunksPerBatch * m_layout.sectionsPerColumn, 0);

      // Biome readback 輔助: 按 dispatch 順序收集 SectionRequest
      // readbackBiomeResults 返回的順序與 dispatch 順序一致
      auto readbackBiomesForBatch = [&](const std::vector<ChunkColumnTaskGroup> &batch)
      {
        // 計算此批次的 section 總數並收集 outputHeader 列表
        std::vector<SectionHeader *> biomeTargets;
        for (size_t i = 0; i < batch.size(); ++i)
        {
          const auto &grp = batch[i];
          int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
          auto it = chunkMap.find(gkey);
          if (it == chunkMap.end())
            continue;
          uint32_t readyMask = grp.getReadySectionMask();
          for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
          {
            if (readyMask & (1u << s))
            {
              const SectionRequest *req = it->second.sectionRequests[s];
              biomeTargets.push_back(req && req->outputHeader ? req->outputHeader : nullptr);
            }
          }
        }
        if (biomeTargets.empty())
          return;
        size_t sectionCount = biomeTargets.size();

        // 讀回 biome palette 格式
        std::vector<uint16_t> palettes(sectionCount * BIOME_PALETTE_MAX_SIZE);
        std::vector<uint8_t> indices(sectionCount * BIOME_SAMPLE_COUNT);
        std::vector<uint16_t> paletteSizes(sectionCount);

        GpuResult biomeResult = m_sectionExecutor->readbackBiomeResults(
            sectionCount, palettes.data(), indices.data(), paletteSizes.data());

        if (biomeResult != GpuResult::Success)
        {
          LOG_WARN(LOG_CAT, "Biome readback failed: %d", static_cast<int>(biomeResult));
          return;
        }

        // 將 palette/indices 寫入每個 SectionHeader
        for (size_t s = 0; s < sectionCount; ++s)
        {
          SectionHeader *hdr = biomeTargets[s];
          if (!hdr)
            continue;

          std::memcpy(hdr->biome_indices, indices.data() + s * BIOME_SAMPLE_COUNT,
                      BIOME_SAMPLE_COUNT);
          std::memcpy(hdr->biome_palette, palettes.data() + s * BIOME_PALETTE_MAX_SIZE,
                      BIOME_PALETTE_MAX_SIZE * sizeof(uint16_t));
          hdr->biome_palette_size = paletteSizes[s];
          hdr->dominant_biome_id = palettes[s * BIOME_PALETTE_MAX_SIZE]; // 第一個 palette entry
        }
      };

      std::vector<ChunkColumnTaskGroup> columnBatch;
      columnBatch.reserve(m_spec.maxColumnsPerBatch);

      size_t totalSectionsCompleted = 0;
      size_t batchSectionCount = 0; // 累計當前批次的密集 section 索引

      for (auto &[key, col] : chunkMap)
      {
        // 獲取 Region Slot
        RegionPos rp = RegionPos::fromChunk(col.chunkX, col.chunkZ);
        uint32_t regionSlot = m_regionPool->getSlot(rp);

        if (regionSlot == REGION_INVALID_SLOT)
        {
          LOG_WARN(LOG_CAT, "Region slot not found for chunk (%d, %d)", col.chunkX, col.chunkZ);
          continue;
        }

        // 構建 ChunkColumnTaskGroup
        ChunkColumnTaskGroup group;
        std::memset(&group, 0, sizeof(group));
        group.chunkX = col.chunkX;
        group.chunkZ = col.chunkZ;
        group.sectionMask = col.sectionMask;
        group.structureMask = 0; // 暫不支持結構

        // VE readback 已廢棄: surfaceY/flags 由 GPU 在 Region Pool 中計算
        // CPU 端只需設置 cache2dSlot 讓 Section shader 知道從哪個 slot 讀取
        group.veData.cache2dSlot = static_cast<int32_t>(regionSlot);

        // 設置每個 Section 任務 (outputOffset 使用密集佈局，與 SectionGpuExecutor 一致)
        for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
        {
          if (col.sectionMask & (1u << s))
          {
            group.sections[s].taskType = SectionTaskType::NORMAL;
            group.sections[s].outputOffset = static_cast<uint32_t>(
                batchSectionCount * SECTION_STRIDE);
            batchSectionCount++;
          }
        }

        columnBatch.push_back(group);

        // 批次滿了 (每批最多 maxChunksPerBatch 個 chunk)
        if (columnBatch.size() >= maxChunksPerBatch)
        {
          // 執行批次
          GpuResult result = m_sectionExecutor->executeBatch(
              columnBatch.data(), columnBatch.size(), outputBuffer.data(), 0);
          m_sectionExecutor->waitIdle();

          if (result == GpuResult::Success)
          {
            // 複製輸出到用戶緩衝區 (密集佈局，與 SectionGpuExecutor 寫入順序一致)
            size_t readbackIdx = 0;
            for (size_t i = 0; i < columnBatch.size(); ++i)
            {
              const auto &grp = columnBatch[i];
              int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
              auto it = chunkMap.find(gkey);

              uint32_t readyMask = grp.getReadySectionMask();
              for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
              {
                if (!(readyMask & (1u << s)))
                  continue;

                if (it != chunkMap.end())
                {
                  const SectionRequest *req = it->second.sectionRequests[s];
                  if (req && req->outputBlocks)
                  {
                    // blocks 在 SectionData 兼容輸出中位於 layout 指定偏移
                    size_t offset = readbackIdx * SECTION_STRIDE + BLOCK_READBACK_OFFSET;
                    std::memcpy(req->outputBlocks, outputBuffer.data() + offset, BLOCK_READBACK_SIZE);
                    totalSectionsCompleted++;
                  }
                  // 注意: biome 數據由 SectionGpuExecutor 單獨讀回 (readbackBiomeResults)
                  // 此處不從 outputBuffer 複製 biome (outputBuffer 中無 biome 數據)
                }
                readbackIdx++;
              }
            }

            // Biome readback: 將 GPU 計算的 biome palette/indices 寫入 SectionHeader
            readbackBiomesForBatch(columnBatch);
          }
          else
          {
            LOG_WARN(LOG_CAT, "Section batch execution failed");
          }

          columnBatch.clear();
          batchSectionCount = 0;
        }
      }

      // 處理剩餘批次
      if (!columnBatch.empty())
      {
        GpuResult result = m_sectionExecutor->executeBatch(
            columnBatch.data(), columnBatch.size(), outputBuffer.data(), 0);
        m_sectionExecutor->waitIdle();

        if (result == GpuResult::Success)
        {
          size_t readbackIdx = 0;
          for (size_t i = 0; i < columnBatch.size(); ++i)
          {
            const auto &grp = columnBatch[i];
            int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
            auto it = chunkMap.find(gkey);

            uint32_t readyMask = grp.getReadySectionMask();
            for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
            {
              if (!(readyMask & (1u << s)))
                continue;

              if (it != chunkMap.end())
              {
                const SectionRequest *req = it->second.sectionRequests[s];
                if (req && req->outputBlocks)
                {
                  size_t offset = readbackIdx * SECTION_STRIDE + BLOCK_READBACK_OFFSET;
                  std::memcpy(req->outputBlocks, outputBuffer.data() + offset, BLOCK_READBACK_SIZE);
                  totalSectionsCompleted++;
                }
              }
              readbackIdx++;
            }
          }

          // Biome readback: 將 GPU 計算的 biome palette/indices 寫入 SectionHeader
          readbackBiomesForBatch(columnBatch);
        }
      }

      LOG_DEBUG(LOG_CAT, "executeSections: %zu sections completed", totalSectionsCompleted);
      return totalSectionsCompleted;
    }

    void WorldGenerator::waitSectionIdle()
    {
      if (m_sectionExecutor)
      {
        m_sectionExecutor->waitIdle();
      }
    }

    // ============================================================================
    // 三重緩衝初始化
    // ============================================================================

    bool WorldGenerator::initTripleBuffering(uint32_t frameCount)
    {
      if (!m_initialized || !m_sectionExecutor)
      {
        LOG_ERROR(LOG_CAT, "initTripleBuffering: Not initialized");
        return false;
      }
      if (frameCount == 0)
      {
        frameCount = m_spec.frameCount;
      }
      GpuResult r = m_sectionExecutor->createFrameContexts(frameCount);
      if (r != GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "initTripleBuffering: createFrameContexts failed: %d", (int)r);
        return false;
      }
      LOG_INFO(LOG_CAT, "Triple buffering initialized with %u frames", frameCount);
      return true;
    }

    // ============================================================================
    // 流水線 Section 執行 (三重緩衝)
    // ============================================================================

    size_t WorldGenerator::executeSectionsPipelined(const std::vector<SectionRequest> &requests)
    {
      if (!m_initialized || !m_sectionExecutor || !m_veExecutor || !m_regionPool)
      {
        LOG_ERROR(LOG_CAT, "executeSectionsPipelined: Not initialized");
        return 0;
      }
      if (requests.empty())
        return 0;

      // Step 1: 按 Chunk 列分組 (與 executeSections 相同)
      struct ChunkColumn
      {
        int32_t chunkX, chunkZ;
        uint32_t sectionMask = 0;
        std::array<SectionRequest const *, WorldgenRules::MAX_BACKEND_SECTIONS_PER_COLUMN> sectionRequests = {};
      };

      auto chunkKey = [](int32_t cx, int32_t cz) -> int64_t
      {
        return (static_cast<int64_t>(cx) << 32) | static_cast<uint32_t>(cz);
      };

      std::unordered_map<int64_t, ChunkColumn> chunkMap;
      for (const auto &req : requests)
      {
        int64_t key = chunkKey(req.chunkX, req.chunkZ);
        auto &col = chunkMap[key];
        col.chunkX = req.chunkX;
        col.chunkZ = req.chunkZ;
        int32_t bitIndex = req.sectionY - m_spec.minSectionY();
        if (bitIndex >= 0 && bitIndex < m_spec.sectionsPerColumn())
        {
          col.sectionMask |= (1u << bitIndex);
          col.sectionRequests[bitIndex] = &req;
        }
      }

      // Step 2: VE 預計算 Region (與 executeSections 相同邏輯)
      auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
      {
        return (static_cast<int64_t>(rx) << 32) | static_cast<uint32_t>(rz);
      };

      std::unordered_set<int64_t> missingRegions, allRegions;
      for (const auto &[key, col] : chunkMap)
      {
        SectionRegionDependency dep = SectionSchedulingHelper::computeDependency(
            col.chunkX, col.chunkZ, 0, m_regionPool.get());
        for (uint32_t i = 0; i < dep.regionCount; i++)
        {
          int64_t rkey = regionKey(dep.requiredRegions[i].x, dep.requiredRegions[i].z);
          allRegions.insert(rkey);
          if (dep.regionSlots[i] == REGION_INVALID_SLOT)
            missingRegions.insert(rkey);
        }
      }

      // Touch existing regions
      for (int64_t rkey : allRegions)
      {
        if (missingRegions.count(rkey) == 0)
        {
          RegionPos rp;
          rp.x = static_cast<int32_t>(rkey >> 32);
          rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);
          uint32_t slot = m_regionPool->getSlot(rp);
          if (slot != REGION_INVALID_SLOT)
            m_regionPool->touchSlot(slot);
        }
      }

      // ========================================================================
      // Step 3: 預分配缺失 Region Slot + 構建 VE 參數 (CPU 端, 不執行 GPU)
      // ========================================================================
      // VE readback 已廢棄: VE shader 直接寫入 Region Pool SSBO,
      // Section shader 從同一 SSBO 讀取。CPU 端不再需要 VE 輸出數據。
      std::unordered_map<int64_t, uint32_t> missingRegionSlots; // rkey → allocated slot
      std::vector<VerticalScanParamsUBO> veParams;
      veParams.reserve(missingRegions.size());

      if (!missingRegions.empty())
      {
        LOG_DEBUG(LOG_CAT, "executeSectionsPipelined: %zu missing regions, pre-allocating slots...",
                  missingRegions.size());

        for (int64_t rkey : missingRegions)
        {
          RegionPos rp;
          rp.x = static_cast<int32_t>(rkey >> 32);
          rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);

          uint32_t slot = m_regionPool->allocateSlot(rp);
          if (slot == REGION_INVALID_SLOT)
          {
            LOG_WARN(LOG_CAT, "Failed to allocate slot for region (%d, %d)", rp.x, rp.z);
            continue;
          }
          missingRegionSlots[rkey] = slot;

          VerticalScanParamsUBO param = {};
          param.regionX = rp.x;
          param.regionZ = rp.z;
          param.regionSlot = static_cast<int32_t>(slot);
          param.minWorldY = m_spec.minY;
          param.maxWorldY = m_spec.maxY;
          param.seaLevel = m_spec.seaLevel;
          veParams.push_back(param);
        }

        LOG_DEBUG(LOG_CAT, "executeSectionsPipelined: %zu VE params built for GPU dispatch",
                  veParams.size());
      }

      // Step 3: 流水線構建 + 提交 + 讀回
      const size_t blockReadbackSize = m_layout.sectionBlockBytes;
      const size_t SECTION_STRIDE = m_layout.sectionOutputStride;
      const size_t maxChunksPerBatch = m_layout.maxColumnsPerBatch;
      const uint32_t frameCount = m_sectionExecutor->getFrameCount();

      // 構建所有批次
      struct BatchInfo
      {
        std::vector<ChunkColumnTaskGroup> columns;
        size_t sectionCount = 0;
      };
      std::vector<BatchInfo> allBatches;

      {
        BatchInfo currentBatch;
        size_t batchSectionCount = 0;

        for (auto &[key, col] : chunkMap)
        {
          RegionPos rp = RegionPos::fromChunk(col.chunkX, col.chunkZ);

          // 優先從 missingRegionSlots 查找新分配的 slot，fallback 到已有的 slot
          int64_t rkey = regionKey(rp.x, rp.z);
          uint32_t regionSlot;
          auto missingIt = missingRegionSlots.find(rkey);
          if (missingIt != missingRegionSlots.end())
            regionSlot = missingIt->second;
          else
            regionSlot = m_regionPool->getSlot(rp);
          if (regionSlot == REGION_INVALID_SLOT)
            continue;

          ChunkColumnTaskGroup group;
          std::memset(&group, 0, sizeof(group));
          group.chunkX = col.chunkX;
          group.chunkZ = col.chunkZ;
          group.sectionMask = col.sectionMask;

          // VE readback 已廢棄: surfaceY/flags 由 GPU 在 Region Pool 中計算
          // CPU 端只需設置 cache2dSlot 讓 Section shader 知道從哪個 slot 讀取
          group.veData.cache2dSlot = static_cast<int32_t>(regionSlot);

          for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
          {
            if (col.sectionMask & (1u << s))
            {
              group.sections[s].taskType = SectionTaskType::NORMAL;
              group.sections[s].outputOffset = (uint32_t)(batchSectionCount * SECTION_STRIDE);
              batchSectionCount++;
            }
          }

          currentBatch.columns.push_back(group);

          if (currentBatch.columns.size() >= maxChunksPerBatch)
          {
            currentBatch.sectionCount = batchSectionCount;
            allBatches.push_back(std::move(currentBatch));
            currentBatch = {};
            batchSectionCount = 0;
          }
        }
        if (!currentBatch.columns.empty())
        {
          currentBatch.sectionCount = batchSectionCount;
          allBatches.push_back(std::move(currentBatch));
        }
      }

      // 流水線執行: Submit → Readback 交錯
      // VE dispatch 分配策略: 按 veMaxBatch 分段,先到先得
      const int32_t veMaxBatch = m_veExecutor->getMaxBatchSize();
      size_t veParamsOffset = 0;    // 已分配的 VE 參數偏移
      bool anyVEDispatched = false; // 是否有任何幀已 dispatch VE

      std::atomic<size_t> totalCompleted{0};
      std::vector<uint32_t> pendingFrames;     // 已提交待讀回的 frame indices
      std::vector<size_t> pendingBatchIndices; // 對應的 batch index

      // Async readback: 每個 frame 一個 future, 用於異步 memcpy
      std::vector<std::future<void>> readbackFutures(frameCount);

      // Helper: 等待所有未完成的異步 readback
      auto waitAllReadbacks = [&readbackFutures]()
      {
        for (auto &f : readbackFutures)
        {
          if (f.valid())
            f.get();
        }
      };

      // Helper lambda: 執行 block + biome 的 memcpy 工作 (可在工作線程執行)
      auto doReadbackMemcpy = [this, &allBatches, &chunkMap, &chunkKey, &totalCompleted, blockReadbackSize](
                                  uint32_t readFrame, size_t readBatchIdx)
      {
        // Block data memcpy
        const uint16_t *gpuBlocks = m_sectionExecutor->mapBlockStagingBuffer(readFrame);
        if (gpuBlocks)
        {
          auto &rb = allBatches[readBatchIdx];
          size_t readbackIdx = 0;
          for (auto &grp : rb.columns)
          {
            int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
            auto it = chunkMap.find(gkey);
            uint32_t readyMask = grp.getReadySectionMask();
            for (int s = 0; s < m_spec.sectionsPerColumn(); s++)
            {
              if (!(readyMask & (1u << s)))
                continue;
              if (it != chunkMap.end())
              {
                auto req = it->second.sectionRequests[s];
                if (req && req->outputBlocks)
                {
                  const uint16_t *src = gpuBlocks + readbackIdx * m_layout.blocksPerSection;
                  std::memcpy(req->outputBlocks, src, blockReadbackSize);
                  totalCompleted.fetch_add(1, std::memory_order_relaxed);
                }
              }
              readbackIdx++;
            }
          }
          m_sectionExecutor->unmapBlockStagingBuffer(readFrame);
        }

        // Biome data memcpy
        {
          std::vector<SectionHeader *> biomeTargets;
          for (auto &grp : allBatches[readBatchIdx].columns)
          {
            int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
            auto it = chunkMap.find(gkey);
            uint32_t readyMask = grp.getReadySectionMask();
            for (int s = 0; s < m_spec.sectionsPerColumn(); ++s)
            {
              if (readyMask & (1u << s))
              {
                SectionHeader *hdr = nullptr;
                if (it != chunkMap.end())
                {
                  auto req = it->second.sectionRequests[s];
                  if (req && req->outputHeader)
                    hdr = req->outputHeader;
                }
                biomeTargets.push_back(hdr);
              }
            }
          }
          if (!biomeTargets.empty())
          {
            size_t sc = biomeTargets.size();
            std::vector<uint16_t> palettes(sc * BIOME_PALETTE_MAX_SIZE);
            std::vector<uint8_t> indices(sc * BIOME_SAMPLE_COUNT);
            std::vector<uint16_t> paletteSizes(sc);
            GpuResult br = m_sectionExecutor->readbackBiomeResultsForFrame(
                readFrame, sc, palettes.data(), indices.data(), paletteSizes.data());
            if (br == GpuResult::Success)
            {
              for (size_t s = 0; s < sc; ++s)
              {
                SectionHeader *hdr = biomeTargets[s];
                if (!hdr)
                  continue;
                std::memcpy(hdr->biome_indices, indices.data() + s * BIOME_SAMPLE_COUNT,
                            BIOME_SAMPLE_COUNT);
                std::memcpy(hdr->biome_palette, palettes.data() + s * BIOME_PALETTE_MAX_SIZE,
                            BIOME_PALETTE_MAX_SIZE * sizeof(uint16_t));
                hdr->biome_palette_size = paletteSizes[s];
                hdr->dominant_biome_id = palettes[s * BIOME_PALETTE_MAX_SIZE];
              }
            }
          }
        }
      };

      for (size_t bi = 0; bi < allBatches.size(); bi++)
      {
        auto &batch = allBatches[bi];

        // 構建 VEBatchData: 將 VE params 分段分配給各幀
        VEBatchData veData;
        if (veParamsOffset < veParams.size())
        {
          size_t remaining = veParams.size() - veParamsOffset;
          size_t count = std::min(remaining, static_cast<size_t>(veMaxBatch));
          veData.params = veParams.data() + veParamsOffset;
          veData.regionCount = count;
          // 如果先前幀已 dispatch VE,本幀需要跨幀同步 (讀取先前幀寫入的 region)
          veData.needsCrossFrameVESync = anyVEDispatched;
          veParamsOffset += count;
          anyVEDispatched = true;
        }
        else
        {
          // 所有 VE 已在先前幀 dispatch 完畢
          veData.params = nullptr;
          veData.regionCount = 0;
          veData.needsCrossFrameVESync = anyVEDispatched;
        }

        // 提交 (含 VE 數據)
        uint32_t frameIdx = m_sectionExecutor->submitBatchAsync(
            batch.columns.data(), batch.columns.size(), &veData);

        if (frameIdx != UINT32_MAX)
        {
          pendingFrames.push_back(frameIdx);
          pendingBatchIndices.push_back(bi);
        }

        // 如果在途幀數達到上限,讀回最舊的一幀
        if (pendingFrames.size() >= frameCount)
        {
          // 確保之前的異步 readback 完成 (避免 staging buffer 衝突)
          waitAllReadbacks();

          uint32_t readFrame = pendingFrames.front();
          size_t readBatchIdx = pendingBatchIndices.front();
          pendingFrames.erase(pendingFrames.begin());
          pendingBatchIndices.erase(pendingBatchIndices.begin());

          // GPU 等待同步執行 (確保 staging buffer 數據就緒)
          GpuResult rr = m_sectionExecutor->waitAndReadback(
              readFrame, nullptr, 0);
          if (rr == GpuResult::Success)
          {
            // 異步 memcpy: 與下一幀的 GPU 提交重疊
            readbackFutures[readFrame] = std::async(std::launch::async,
                                                    doReadbackMemcpy, readFrame, readBatchIdx);
          }
        }
      } // end for (bi)

      // Drain: 讀回剩餘在途幀
      while (!pendingFrames.empty())
      {
        uint32_t readFrame = pendingFrames.front();
        size_t readBatchIdx = pendingBatchIndices.front();
        pendingFrames.erase(pendingFrames.begin());
        pendingBatchIndices.erase(pendingBatchIndices.begin());

        GpuResult rr = m_sectionExecutor->waitAndReadback(
            readFrame, nullptr, 0);
        if (rr == GpuResult::Success)
        {
          // Drain 階段也使用異步 memcpy (重用 doReadbackMemcpy lambda)
          readbackFutures[readFrame] = std::async(std::launch::async,
                                                  doReadbackMemcpy, readFrame, readBatchIdx);
        }
      }

      // 等待所有異步 readback 完成
      waitAllReadbacks();

      LOG_DEBUG(LOG_CAT, "executeSectionsPipelined: %zu sections completed",
                totalCompleted.load(std::memory_order_relaxed));
      return totalCompleted.load(std::memory_order_relaxed);
    }

  } // namespace gpu
} // namespace crust
