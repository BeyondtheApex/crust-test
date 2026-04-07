/**
 * WorldContext.cpp - Per-World 资源上下文实现
 */

#include "world/WorldContext.h"
// crust_api.h 已通过 WorldContext.h include
#include "memory/SectionPool.h"
#include "memory/SectionDataPool.h"
#include "memory/ChunkColumnPool.h"
#include "memory/SharedMemoryArena.h"
#include "memory/UnifiedComplexDataStore.h"
#include "memory/ContainerStorage.h"
#include "memory/SectionTickData.h"
#include "memory/GlobalPools.h"
#include "sync/DirtyTracker.h"
#include "world/RegionTable.h"
#include "world/ChunkColumn.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/WorldGenerator.h"
#include "gpu/VulkanCore.h"
#include "gpu/VerticalExistenceMap.h"
#include "generator/density_ir.h"
#include "Logger.h"

#include <unordered_map>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

static const char *const LOG_CAT = "WorldContext";

namespace crust
{

  // ============================================================================
  // 构造与析构
  // ============================================================================

  WorldContext::WorldContext(int worldId, const std::string &worldName,
                             const WorldMemoryConfig &config)
      : worldId_(worldId), worldName_(worldName), config_(config), initialized_(false)
  {
    LOG_INFO(LOG_CAT, "Creating WorldContext for world %d (%s)",
             worldId, worldName.c_str());
  }

  WorldContext::~WorldContext()
  {
    shutdown();
  }

  // ============================================================================
  // 初始化
  // ============================================================================

