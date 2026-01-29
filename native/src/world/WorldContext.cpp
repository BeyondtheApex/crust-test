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
#include "gpu/VERequestQueue.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/GpuCache2DPool.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/VerticalExistenceMap.h"
#include "gpu/IRCacheAnalyzer.h"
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

    // 13. 创建 VE 请求队列 (GPU 地形生成)
    veRequestQueue_ = std::make_unique<VERequestQueue>(worldId_);
    LOG_INFO(LOG_CAT, "VERequestQueue created for world %d (size: %zu bytes)",
             worldId_, veRequestQueue_->getSharedMemorySize());

    // 14. 向进程注册表注册世界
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
    // 先停止 VE 队列后台线程
    if (veRequestQueue_)
    {
      veRequestQueue_->stopProcessingThread();
      veRequestQueue_.reset();
    }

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

  VERequestQueue &WorldContext::getVERequestQueue()
  {
    return *veRequestQueue_;
  }

  const VERequestQueue &WorldContext::getVERequestQueue() const
  {
    return *veRequestQueue_;
  }

  void *WorldContext::getVEQueueMemory()
  {
    return veRequestQueue_ ? veRequestQueue_->getSharedMemory() : nullptr;
  }

  size_t WorldContext::getVEQueueMemorySize() const
  {
    return veRequestQueue_ ? veRequestQueue_->getSharedMemorySize() : 0;
  }

  void WorldContext::startVEProcessing()
  {
    if (!veRequestQueue_)
    {
      LOG_WARN(LOG_CAT, "Cannot start VE processing: queue not created");
      return;
    }

    // 启动 VE 后台处理线程
    veRequestQueue_->startProcessingThread([this](const std::vector<VERequest> &batch)
                                           { processVEBatch(batch); });

    LOG_INFO(LOG_CAT, "VE processing started for world %d", worldId_);
  }

  void WorldContext::processVEBatch(const std::vector<VERequest> &batch)
  {
    // 如果 GPU 执行器可用，使用 GPU Region 路径
    if (veGpuExecutorInitialized_ && veGpuExecutor_)
    {
      // 获取 GpuRegionCache2DPool (使用新的 Region 模式)
      gpu::GpuRegionCache2DPool *regionPool = regionCache2DPool_.get();

      if (!regionPool || !regionPool->isInitialized())
      {
        LOG_WARN(LOG_CAT, "Region Cache2D Pool not initialized, falling back to CPU");
        goto cpu_fallback;
      }

      // 1. 将 Chunk 请求按 Region 分组
      //    Region = 3×3 Chunks, regionX = floorDiv(chunkX, 3)
      std::unordered_map<int64_t, std::vector<size_t>> regionGroups; // regionKey -> batch indices

      for (size_t i = 0; i < batch.size(); i++)
      {
        const auto &req = batch[i];
        if (req.columnPtr == 0)
          continue;

        gpu::RegionPos regionPos = gpu::RegionPos::fromChunk(req.chunkX, req.chunkZ);
        int64_t regionKey = (int64_t(regionPos.x) << 32) | (int64_t(regionPos.z) & 0xFFFFFFFF);
        regionGroups[regionKey].push_back(i);
      }

      // 2. 为每个 Region 分配 slot 并构建 VE 请求
      //    同时分配输出缓冲区
      std::vector<gpu::VerticalExistenceRequest> veRequests;
      std::vector<std::array<gpu::VerticalExistenceData, gpu::VE_CHUNKS_PER_REGION>> outputStorage;

      for (const auto &[regionKey, indices] : regionGroups)
      {
        gpu::RegionPos regionPos;
        regionPos.x = int(regionKey >> 32);
        regionPos.z = int(regionKey & 0xFFFFFFFF);

        // 检查此 Region 是否已在 Pool 中
        if (regionPool->hasSlot(regionPos))
        {
          // Region 已计算，跳过
          continue;
        }

        // 为此 Region 分配新 slot
        uint32_t slotIdx = regionPool->allocateSlot(regionPos);
        if (slotIdx == gpu::REGION_INVALID_SLOT)
        {
          LOG_WARN(LOG_CAT, "Failed to allocate region slot for (%d, %d)", regionPos.x, regionPos.z);
          continue;
        }

        // 分配输出存储
        outputStorage.emplace_back();
        auto &outputs = outputStorage.back();

        // 创建 Region 请求
        gpu::VerticalExistenceRequest veReq = gpu::VerticalExistenceRequest::fromChunk(
            regionPos.baseChunkX(), // 基准 Chunk X
            regionPos.baseChunkZ(), // 基准 Chunk Z
            static_cast<int32_t>(slotIdx));

        // 为 Region 内所有 Chunk 设置输出指针
        for (int localZ = 0; localZ < gpu::VE_REGION_SIZE; localZ++)
        {
          for (int localX = 0; localX < gpu::VE_REGION_SIZE; localX++)
          {
            int localIdx = localZ * gpu::VE_REGION_SIZE + localX;
            veReq.outputs[localIdx] = &outputs[localIdx];
          }
        }

        veRequests.push_back(veReq);
      }

      // 3. 执行 VE 计算
      if (!veRequests.empty())
      {
        auto result = veGpuExecutor_->executeClassify(veRequests.data(), veRequests.size());
        if (result != gpu::GpuResult::Success)
        {
          LOG_WARN(LOG_CAT, "GPU VE Region execution failed: %d, falling back to CPU",
                   static_cast<int>(result));
          goto cpu_fallback;
        }
      }

      // 4. 处理每个完成的请求，从输出存储中读取结果
      for (size_t reqIdx = 0; reqIdx < veRequests.size(); reqIdx++)
      {
        const auto &veReq = veRequests[reqIdx];
        const auto &outputs = outputStorage[reqIdx];

        int baseChunkX = veReq.baseChunkX();
        int baseChunkZ = veReq.baseChunkZ();

        // 找到此 Region 内所有 batch 请求并设置结果
        gpu::RegionPos regionPos = gpu::RegionPos::fromChunk(baseChunkX, baseChunkZ);
        int64_t regionKey = (int64_t(regionPos.x) << 32) | (int64_t(regionPos.z) & 0xFFFFFFFF);

        auto it = regionGroups.find(regionKey);
        if (it == regionGroups.end())
          continue;

        for (size_t batchIdx : it->second)
        {
          const auto &req = batch[batchIdx];
          auto *column = reinterpret_cast<ChunkColumn *>(req.columnPtr);

          int localX = gpu::floorMod(req.chunkX, gpu::REGION_SIZE);
          int localZ = gpu::floorMod(req.chunkZ, gpu::REGION_SIZE);
          int localIdx = localZ * gpu::REGION_SIZE + localX;

          const auto &veData = outputs[localIdx];

          // 设置轻量化 VE 结果 (使用 Region slot)
          gpu::LightweightVEResult lightResult = veData.lightweightResult;
          lightResult.cache2dSlot = veReq.regionSlot;
          column->setVEResult(lightResult);

          // 复制 cache2dGrid 到 ChunkColumn (作为备份)
          column->setCache2DGrid(veData.cache2dGrid);

          // 推送结果到 FFI 队列
          ::CrustVEResult crustResult;
          crustResult.chunkX = req.chunkX;
          crustResult.chunkZ = req.chunkZ;
          crustResult.surfaceY = lightResult.surfaceY;
          crustResult.surfaceSectionY = lightResult.surfaceSectionY;
          crustResult.flags = lightResult.flags;
          crustResult.erosion = veData.cache2dGrid.get(gpu::Cache2DGrid::EROSION, 2, 2);
          crustResult.depth = 0.0f; // depth 是 3D 函数，无法在 2D VE 阶段缓存
          crustResult.reserved = 0;

          pushVEResult(crustResult);
        }
      }

      // 对于已在 Pool 中的 Region，直接使用缓存数据
      for (const auto &[regionKey, indices] : regionGroups)
      {
        gpu::RegionPos regionPos;
        regionPos.x = int(regionKey >> 32);
        regionPos.z = int(regionKey & 0xFFFFFFFF);

        uint32_t regionSlot = regionPool->getSlot(regionPos);
        if (regionSlot == gpu::REGION_INVALID_SLOT)
          continue; // 刚刚处理过的 Region

        for (size_t batchIdx : indices)
        {
          const auto &req = batch[batchIdx];
          auto *column = reinterpret_cast<ChunkColumn *>(req.columnPtr);

          // 从已有缓存读取或使用默认值
          gpu::LightweightVEResult lightResult;
          lightResult.surfaceY = 64;
          lightResult.surfaceSectionY = 4;
          lightResult.cache2dSlot = static_cast<int32_t>(regionSlot);
          lightResult.flags = gpu::LightweightVEResult::VE_FLAG_VALID | gpu::LightweightVEResult::VE_FLAG_HAS_SURFACE;

          column->setVEResult(lightResult);

          ::CrustVEResult crustResult;
          crustResult.chunkX = req.chunkX;
          crustResult.chunkZ = req.chunkZ;
          crustResult.surfaceY = lightResult.surfaceY;
          crustResult.surfaceSectionY = lightResult.surfaceSectionY;
          crustResult.flags = lightResult.flags;
          crustResult.erosion = 0.0f;
          crustResult.depth = 0.0f;
          crustResult.reserved = 0;

          pushVEResult(crustResult);
        }
      }

      veTimelineValue_.fetch_add(1, std::memory_order_release);
      LOG_DEBUG(LOG_CAT, "VE batch processed (GPU Region): %zu requests, %zu regions, timeline=%llu",
                batch.size(), veRequests.size(), veTimelineValue_.load(std::memory_order_relaxed));
      return;
    }

  cpu_fallback:
    // CPU 回退路径：使用保守估计创建 VE 结果
    // TODO: 实现 CPU 密度函数计算
    for (const auto &req : batch)
    {
      if (req.columnPtr != 0)
      {
        auto *column = reinterpret_cast<ChunkColumn *>(req.columnPtr);

        // CPU 回退：创建保守估计的 VE 结果
        gpu::LightweightVEResult lightResult;
        lightResult.surfaceY = 64;       // 保守估计：地表附近
        lightResult.surfaceSectionY = 4; // 64 / 16 = 4
        lightResult.cache2dSlot = -1;    // 无 GPU 缓存
        lightResult.flags = gpu::LightweightVEResult::VE_FLAG_VALID | gpu::LightweightVEResult::VE_FLAG_HAS_SURFACE;

        column->setVEResult(lightResult);

        // 推送结果到 FFI 队列 (轻量化结构)
        ::CrustVEResult crustResult;
        crustResult.chunkX = req.chunkX;
        crustResult.chunkZ = req.chunkZ;
        crustResult.surfaceY = lightResult.surfaceY;
        crustResult.surfaceSectionY = lightResult.surfaceSectionY;
        crustResult.flags = lightResult.flags;
        crustResult.erosion = 0.0f; // CPU 回退默认值
        crustResult.depth = 0.0f;   // CPU 回退默认值
        crustResult.reserved = 0;

        pushVEResult(crustResult);
      }
    }

    veTimelineValue_.fetch_add(1, std::memory_order_release);
    LOG_DEBUG(LOG_CAT, "VE batch processed (CPU fallback): %zu requests", batch.size());
  }

  void WorldContext::stopVEProcessing()
  {
    if (veRequestQueue_)
    {
      veRequestQueue_->stopProcessingThread();
      LOG_INFO(LOG_CAT, "VE processing stopped for world %d", worldId_);
    }
  }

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

      // 初始化 VE GPU 执行器
      if (!initVEGpuExecutor())
      {
        LOG_WARN(LOG_CAT, "VE GPU Executor initialization failed, will use CPU fallback");
        // 不返回 false，因为 CPU 回退仍然可用
      }

      // 初始化 Section GPU 执行器
      if (!initSectionGpuExecutor())
      {
        LOG_WARN(LOG_CAT, "Section GPU Executor initialization failed, will use CPU fallback");
        // 不返回 false，因为 CPU 回退仍然可用
      }

      densityIRInitialized_ = true;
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

  bool WorldContext::initVEGpuExecutor()
  {
    if (veGpuExecutorInitialized_)
    {
      return true;
    }

    // 检查所有 VE IR 是否已初始化
    if (!isVEDensityIRInitialized())
    {
      LOG_ERROR(LOG_CAT, "Cannot init VE GPU Executor: Not all VE IRs available");
      return false;
    }

    LOG_INFO(LOG_CAT, "Initializing VE GPU Executor for world %d...", worldId_);

    try
    {
      // 1. 创建并运行 IRCacheAnalyzer (分析所有 VE IR)
      cacheAnalyzer_ = std::make_unique<gpu::IRCacheAnalyzer>();

      // 构建 IRSet 用于分析
      // veIRs_ 索引现在与 IRType 枚举直接对应 (0-15)
      // 这是因为我们更新了 IRType 枚举以匹配 Java VEIRType
      gpu::IRSet irSet;

      for (size_t i = 0; i < VE_IR_COUNT && i < static_cast<size_t>(gpu::IRType::FinalDensity); ++i)
      {
        if (veIRs_[i])
        {
          irSet.set(static_cast<gpu::IRType>(i), veIRs_[i].get());
        }
      }
      // 添加主密度 IR (如果有)
      if (densityIR_)
      {
        irSet.set(gpu::IRType::FinalDensity, densityIR_.get());
      }

      // 运行分析
      cacheAnalyzer_->analyze(irSet);

      LOG_INFO(LOG_CAT, "IRCacheAnalyzer completed: %u custom Cache2D entries",
               static_cast<uint32_t>(cacheAnalyzer_->getCache2DResult().customEntries.size()));

      // 2. 创建 VE Executor
      veGpuExecutor_ = std::make_unique<gpu::VerticalExistenceGpuExecutor>();

      // 3. 设置缓存分析结果 (必须在 initialize() 之前)
      veGpuExecutor_->setCacheAnalysis(&cacheAnalyzer_->getCache2DResult(), irSet);

      // 4. 配置 VE 执行器
      gpu::VerticalExistenceExecutorConfig config;
      config.minWorldY = -64; // 1.18+ 默认
      config.maxWorldY = 320; // 1.18+ 默认
      config.seaLevel = 63;
      config.maxBatchSize = 64;

      // 5. 收集 VE IR 指针
      const generator::DensityIR *veIRs[gpu::VerticalExistenceGpuExecutor::IR_COUNT];
      for (size_t i = 0; i < VE_IR_COUNT; ++i)
      {
        veIRs[i] = veIRs_[i].get();
      }

      // 6. 初始化 VE Executor
      auto result = veGpuExecutor_->initialize(veIRs, config);
      if (result != gpu::GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "VE GPU Executor initialization failed: %d",
                  static_cast<int>(result));
        veGpuExecutor_.reset();
        cacheAnalyzer_.reset();
        return false;
      }

      // 7. 初始化 Region Cache2D Pool (新 Region 模式)
      // 从 VE Executor 获取自定义噪声数量
      uint32_t customNoiseCount = veGpuExecutor_->getCustomCache2DCount();
      regionCache2DPool_ = std::make_unique<gpu::GpuRegionCache2DPool>();
      if (!regionCache2DPool_->initialize(gpu::REGION_POOL_DEFAULT_CAPACITY, customNoiseCount))
      {
        LOG_ERROR(LOG_CAT, "Failed to initialize GpuRegionCache2DPool for world %d", worldId_);
        regionCache2DPool_.reset();
        veGpuExecutor_.reset();
        cacheAnalyzer_.reset();
        return false;
      }
      LOG_INFO(LOG_CAT, "GpuRegionCache2DPool initialized for world %d (capacity=%u, customNoises=%u)",
               worldId_, gpu::REGION_POOL_DEFAULT_CAPACITY, customNoiseCount);

      // 8. 绑定 Region Pool 到 VE Executor
      veGpuExecutor_->setRegionCache2DPool(regionCache2DPool_.get());

      veGpuExecutorInitialized_ = true;
      LOG_INFO(LOG_CAT, "VE GPU Executor initialized successfully for world %d", worldId_);
      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing VE GPU Executor: %s", e.what());
      veGpuExecutor_.reset();
      cacheAnalyzer_.reset();
      return false;
    }
  }

  bool WorldContext::initSectionGpuExecutor()
  {
    if (sectionGpuExecutorInitialized_)
    {
      return true;
    }

    if (!densityIR_)
    {
      LOG_ERROR(LOG_CAT, "Cannot init Section GPU Executor: DensityIR not available");
      return false;
    }

    LOG_INFO(LOG_CAT, "Initializing Section GPU Executor for world %d...", worldId_);

    try
    {
      // 确保 VE Executor 已初始化 (提供 IRCacheAnalyzer)
      if (!veGpuExecutorInitialized_ || !cacheAnalyzer_)
      {
        LOG_ERROR(LOG_CAT, "VE GPU Executor must be initialized first (provides IRCacheAnalyzer)");
        return false;
      }

      // 1. 创建 SectionGpuExecutor
      sectionGpuExecutor_ = std::make_unique<gpu::SectionGpuExecutor>();

      // 设置 Aquifer/OreVein IR (如果有) - 必须在 setCacheAnalysis 之前
      // VE IR 索引: 9=lava, 10=floodedness, 11=barrier, 12=fluidSpread
      //            13=veinToggle, 14=veinRidged, 15=veinGap
      const generator::DensityIR *aquiferIRs[4] = {
          veIRs_[11].get(), // barrier (IR 11)
          veIRs_[10].get(), // floodedness (IR 10)
          veIRs_[12].get(), // fluidSpread (IR 12)
          veIRs_[9].get()   // lava (IR 9)
      };
      const generator::DensityIR *oreVeinIRs[3] = {
          veIRs_[13].get(), // veinToggle (IR 13)
          veIRs_[14].get(), // veinRidged (IR 14)
          veIRs_[15].get()  // veinGap (IR 15)
      };
      sectionGpuExecutor_->setAquiferOreVeinIRs(aquiferIRs, oreVeinIRs);

      // 2. 设置 IRCacheAnalyzer (必须在 initialize 之前！)
      // 这确保 Section 阶段使用与 VE 相同的数据合并顺序
      sectionGpuExecutor_->setCacheAnalysis(cacheAnalyzer_.get());
      LOG_INFO(LOG_CAT, "IRCacheAnalyzer bound to SectionGpuExecutor (unified data merging)");

      // 配置 Section 执行器
      gpu::SectionGpuExecutorConfig config;
      config.minWorldY = -64;
      config.maxWorldY = 320;
      config.seaLevel = 63;
      config.maxBatchSize = 64;
      config.densityCellWidth = 4;
      config.densityCellHeight = 8;
      config.biomeSampleStep = 4;

      // 3. 初始化 SectionGpuExecutor
      auto result = sectionGpuExecutor_->initialize(*densityIR_, config);
      if (result != gpu::GpuResult::Success)
      {
        LOG_ERROR(LOG_CAT, "Section GPU Executor initialization failed: %d",
                  static_cast<int>(result));
        sectionGpuExecutor_.reset();
        return false;
      }

      // 4. 从编译结果获取自定义噪声数量，创建 GpuCache2DPool
      uint32_t customNoiseCount = sectionGpuExecutor_->getCustomCache2DCount();
      if (!cache2DPool_)
      {
        cache2DPool_ = std::make_unique<gpu::GpuCache2DPool>();
        if (!cache2DPool_->initialize(gpu::CACHE2D_POOL_DEFAULT_CAPACITY, customNoiseCount))
        {
          LOG_ERROR(LOG_CAT, "Failed to initialize GpuCache2DPool for world %d", worldId_);
          cache2DPool_.reset();
          sectionGpuExecutor_.reset();
          return false;
        }
        LOG_INFO(LOG_CAT, "GpuCache2DPool initialized for world %d (slots=%u, customNoises=%u)",
                 worldId_, gpu::CACHE2D_POOL_DEFAULT_CAPACITY, customNoiseCount);
      }

      // 5. 设置 Cache2DPool 给 SectionGpuExecutor
      sectionGpuExecutor_->setCache2DPool(cache2DPool_.get());
      LOG_INFO(LOG_CAT, "Cache2DPool bound to SectionGpuExecutor for world %d", worldId_);

      // 6. 设置 Region Cache2D Pool 给 SectionGpuExecutor (用于 Phase1 Interp 读取 VE 预计算的数据)
      if (regionCache2DPool_)
      {
        sectionGpuExecutor_->setRegionCache2DPool(regionCache2DPool_.get());
        LOG_INFO(LOG_CAT, "RegionCache2DPool bound to SectionGpuExecutor for Phase1 Interp");
      }

      // 初始化 Section 批处理队列 (新设计)
      sectionBatchQueue_ = std::make_unique<gpu::SectionBatchQueue>(worldId_, 512);

      sectionGpuExecutorInitialized_ = true;
      LOG_INFO(LOG_CAT, "Section GPU Executor initialized successfully for world %d", worldId_);
      return true;
    }
    catch (const std::exception &e)
    {
      LOG_ERROR(LOG_CAT, "Exception initializing Section GPU Executor: %s", e.what());
      sectionGpuExecutor_.reset();
      sectionBatchQueue_.reset();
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

      // 检查是否所有必要的 IR 都已初始化 (至少需要 0-10)
      // Aquifer 和 OreVein IR 是可选的
      bool coreIRsReady = true;
      for (int i = 0; i <= 10; ++i)
      {
        if (!veIRInitialized_[i])
        {
          coreIRsReady = false;
          break;
        }
      }

      if (coreIRsReady && !veGpuExecutorInitialized_)
      {
        LOG_INFO(LOG_CAT, "Core VE IRs (0-10) initialized, initializing VE GPU executor...");
        if (!initVEGpuExecutor())
        {
          LOG_WARN(LOG_CAT, "VE GPU Executor initialization failed");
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
    // 只检查核心 IR (0-10)，Aquifer/OreVein IR (11-15) 是可选的
    for (size_t i = 0; i <= 10; ++i)
    {
      if (!veIRInitialized_[i])
        return false;
    }
    return true;
  }

  bool WorldContext::isAquiferIRInitialized() const
  {
    // Aquifer 需要 barrierNoise(11) 和 fluidSpread(12)
    // lavaNoise(9) 和 floodedness(10) 已经在核心 IR 中
    return veIRInitialized_[11] && veIRInitialized_[12];
  }

  bool WorldContext::isOreVeinIRInitialized() const
  {
    // OreVein 需要 veinToggle(13), veinRidged(14), veinGap(15)
    return veIRInitialized_[13] && veIRInitialized_[14] && veIRInitialized_[15];
  }

  const generator::DensityIR *WorldContext::getVEDensityIR(int irType) const
  {
    if (irType < 0 || irType >= static_cast<int>(VE_IR_COUNT))
    {
      return nullptr;
    }
    return veIRs_[irType].get();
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

  // ============================================================================
  // VE 完成结果追踪 (Timeline Semaphore 模式)
  // ============================================================================

  uint64_t WorldContext::getVETimelineValue() const
  {
    return veTimelineValue_.load(std::memory_order_acquire);
  }

  uint32_t WorldContext::getVECompletedCount() const
  {
    uint32_t write = veResultWriteIndex_.load(std::memory_order_acquire);
    uint32_t read = veResultReadIndex_.load(std::memory_order_relaxed);
    return write - read; // 允许回绕
  }

  uint32_t WorldContext::drainVEResults(::CrustVEResult *outBuffer, uint32_t maxCount)
  {
    if (!outBuffer || maxCount == 0)
    {
      return getVECompletedCount();
    }

    std::lock_guard<std::mutex> lock(veResultMutex_);

    uint32_t count = 0;
    uint32_t write = veResultWriteIndex_.load(std::memory_order_relaxed);
    uint32_t read = veResultReadIndex_.load(std::memory_order_relaxed);

    while (read != write && count < maxCount)
    {
      uint32_t idx = read % VE_RESULT_BUFFER_CAPACITY;
      outBuffer[count++] = veResultBuffer_[idx];
      read++;
    }

    veResultReadIndex_.store(read, std::memory_order_release);
    return count;
  }

  void *WorldContext::getVEResultBuffer()
  {
    if (veResultBuffer_.empty())
    {
      veResultBuffer_.resize(VE_RESULT_BUFFER_CAPACITY);
    }
    return veResultBuffer_.data();
  }

  uint32_t WorldContext::getVEResultBufferCapacity() const
  {
    return VE_RESULT_BUFFER_CAPACITY;
  }

  void WorldContext::pushVEResult(const ::CrustVEResult &result)
  {
    std::lock_guard<std::mutex> lock(veResultMutex_);

    // 确保缓冲区已初始化
    if (veResultBuffer_.empty())
    {
      veResultBuffer_.resize(VE_RESULT_BUFFER_CAPACITY);
    }

    uint32_t write = veResultWriteIndex_.load(std::memory_order_relaxed);
    uint32_t read = veResultReadIndex_.load(std::memory_order_relaxed);

    // 检查是否已满 (保留一个槽位)
    if (write - read >= VE_RESULT_BUFFER_CAPACITY - 1)
    {
      LOG_WARN(LOG_CAT, "VE result buffer full, dropping result for chunk (%d, %d)",
               result.chunkX, result.chunkZ);
      return;
    }

    uint32_t idx = write % VE_RESULT_BUFFER_CAPACITY;
    veResultBuffer_[idx] = result;
    veResultWriteIndex_.store(write + 1, std::memory_order_release);
  }

} // namespace crust
