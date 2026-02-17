/**
 * @file WorldGenerator.cpp
 * @brief 統一的 GPU 世界生成器實現
 */

#include "gpu/WorldGenerator.h"
#include "gpu/SectionSchedulingHelper.h"
#include "gpu/SectionBatchQueue.h"
#include "memory/SectionData.h"
#include "Logger.h"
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
    // 配置設置
    // ============================================================================

    void WorldGenerator::setConfig(const WorldGeneratorConfig &config)
    {
      if (m_initialized)
      {
        LOG_WARN(LOG_CAT, "Cannot change config after initialization");
        return;
      }
      m_config = config;
      LOG_INFO(LOG_CAT, "Config set: minY=%d, maxY=%d, height=%d, seaLevel=%d",
               config.minY, config.maxY, config.height, config.seaLevel);
    }

    void WorldGenerator::setBlockIds(const WorldGeneratorBlockIds &blockIds)
    {
      m_blockIds = blockIds;
      LOG_INFO(LOG_CAT, "BlockIds set: air=%u, stone=%u, water=%u, lava=%u",
               blockIds.air, blockIds.stone, blockIds.water, blockIds.lava);
    }

    bool WorldGenerator::setIR(WorldGeneratorIRType type, const generator::DensityIR *ir)
    {
      if (m_initialized)
      {
        LOG_WARN(LOG_CAT, "Cannot set IR after initialization");
        return false;
      }
      uint32_t idx = static_cast<uint32_t>(type);
      if (idx >= static_cast<uint32_t>(WorldGeneratorIRType::Count))
      {
        LOG_ERROR(LOG_CAT, "Invalid IR type: %u", idx);
        return false;
      }
      m_irs[idx] = ir;
      LOG_DEBUG(LOG_CAT, "IR[%u] set: %zu nodes", idx, ir ? ir->nodes.size() : 0);
      return true;
    }

    void WorldGenerator::setVEIRs(const generator::DensityIR *veIRs[VE_IR_COUNT])
    {
      for (uint32_t i = 0; i < VE_IR_COUNT; ++i)
      {
        m_irs[i] = veIRs[i];
      }
      LOG_INFO(LOG_CAT, "VE IRs set (count=%u)", VE_IR_COUNT);
    }

    void WorldGenerator::setBiomeSearchTree(generator::BiomeSearchTree tree)
    {
      m_biomeSearchTree = std::move(tree);
      LOG_INFO(LOG_CAT, "BiomeSearchTree set: %zu entries", m_biomeSearchTree.entries.size());
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult WorldGenerator::initialize()
    {
      if (m_initialized)
      {
        LOG_WARN(LOG_CAT, "Already initialized");
        return GpuResult::Success;
      }

      LOG_INFO(LOG_CAT, "Initializing WorldGenerator...");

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
      veConfig.minWorldY = m_config.minY;
      veConfig.maxWorldY = m_config.maxY;
      veConfig.seaLevel = m_config.seaLevel;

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
      // maxChunksPerCall * MAX_REGIONS_PER_SECTION (每 chunk 最多依賴 6 個 region)
      uint32_t minCapacity = m_config.maxChunksPerCall * MAX_REGIONS_PER_SECTION;
      if (m_config.regionPoolCapacity < minCapacity)
      {
        LOG_WARN(LOG_CAT,
                 "regionPoolCapacity (%u) < worst-case minimum (%u = %u chunks * %u regions). "
                 "Clamping to %u to prevent LRU eviction of in-use regions.",
                 m_config.regionPoolCapacity, minCapacity,
                 m_config.maxChunksPerCall, MAX_REGIONS_PER_SECTION, minCapacity);
        m_config.regionPoolCapacity = minCapacity;
      }

      uint32_t customCache2dCount = m_cacheAnalyzer->getCustomCache2DCount();
      m_regionPool = std::make_unique<GpuRegionCache2DPool>();

      if (!m_regionPool->initialize(m_config.regionPoolCapacity, customCache2dCount))
      {
        LOG_ERROR(LOG_CAT, "Region Pool initialization failed");
        return false;
      }

      // 綁定到 VE Executor
      m_veExecutor->setRegionCache2DPool(m_regionPool.get());

      LOG_INFO(LOG_CAT, "Region Pool initialized: capacity=%u, customCache2D=%u",
               m_config.regionPoolCapacity, customCache2dCount);
      return true;
    }

    bool WorldGenerator::initSectionExecutor()
    {
      LOG_INFO(LOG_CAT, "[Step 4] Initializing Section Executor...");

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
      bool hasAquifer = m_irs[static_cast<uint32_t>(WorldGeneratorIRType::BarrierNoise)] != nullptr;
      bool hasOreVein = m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinToggle)] != nullptr;

      if (hasAquifer || hasOreVein)
      {
        const generator::DensityIR *aquiferIRs[4] = {
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::BarrierNoise)],
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::Floodedness)],
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::FluidSpread)],
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::LavaNoise)]};
        const generator::DensityIR *oreVeinIRs[3] = {
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinToggle)],
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinRidged)],
            m_irs[static_cast<uint32_t>(WorldGeneratorIRType::VeinGap)]};
        m_sectionExecutor->setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);
      }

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
      config.minWorldY = m_config.minY;
      config.maxWorldY = m_config.maxY;
      config.worldHeight = m_config.height;
      config.seaLevel = m_config.seaLevel;
      config.maxBatchSize = static_cast<int32_t>(m_config.sectionBatchSize);
      config.densityCellWidth = static_cast<int32_t>(m_config.cellWidth());
      config.densityCellHeight = static_cast<int32_t>(m_config.cellHeight());
      config.noiseSizeHorizontal = m_config.noiseSizeHorizontal;
      config.noiseSizeVertical = m_config.noiseSizeVertical;
      config.useTwoPhaseDispatch = true;
      config.enableBlockGeneration = m_config.enableBlockGeneration;
      config.enableAquifer = m_config.enableAquifer && hasAquifer;
      config.enableOreVein = m_config.enableOreVein && hasOreVein;
      config.enableBiomeOutput = m_config.enableBiomeOutput && !m_biomeSearchTree.entries.empty();
      config.lavaLevel = m_config.lavaLevel;
      config.customCache2dCount = m_cacheAnalyzer->getCustomCache2DCount();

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

      ids.seaLevel = m_config.seaLevel;
      ids.lavaLevel = m_config.lavaLevel;
      ids.minWorldY = m_config.minY;
      ids.worldSeed = m_config.worldSeed;

      ids.factorySeedLoX = m_config.aquiferSeeds.loX;
      ids.factorySeedLoY = m_config.aquiferSeeds.loY;
      ids.factorySeedHiX = m_config.aquiferSeeds.hiX;
      ids.factorySeedHiY = m_config.aquiferSeeds.hiY;

      ids.oreFactorySeedLoX = m_config.oreVeinSeeds.loX;
      ids.oreFactorySeedLoY = m_config.oreVeinSeeds.loY;
      ids.oreFactorySeedHiX = m_config.oreVeinSeeds.hiX;
      ids.oreFactorySeedHiY = m_config.oreVeinSeeds.hiY;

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
      for (size_t i = 0; i < regions.size(); i += m_config.veBatchSize)
      {
        size_t batchEnd = std::min(i + m_config.veBatchSize, regions.size());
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
        std::array<SectionRequest const *, 24> sectionRequests = {};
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
        int32_t bitIndex = req.sectionY - (m_config.minY / 16);
        if (bitIndex >= 0 && bitIndex < 24)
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
      // Step 3: 執行缺失的 VE 計算 (結果存儲在外層 map)
      // ========================================================================
      // 存儲 VE 輸出數據 (在外層定義，供 Step 4 使用)
      std::unordered_map<int64_t, std::array<VerticalExistenceData, VE_CHUNKS_PER_REGION>> veDataMap;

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
        for (size_t i = 0; i < regionsToCompute.size(); i += m_config.veBatchSize)
        {
          size_t batchEnd = std::min(i + m_config.veBatchSize, regionsToCompute.size());
          size_t batchSize = batchEnd - i;

          std::vector<VerticalExistenceRequest> veRequests(batchSize);

          for (size_t j = 0; j < batchSize; ++j)
          {
            RegionPos &rp = regionsToCompute[i + j];
            int64_t rkey = regionKey(rp.x, rp.z);

            // 分配 Region Slot
            uint32_t slot = m_regionPool->allocateSlot(rp);
            if (slot == REGION_INVALID_SLOT)
            {
              LOG_WARN(LOG_CAT, "Failed to allocate slot for region (%d, %d)", rp.x, rp.z);
              continue;
            }

            // 初始化 VE 輸出數據
            auto &veOutputs = veDataMap[rkey];
            for (auto &out : veOutputs)
            {
              out.lightweightResult.clear();
              out.cache2dGrid.clear();
              out.computed = false;
            }

            // 設置 VE 請求
            veRequests[j].regionX = rp.x;
            veRequests[j].regionZ = rp.z;
            veRequests[j].regionSlot = static_cast<int32_t>(slot);
            for (uint32_t k = 0; k < VE_CHUNKS_PER_REGION; ++k)
            {
              veRequests[j].outputs[k] = &veOutputs[k];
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
      // 使用與 SectionGpuExecutor 相同的輸出佈局 (SectionOutputData = 12416B)
      // 佈局: Header(128) + blocks[4096](8192) + block_light(2048) + sky_light(2048)
      constexpr size_t BLOCK_READBACK_OFFSET = 128; // blocks 在 SectionOutputData 中的偏移
      constexpr size_t BLOCK_READBACK_SIZE = 4096 * sizeof(uint16_t);
      constexpr size_t SECTION_STRIDE = 12416; // sizeof(SectionOutputData)
      // sectionBatchSize 是 section 數量上限 (e.g. 64)；每 chunk 有 24 sections
      const size_t maxChunksPerBatch = std::max<size_t>(m_config.sectionBatchSize / 24, 1);
      std::vector<uint8_t> outputBuffer(SECTION_STRIDE * m_config.sectionBatchSize, 0);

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
          for (int s = 0; s < 24; ++s)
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
      columnBatch.reserve(m_config.sectionBatchSize);

      size_t totalSectionsCompleted = 0;
      size_t batchSectionCount = 0; // 累計當前批次的密集 section 索引

      for (auto &[key, col] : chunkMap)
      {
        // 獲取 Region Slot
        RegionPos rp = RegionPos::fromChunk(col.chunkX, col.chunkZ);
        int64_t rkey = regionKey(rp.x, rp.z);
        uint32_t regionSlot = m_regionPool->getSlot(rp);

        if (regionSlot == REGION_INVALID_SLOT)
        {
          LOG_WARN(LOG_CAT, "Region slot not found for chunk (%d, %d)", col.chunkX, col.chunkZ);
          continue;
        }

        // 計算 chunk 在 region 中的本地索引
        int localX = col.chunkX - rp.baseChunkX();
        int localZ = col.chunkZ - rp.baseChunkZ();
        int localIdx = localZ * VE_REGION_SIZE + localX;

        // 構建 ChunkColumnTaskGroup
        ChunkColumnTaskGroup group;
        std::memset(&group, 0, sizeof(group));
        group.chunkX = col.chunkX;
        group.chunkZ = col.chunkZ;
        group.sectionMask = col.sectionMask;
        group.structureMask = 0; // 暫不支持結構

        // 設置 VE 數據 (從 veDataMap 獲取，如果有的話)
        auto veIt = veDataMap.find(rkey);
        if (veIt != veDataMap.end() && localIdx >= 0 && localIdx < VE_CHUNKS_PER_REGION)
        {
          group.veData = veIt->second[localIdx].lightweightResult;
        }
        group.veData.cache2dSlot = static_cast<int32_t>(regionSlot);

        // 設置每個 Section 任務 (outputOffset 使用密集佈局，與 SectionGpuExecutor 一致)
        for (int s = 0; s < 24; ++s)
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
              for (int s = 0; s < 24; ++s)
              {
                if (!(readyMask & (1u << s)))
                  continue;

                if (it != chunkMap.end())
                {
                  const SectionRequest *req = it->second.sectionRequests[s];
                  if (req && req->outputBlocks)
                  {
                    // blocks 在 SectionOutputData 中偏移 128 bytes (Header 之後)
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
            for (int s = 0; s < 24; ++s)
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

  } // namespace gpu
} // namespace crust