  bool WorldContext::initialize()
  {
    if (initialized_)
    {
      LOG_WARN(LOG_CAT, "WorldContext %d already initialized", worldId_);
      return true;
    }

    LOG_INFO(LOG_CAT, "Initializing WorldContext %d (%s)...",
             worldId_, worldName_.c_str());

    // 1. 创建共享内存 Arena
    if (config_.enableSharedMemory)
    {
      sharedMemoryName_ = makeSharedMemoryName(); // 缓存名称
      sharedMemory_ = std::make_unique<memory::SharedMemoryArena>();
      if (!sharedMemory_->create(sharedMemoryName_.c_str(), config_.arenaSegmentSize))
      {
        LOG_ERROR(LOG_CAT, "Failed to create SharedMemoryArena for world %d", worldId_);
        return false;
      }
      LOG_INFO(LOG_CAT, "SharedMemoryArena created: %s", sharedMemoryName_.c_str());
    }

    // 2. 创建 Section 对象池
    sectionPool_ = std::make_unique<SectionPool>(
        sharedMemory_.get(),
        config_.sectionArenaSize);
    LOG_INFO(LOG_CAT, "SectionPool created for world %d", worldId_);

    // 3. 创建 SectionData 数据池
    sectionDataPool_ = std::make_unique<SectionDataPool>(
        sharedMemory_.get(),
        config_.sectionDataArenaSize);
    LOG_INFO(LOG_CAT, "SectionDataPool created for world %d", worldId_);

    // 4. 创建 ChunkColumn 对象池
    columnPool_ = std::make_unique<ChunkColumnPool>(
        sharedMemory_.get(),
        config_.columnArenaSize);
    LOG_INFO(LOG_CAT, "ChunkColumnPool created for world %d", worldId_);

    // 5. 创建脏状态追踪器
    dirtyTracker_ = std::make_unique<DirtyTracker>();
    if (sharedMemory_)
    {
      void *dirtyMemory = sharedMemory_->allocate(DirtyTracker::getRequiredSize(), 64);
      if (dirtyMemory)
      {
        dirtyTracker_->initialize(dirtyMemory);
      }
    }
    LOG_INFO(LOG_CAT, "DirtyTracker created for world %d", worldId_);

    // 6. 创建 Region 页表
    regionTable_ = std::make_unique<world::RegionTable>();
    if (sharedMemory_)
    {
      void *tableMemory = sharedMemory_->allocate(
          world::RegionTable::getRequiredSize(), 64);
      if (tableMemory)
      {
        regionTable_->initialize(tableMemory);

        // 更新 MasterHeader 中的 RegionTable 偏移量，供 GUI 访问
        auto *masterHeader = sharedMemory_->getMasterHeader();
        if (masterHeader)
        {
          // 计算偏移量
          uintptr_t baseAddr = reinterpret_cast<uintptr_t>(sharedMemory_->getBaseAddress());
          uintptr_t tableAddr = reinterpret_cast<uintptr_t>(tableMemory);
          masterHeader->regionTableOffset = static_cast<uint64_t>(tableAddr - baseAddr);
          masterHeader->regionTableSize = static_cast<uint64_t>(world::RegionTable::getRequiredSize());
        }
      }
    }
    LOG_INFO(LOG_CAT, "RegionTable created for world %d", worldId_);

    // 7. 创建统一复杂数据存储 (Per-World)
    complexDataStore_ = std::make_unique<UnifiedComplexDataStore>();
    LOG_INFO(LOG_CAT, "UnifiedComplexDataStore created for world %d", worldId_);

    // 8. 创建容器页池 (Per-World)
    containerPagePool_ = std::make_unique<ContainerPagePool>();
    LOG_INFO(LOG_CAT, "ContainerPagePool created for world %d", worldId_);

    // 9. 创建 Blob 存储 (Per-World)
    blobStore_ = std::make_unique<BlobStore>();
    LOG_INFO(LOG_CAT, "BlobStore created for world %d", worldId_);

    // 10. 创建 Tick 数据池 (Per-World)
    tickDataPool_ = std::make_unique<SectionTickDataPool>();
    LOG_INFO(LOG_CAT, "SectionTickDataPool created for world %d", worldId_);

    // 11. 创建实体注册表 (Per-World)
    entityRegistry_ = std::make_unique<EntityRegistry>();
    LOG_INFO(LOG_CAT, "EntityRegistry created for world %d", worldId_);

    // 12. 创建方块实体注册表 (Per-World)
    blockEntityRegistry_ = std::make_unique<BlockEntityRegistry>();
    LOG_INFO(LOG_CAT, "BlockEntityRegistry created for world %d", worldId_);

    // 13. 向进程注册表注册世界
    {
      std::string shmName = makeSharedMemoryName();
      GlobalPools::getInstance().registerWorld(worldId_, worldName_.c_str(), shmName.c_str());
      LOG_INFO(LOG_CAT, "World %d registered to ProcessRegistry (shm: %s)",
               worldId_, shmName.c_str());
    }

    initialized_ = true;
    LOG_INFO(LOG_CAT, "WorldContext %d initialized successfully", worldId_);
    return true;
  }

  void WorldContext::shutdown()
  {
    if (!initialized_)
      return;

    LOG_INFO(LOG_CAT, "Shutting down WorldContext %d...", worldId_);

    // 从进程注册表注销世界
    GlobalPools::getInstance().unregisterWorld(worldId_);
    LOG_INFO(LOG_CAT, "World %d unregistered from ProcessRegistry", worldId_);

    // 按照依赖顺序逆序销毁
    blockEntityRegistry_.reset();
    entityRegistry_.reset();
    tickDataPool_.reset();
    blobStore_.reset();
    containerPagePool_.reset();
    complexDataStore_.reset();
    regionTable_.reset();
    dirtyTracker_.reset();
    columnPool_.reset();
    sectionDataPool_.reset();
    sectionPool_.reset();
    sharedMemory_.reset();

    initialized_ = false;
    LOG_INFO(LOG_CAT, "WorldContext %d shutdown complete", worldId_);
  }

  // ============================================================================
  // 资源访问
  // ============================================================================

  SectionPool &WorldContext::getSectionPool()
  {
    return *sectionPool_;
  }

