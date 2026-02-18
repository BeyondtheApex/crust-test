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
      // max(maxChunksPerCall, chunkBatchSize) * MAX_REGIONS_PER_SECTION (每 chunk 最多依賴 6 個 region)
      uint32_t maxChunks = std::max(m_config.maxChunksPerCall, m_config.chunkBatchSize);
      uint32_t minCapacity = maxChunks * MAX_REGIONS_PER_SECTION;
      if (m_config.regionPoolCapacity < minCapacity)
      {
        LOG_WARN(LOG_CAT,
                 "regionPoolCapacity (%u) < worst-case minimum (%u = %u chunks * %u regions). "
                 "Clamping to %u to prevent LRU eviction of in-use regions.",
                 m_config.regionPoolCapacity, minCapacity,
                 maxChunks, MAX_REGIONS_PER_SECTION, minCapacity);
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
      config.maxBatchSize = static_cast<int32_t>(m_config.chunkBatchSize);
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
        for (size_t i = 0; i < regionsToCompute.size(); i += m_config.veBatchSize)
        {
          size_t batchEnd = std::min(i + m_config.veBatchSize, regionsToCompute.size());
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
      // 使用與 SectionGpuExecutor 相同的輸出佈局 (SectionOutputData = 12416B)
      // 佈局: Header(128) + blocks[4096](8192) + block_light(2048) + sky_light(2048)
      constexpr size_t BLOCK_READBACK_OFFSET = 128; // blocks 在 SectionOutputData 中的偏移
      constexpr size_t BLOCK_READBACK_SIZE = 4096 * sizeof(uint16_t);
      constexpr size_t SECTION_STRIDE = 12416; // sizeof(SectionOutputData)
      // chunkBatchSize 是每批次最大 chunk (column) 數量
      const size_t maxChunksPerBatch = m_config.chunkBatchSize;
      std::vector<uint8_t> outputBuffer(SECTION_STRIDE * m_config.chunkBatchSize * 24, 0);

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
      columnBatch.reserve(m_config.chunkBatchSize);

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
        int32_t bitIndex = req.sectionY - (m_config.minY / 16);
        if (bitIndex >= 0 && bitIndex < 24)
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
          param.minWorldY = m_config.minY;
          param.maxWorldY = m_config.maxY;
          param.seaLevel = m_config.seaLevel;
          veParams.push_back(param);
        }

        LOG_DEBUG(LOG_CAT, "executeSectionsPipelined: %zu VE params built for GPU dispatch",
                  veParams.size());
      }

      // Step 3: 流水線構建 + 提交 + 讀回
      constexpr size_t BLOCK_READBACK_OFFSET = 128;
      constexpr size_t BLOCK_READBACK_SIZE = 4096 * sizeof(uint16_t);
      constexpr size_t SECTION_STRIDE = 12416;
      const size_t maxChunksPerBatch = m_config.chunkBatchSize;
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

          for (int s = 0; s < 24; ++s)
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

      size_t totalCompleted = 0;
      std::vector<uint32_t> pendingFrames;     // 已提交待讀回的 frame indices
      std::vector<size_t> pendingBatchIndices; // 對應的 batch index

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
          uint32_t readFrame = pendingFrames.front();
          size_t readBatchIdx = pendingBatchIndices.front();
          pendingFrames.erase(pendingFrames.begin());
          pendingBatchIndices.erase(pendingBatchIndices.begin());

          GpuResult rr = m_sectionExecutor->waitAndReadback(
              readFrame, nullptr, 0);
          if (rr == GpuResult::Success)
          {
            // 直接從 staging buffer 讀取 block 數據 (避免中間 copy)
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
                for (int s = 0; s < 24; s++)
                {
                  if (!(readyMask & (1u << s)))
                    continue;
                  if (it != chunkMap.end())
                  {
                    auto req = it->second.sectionRequests[s];
                    if (req && req->outputBlocks)
                    {
                      const uint16_t *src = gpuBlocks + readbackIdx * 4096;
                      std::memcpy(req->outputBlocks, src, BLOCK_READBACK_SIZE);
                      totalCompleted++;
                    }
                  }
                  readbackIdx++;
                }
              }
              m_sectionExecutor->unmapBlockStagingBuffer(readFrame);
            }

            // Biome readback for this frame
            {
              std::vector<SectionHeader *> biomeTargets;
              for (auto &grp : allBatches[readBatchIdx].columns)
              {
                int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
                auto it = chunkMap.find(gkey);
                uint32_t readyMask = grp.getReadySectionMask();
                for (int s = 0; s < 24; ++s)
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
              for (int s = 0; s < 24; s++)
              {
                if (!(readyMask & (1u << s)))
                  continue;
                if (it != chunkMap.end())
                {
                  auto req = it->second.sectionRequests[s];
                  if (req && req->outputBlocks)
                  {
                    const uint16_t *src = gpuBlocks + readbackIdx * 4096;
                    std::memcpy(req->outputBlocks, src, BLOCK_READBACK_SIZE);
                    totalCompleted++;
                  }
                }
                readbackIdx++;
              }
            }
            m_sectionExecutor->unmapBlockStagingBuffer(readFrame);
          }

          // Biome readback for drain frame
          {
            auto &drainBatch = allBatches[readBatchIdx];
            std::vector<SectionHeader *> biomeTargets;
            for (auto &grp : drainBatch.columns)
            {
              int64_t gkey = chunkKey(grp.chunkX, grp.chunkZ);
              auto it2 = chunkMap.find(gkey);
              uint32_t readyMask = grp.getReadySectionMask();
              for (int s = 0; s < 24; ++s)
              {
                if (readyMask & (1u << s))
                {
                  SectionHeader *hdr = nullptr;
                  if (it2 != chunkMap.end())
                  {
                    auto req = it2->second.sectionRequests[s];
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
        }
      }

      LOG_DEBUG(LOG_CAT, "executeSectionsPipelined: %zu sections completed", totalCompleted);
      return totalCompleted;
    }

  } // namespace gpu
} // namespace crust