  const SectionPool &WorldContext::getSectionPool() const
  {
    return *sectionPool_;
  }

  SectionDataPool &WorldContext::getSectionDataPool()
  {
    return *sectionDataPool_;
  }

  const SectionDataPool &WorldContext::getSectionDataPool() const
  {
    return *sectionDataPool_;
  }

  ChunkColumnPool &WorldContext::getChunkColumnPool()
  {
    return *columnPool_;
  }

  const ChunkColumnPool &WorldContext::getChunkColumnPool() const
  {
    return *columnPool_;
  }

  memory::SharedMemoryArena &WorldContext::getSharedMemory()
  {
    return *sharedMemory_;
  }

  const memory::SharedMemoryArena &WorldContext::getSharedMemory() const
  {
    return *sharedMemory_;
  }

  DirtyTracker &WorldContext::getDirtyTracker()
  {
    return *dirtyTracker_;
  }

  const DirtyTracker &WorldContext::getDirtyTracker() const
  {
    return *dirtyTracker_;
  }

  world::RegionTable &WorldContext::getRegionTable()
  {
    return *regionTable_;
  }

  const world::RegionTable &WorldContext::getRegionTable() const
  {
    return *regionTable_;
  }

  UnifiedComplexDataStore &WorldContext::getComplexDataStore()
  {
    return *complexDataStore_;
  }

  const UnifiedComplexDataStore &WorldContext::getComplexDataStore() const
  {
    return *complexDataStore_;
  }

  ContainerPagePool &WorldContext::getContainerPagePool()
  {
    return *containerPagePool_;
  }

  const ContainerPagePool &WorldContext::getContainerPagePool() const
  {
    return *containerPagePool_;
  }

  BlobStore &WorldContext::getBlobStore()
  {
    return *blobStore_;
  }

  const BlobStore &WorldContext::getBlobStore() const
  {
    return *blobStore_;
  }

  SectionTickDataPool &WorldContext::getTickDataPool()
  {
    return *tickDataPool_;
  }

  const SectionTickDataPool &WorldContext::getTickDataPool() const
  {
    return *tickDataPool_;
  }

  EntityRegistry &WorldContext::getEntityRegistry()
  {
    return *entityRegistry_;
  }

  const EntityRegistry &WorldContext::getEntityRegistry() const
  {
    return *entityRegistry_;
  }

  BlockEntityRegistry &WorldContext::getBlockEntityRegistry()
  {
    return *blockEntityRegistry_;
  }

  const BlockEntityRegistry &WorldContext::getBlockEntityRegistry() const
  {
    return *blockEntityRegistry_;
  }

  // ============================================================================
  // GPU 相关
  // ============================================================================

  // ============================================================================
  // DensityIR 管理
  // ============================================================================

  // ============================================================================
  // DensityIR 管理
  // ============================================================================

  bool WorldContext::initDensityIR(const uint8_t *irData, size_t irSize)
  {
    if (densityIRInitialized_)
    {
      LOG_WARN(LOG_CAT, "DensityIR already initialized for world %d", worldId_);
      return true;
    }

    if (!irData || irSize == 0)
    {
      LOG_ERROR(LOG_CAT, "Invalid IR data for world %d", worldId_);
      return false;
    }

    LOG_INFO(LOG_CAT, "Initializing DensityIR for world %d (%zu bytes)...", worldId_, irSize);

    try
    {
      // 使用静态工厂方法从二进制数据解析 DensityIR
      densityIR_ = generator::DensityIR::fromBinary(irData, irSize);

      if (!densityIR_)
      {
        LOG_ERROR(LOG_CAT, "Failed to parse DensityIR for world %d", worldId_);
        return false;
      }

      LOG_INFO(LOG_CAT, "DensityIR parsed: %zu nodes", densityIR_->nodes.size());

      densityIRInitialized_ = true;

      // 检查是否所有前置条件都已满足，如果是则初始化 WorldGenerator
      if (isVEDensityIRInitialized() && densityIR_ && depthIR_ && (!worldGenerator_ || !worldGenerator_->isInitialized()))
      {
        LOG_INFO(LOG_CAT, "All IRs initialized (after DensityIR), initializing WorldGenerator...");
        if (!initWorldGenerator())
        {
          LOG_WARN(LOG_CAT, "WorldGenerator initialization failed, will use CPU fallback");
        }
      }
      LOG_INFO(LOG_CAT, "DensityIR initialized successfully for world %d", worldId_);
      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing DensityIR: %s", e.what());
      densityIR_.reset();
      return false;
    }
  }

  bool WorldContext::initDepthIR(const uint8_t *irData, size_t irSize)
  {
    if (depthIR_)
    {
      LOG_WARN(LOG_CAT, "Depth IR already initialized for world %d", worldId_);
      return true;
    }

    if (!irData || irSize == 0)
    {
      LOG_ERROR(LOG_CAT, "Invalid Depth IR data for world %d", worldId_);
      return false;
    }

    LOG_INFO(LOG_CAT, "Initializing Depth IR for world %d (%zu bytes)...", worldId_, irSize);

    try
    {
      depthIR_ = generator::DensityIR::fromBinary(irData, irSize);
      if (!depthIR_)
      {
        LOG_ERROR(LOG_CAT, "Failed to parse Depth IR for world %d", worldId_);
        return false;
      }

      LOG_INFO(LOG_CAT, "Depth IR parsed: %zu nodes", depthIR_->nodes.size());

      // 检查是否所有前置条件都已满足，如果是则初始化 WorldGenerator
      if (isVEDensityIRInitialized() && densityIR_ && depthIR_ && (!worldGenerator_ || !worldGenerator_->isInitialized()))
      {
        LOG_INFO(LOG_CAT, "All IRs initialized (after DepthIR), initializing WorldGenerator...");
        if (!initWorldGenerator())
        {
          LOG_WARN(LOG_CAT, "WorldGenerator initialization failed after DepthIR");
        }
      }

      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing Depth IR: %s", e.what());
      depthIR_.reset();
      return false;
    }
  }

  bool WorldContext::initWorldGenerator()
  {
    if (worldGenerator_ && worldGenerator_->isInitialized())
    {
      return true;
    }

    // 检查 Vulkan 是否就绪 (GPU 可能还未初始化)
    if (!gpu::VulkanCore::instance().isInitialized())
    {
      LOG_WARN(LOG_CAT, "Cannot init WorldGenerator: VulkanCore not initialized yet");
      return false;
    }

    // 检查所有 VE IR 是否已初始化
    if (!isVEDensityIRInitialized())
    {
      LOG_DEBUG(LOG_CAT, "Cannot init WorldGenerator yet: Not all VE IRs (0-14) available");
      return false;
    }

    // 检查 FinalDensity IR 是否已初始化
    if (!densityIR_)
    {
      LOG_DEBUG(LOG_CAT, "Cannot init WorldGenerator yet: FinalDensity IR not available");
      return false;
    }

    // 检查 Depth IR 是否已初始化
    if (!depthIR_)
    {
      LOG_DEBUG(LOG_CAT, "Cannot init WorldGenerator yet: Depth IR not available");
      return false;
    }

    LOG_INFO(LOG_CAT, "Initializing WorldGenerator for world %d...", worldId_);

    try
    {
      // 1. 创建 WorldGenerator
      worldGenerator_ = std::make_unique<gpu::WorldGenerator>();

      // 2. 设置配置
      gpu::WorldGeneratorConfig config;
      config.minY = -64; // 1.18+ 默认
      config.maxY = 320; // 1.18+ 默认
      config.height = 384;
      config.seaLevel = 63;
      config.lavaLevel = -54;
      config.noiseSizeHorizontal = 1;
      config.noiseSizeVertical = 2;
      config.biomeSampleStep = 4;
      config.maxChunksPerCall = config.chunkBatchSize;       // 匹配測試配置: MAX_COLUMNS_PER_BATCH
      config.veBatchSize = 16;
      // chunkBatchSize 使用默认值 (= SectionBatchLimits::MAX_COLUMNS_PER_BATCH)
      config.regionPoolCapacity = config.chunkBatchSize * 6; // 最壞情況: 每 chunk 依賴 6 個 region

      // 种子配置 (从成员变量读取，通过 FFI 设置)
      config.worldSeed = worldSeed_;
      config.aquiferSeeds.loX = aquiferSeeds_.loX;
      config.aquiferSeeds.loY = aquiferSeeds_.loY;
      config.aquiferSeeds.hiX = aquiferSeeds_.hiX;
      config.aquiferSeeds.hiY = aquiferSeeds_.hiY;
      config.oreVeinSeeds.loX = oreVeinSeeds_.loX;
      config.oreVeinSeeds.loY = oreVeinSeeds_.loY;
      config.oreVeinSeeds.hiX = oreVeinSeeds_.hiX;
      config.oreVeinSeeds.hiY = oreVeinSeeds_.hiY;

      worldGenerator_->setConfig(config);

      // 2.5 设置方块 ID 映射 (从成员变量读取，通过 FFI 设置)
      gpu::WorldGeneratorBlockIds blockIds;
      blockIds.air = blockIds_.air;
      blockIds.stone = blockIds_.stone;
      blockIds.bedrock = blockIds_.bedrock;
      blockIds.water = blockIds_.water;
      blockIds.lava = blockIds_.lava;
      blockIds.deepslate = blockIds_.deepslate;
      blockIds.copperOre = blockIds_.copperOre;
      blockIds.rawCopperBlock = blockIds_.rawCopperBlock;
      blockIds.granite = blockIds_.granite;
      blockIds.deepslateIronOre = blockIds_.deepslateIronOre;
      blockIds.rawIronBlock = blockIds_.rawIronBlock;
      blockIds.tuff = blockIds_.tuff;
      worldGenerator_->setBlockIds(blockIds);

      // 2.6 设置群系搜索树 (如果已设置)
      // 注意: 这里使用 copy 而非 move，因为初始化可能失败
      // 所有权转移推迟到初始化成功之后
      if (biomeSearchTree_ && !biomeSearchTree_->entries.empty())
      {
        generator::BiomeSearchTree treeCopy;
        treeCopy.entries = biomeSearchTree_->entries; // copy
        worldGenerator_->setBiomeSearchTree(std::move(treeCopy));
      }

      // 3. 设置 VE IRs (0-9)
      const generator::DensityIR *veIRs[gpu::VE_IR_COUNT];
      for (size_t i = 0; i < gpu::VE_IR_COUNT; ++i)
      {
        veIRs[i] = veIRs_[i].get();
      }
      worldGenerator_->setVEIRs(veIRs);

      // 4. 设置其他 IRs (Aquifer, OreVein, FinalDensity)
      // 索引与 crust_api.h 中 CRUST_VE_IR_* 枚举一致:
      //   LAVA_NOISE=8, FLOODEDNESS=9, BARRIER_NOISE=10, FLUID_SPREAD=11
      //   VEIN_TOGGLE=12, VEIN_RIDGED=13, VEIN_GAP=14
      if (veIRs_[8])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::LavaNoise, veIRs_[8].get());
      if (veIRs_[9])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::Floodedness, veIRs_[9].get());
      if (veIRs_[10])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::BarrierNoise, veIRs_[10].get());
      if (veIRs_[11])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::FluidSpread, veIRs_[11].get());

      // OreVein IRs
      if (veIRs_[12])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::VeinToggle, veIRs_[12].get());
      if (veIRs_[13])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::VeinRidged, veIRs_[13].get());
      if (veIRs_[14])
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::VeinGap, veIRs_[14].get());

      // FinalDensity
      if (densityIR_)
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::FinalDensity, densityIR_.get());

      // Depth IR (含水层需要)
      if (depthIR_)
        worldGenerator_->setIR(gpu::WorldGeneratorIRType::Depth, depthIR_.get());

      // 5. 初始化
      auto result = worldGenerator_->initialize();
      if (result != gpu::GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "WorldGenerator initialization failed: %d", static_cast<int>(result));
        worldGenerator_.reset();
        return false;
      }

      // 初始化成功后，释放 biomeSearchTree_ 所有权 (数据已在上面 copy 给 WorldGenerator)
      if (biomeSearchTree_)
      {
        biomeSearchTree_.reset();
      }

      // 6. 初始化三重緩衝 (流水線模式)
      if (!worldGenerator_->initTripleBuffering(3))
      {
        LOG_WARN(LOG_CAT, "Triple buffering init failed for world %d, falling back to sync", worldId_);
      }

      // 7. 初始化 Section 批处理队列 (新设计)
      sectionBatchQueue_ = std::make_unique<gpu::SectionBatchQueue>(worldId_, 512);

      LOG_INFO(LOG_CAT, "WorldGenerator initialized successfully for world %d", worldId_);
      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing WorldGenerator: %s", e.what());
      worldGenerator_.reset();
      return false;
    }
  }

  void *WorldContext::getSectionBatchQueueAddress() const
  {
    if (sectionBatchQueue_)
    {
      return sectionBatchQueue_->getSharedMemory();
    }
    return nullptr;
  }

  size_t WorldContext::getSectionBatchQueueSize() const
  {
    if (sectionBatchQueue_)
    {
      return sectionBatchQueue_->getSharedMemorySize();
    }
    return 0;
  }

  gpu::SectionBatchQueue *WorldContext::getSectionBatchQueue() const
  {
    return sectionBatchQueue_.get();
  }

  // ============================================================================
  // WorldGenerator 配置设置
  // ============================================================================

  void WorldContext::setWorldSeed(int64_t seed)
  {
    worldSeed_ = seed;
    LOG_DEBUG(LOG_CAT, "WorldSeed set: %lld", static_cast<long long>(seed));
  }

  void WorldContext::setAquiferSeeds(uint32_t loX, uint32_t loY, uint32_t hiX, uint32_t hiY)
  {
    aquiferSeeds_.loX = loX;
    aquiferSeeds_.loY = loY;
    aquiferSeeds_.hiX = hiX;
    aquiferSeeds_.hiY = hiY;
    LOG_DEBUG(LOG_CAT, "AquiferSeeds set: lo=[%08X,%08X], hi=[%08X,%08X]",
              loX, loY, hiX, hiY);
  }

  void WorldContext::setOreVeinSeeds(uint32_t loX, uint32_t loY, uint32_t hiX, uint32_t hiY)
  {
    oreVeinSeeds_.loX = loX;
    oreVeinSeeds_.loY = loY;
    oreVeinSeeds_.hiX = hiX;
    oreVeinSeeds_.hiY = hiY;
    LOG_DEBUG(LOG_CAT, "OreVeinSeeds set: lo=[%08X,%08X], hi=[%08X,%08X]",
              loX, loY, hiX, hiY);
  }

  void WorldContext::setBlockIds(uint16_t air, uint16_t stone, uint16_t bedrock,
                                 uint16_t water, uint16_t lava, uint16_t deepslate,
                                 uint16_t copperOre, uint16_t rawCopperBlock, uint16_t granite,
                                 uint16_t deepslateIronOre, uint16_t rawIronBlock, uint16_t tuff)
  {
    blockIds_.air = air;
    blockIds_.stone = stone;
    blockIds_.bedrock = bedrock;
    blockIds_.water = water;
    blockIds_.lava = lava;
    blockIds_.deepslate = deepslate;
    blockIds_.copperOre = copperOre;
    blockIds_.rawCopperBlock = rawCopperBlock;
    blockIds_.granite = granite;
    blockIds_.deepslateIronOre = deepslateIronOre;
    blockIds_.rawIronBlock = rawIronBlock;
    blockIds_.tuff = tuff;
    LOG_DEBUG(LOG_CAT, "BlockIds set: air=%u, stone=%u, water=%u, lava=%u",
              air, stone, water, lava);
  }

  bool WorldContext::setBiomeSearchTree(const uint8_t *data, size_t size, uint32_t count)
  {
    if (!data || size == 0 || count == 0)
    {
      LOG_WARN(LOG_CAT, "Invalid BiomeSearchTree data");
      return false;
    }

    // 验证数据大小
    size_t expectedSize = count * sizeof(generator::BiomeEntry);
    if (size < expectedSize)
    {
      LOG_ERROR(LOG_CAT, "BiomeSearchTree data too small: %zu < %zu", size, expectedSize);
      return false;
    }

    // 创建并填充 BiomeSearchTree
    biomeSearchTree_ = std::make_unique<generator::BiomeSearchTree>();
    biomeSearchTree_->entries.resize(count);
    std::memcpy(biomeSearchTree_->entries.data(), data, expectedSize);

    LOG_INFO(LOG_CAT, "BiomeSearchTree set: %u entries", count);
    return true;
  }

  const generator::DensityIR *WorldContext::getDensityIR() const
  {
    return densityIR_.get();
  }

  bool WorldContext::initVEDensityIR(int irType, const uint8_t *irData, size_t irSize)
  {
    if (irType < 0 || irType >= static_cast<int>(VE_IR_COUNT))
    {
      LOG_ERROR(LOG_CAT, "Invalid VE IR type: %d", irType);
      return false;
    }

    if (veIRInitialized_[irType])
    {
      LOG_WARN(LOG_CAT, "VE IR type %d already initialized for world %d", irType, worldId_);
      return true;
    }

    if (!irData || irSize == 0)
    {
      LOG_ERROR(LOG_CAT, "Invalid VE IR data for type %d", irType);
      return false;
    }

    // IR 名称数组 (与 Java CrustWorld.VEIRType 对应)
    // 注意: 这必须与 Java 端的 VEIRType 枚举顺序完全一致！
    static const char *irNames[] = {
        "temperature",             // 0: TEMPERATURE
        "humidity",                // 1: HUMIDITY (= vegetation)
        "continentalness",         // 2: CONTINENTALNESS
        "erosion",                 // 3: EROSION
        "ridges",                  // 4: RIDGES
        "shift_x",                 // 5: SHIFT_X
        "shift_z",                 // 6: SHIFT_Z
        "preliminarySurfaceLevel", // 7: INITIAL_DENSITY (实际是 preliminarySurfaceLevel)
        "lavaNoise",               // 8: LAVA_NOISE
        "floodedness",             // 9: FLOODEDNESS
        "barrierNoise",            // 10: BARRIER_NOISE
        "fluidSpread",             // 11: FLUID_SPREAD
        "veinToggle",              // 12: VEIN_TOGGLE
        "veinRidged",              // 13: VEIN_RIDGED
        "veinGap",                 // 14: VEIN_GAP
        "finalDensity"             // 15: FINAL_DENSITY
    };
    const char *irName = (irType >= 0 && irType < 16) ? irNames[irType] : "unknown";

    LOG_INFO(LOG_CAT, "Initializing VE IR [%s] (type=%d) for world %d (%zu bytes)...",
             irName, irType, worldId_, irSize);

    try
    {
      veIRs_[irType] = generator::DensityIR::fromBinary(irData, irSize);
      if (!veIRs_[irType])
      {
        LOG_ERROR(LOG_CAT, "Failed to parse VE IR [%s]", irName);
        return false;
      }

      LOG_INFO(LOG_CAT, "VE IR [%s] parsed: %zu nodes",
               irName, veIRs_[irType]->nodes.size());

      veIRInitialized_[irType] = true;

      // 统计已初始化的 IR 数量
      int initializedCount = 0;
      for (size_t i = 0; i < VE_IR_COUNT; ++i)
      {
        if (veIRInitialized_[i])
          initializedCount++;
      }
      LOG_DEBUG(LOG_CAT, "VE IR progress: %d/%zu initialized", initializedCount, VE_IR_COUNT);

      // 检查是否所有 VE IR 都已初始化 (需要全部 0-14)
      bool allVEIRsReady = true;
      for (size_t i = 0; i < VE_IR_COUNT; ++i)
      {
        if (!veIRInitialized_[i])
        {
          allVEIRsReady = false;
          break;
        }
      }

      if (allVEIRsReady && densityIR_ && depthIR_ && (!worldGenerator_ || !worldGenerator_->isInitialized()))
      {
        LOG_INFO(LOG_CAT, "All IRs initialized, initializing WorldGenerator...");
        if (!initWorldGenerator())
        {
          LOG_WARN(LOG_CAT, "WorldGenerator initialization failed");
        }
      }

      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing VE IR [%s]: %s", irName, e.what());
      veIRs_[irType].reset();
      return false;
    }
  }

  bool WorldContext::isVEDensityIRInitialized() const
  {
    // 检查所有 VE IR (0-14)
    for (size_t i = 0; i < VE_IR_COUNT; ++i)
    {
      if (!veIRInitialized_[i])
        return false;
    }
    return true;
  }

  bool WorldContext::isAquiferIRInitialized() const
  {
    // Aquifer 需要 barrierNoise(10) 和 fluidSpread(11)
    // lavaNoise(8) 和 floodedness(9) 已经在核心 IR 中
    return veIRInitialized_[10] && veIRInitialized_[11];
  }

  bool WorldContext::isOreVeinIRInitialized() const
  {
    // OreVein 需要 veinToggle(12), veinRidged(13), veinGap(14)
    return veIRInitialized_[12] && veIRInitialized_[13] && veIRInitialized_[14];
  }

  const generator::DensityIR *WorldContext::getVEDensityIR(int irType) const
  {
    if (irType < 0 || irType >= static_cast<int>(VE_IR_COUNT))
    {
      return nullptr;
    }
    return veIRs_[irType].get();
  }

  gpu::WorldGenerator *WorldContext::getWorldGenerator() const
  {
    return worldGenerator_.get();
  }

  bool WorldContext::isWorldGeneratorInitialized() const
  {
    return worldGenerator_ && worldGenerator_->isInitialized();
  }

  // ============================================================================
  // 统计
  // ============================================================================

  size_t WorldContext::getMemoryUsage() const
  {
    size_t total = 0;
    if (sharedMemory_)
    {
      total += sharedMemory_->getAllocatedSize();
    }
    return total;
  }

  size_t WorldContext::getSectionCount() const
  {
    if (sectionPool_)
    {
      return sectionPool_->getAllocatedCount();
    }
    return 0;
  }

  size_t WorldContext::getColumnCount() const
  {
    if (columnPool_)
    {
      return columnPool_->getAllocatedCount();
    }
    return 0;
  }

  // ============================================================================
  // 内部辅助
  // ============================================================================

  std::string WorldContext::makeSharedMemoryName() const
  {
    // 格式: Local\crust_world_{id}_{pid}_memory (Windows)
    //       /crust_world_{id}_{pid}_memory (Unix/macOS)
    // 添加 PID 来区分不同的游戏进程实例
#ifdef _WIN32
    DWORD pid = GetCurrentProcessId();
    return "Local\\crust_world_" + std::to_string(worldId_) + "_" + std::to_string(pid) + "_memory";
#else
    pid_t pid = getpid();
    return "/crust_world_" + std::to_string(worldId_) + "_" + std::to_string(pid) + "_memory";
#endif
  }

} // namespace crust
