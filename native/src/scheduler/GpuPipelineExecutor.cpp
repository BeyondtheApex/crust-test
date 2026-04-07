/**
 * @file GpuPipelineExecutor.cpp
 * @brief CPU-GPU 三線程全流水線實現 (全局共用 3 線程，多世界)
 */

#include "world/ChunkColumn.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "memory/ChunkColumnPool.h"
#include "scheduler/GpuPipelineExecutor.h"
#include "gpu/WorldGenerator.h"
#include "Logger.h"

#include <algorithm>
#include <chrono>

namespace crust
{
  namespace scheduler
  {

    static constexpr const char *LOG_CAT = "GpuPipeline";

    static constexpr size_t BLOCK_READBACK_SIZE = 4096 * sizeof(uint16_t);
    static constexpr size_t SECTION_STRIDE = 12416;

    // ============================================================================
    // 構造 / 析構
    // ============================================================================

    GpuPipelineExecutor::GpuPipelineExecutor(uint32_t maxBatchSize)
        : maxBatchSize_(maxBatchSize)
    {
      requestPtrs_.resize(maxBatchSize);
    }

    GpuPipelineExecutor::~GpuPipelineExecutor()
    {
      stop();
    }

    // ============================================================================
    // 世界管理
    // ============================================================================

    void GpuPipelineExecutor::addWorld(int32_t worldId,
                                       gpu::WorldGenerator *generator,
                                       GpuGenRequestRing *ring,
                                       GpuCompletionRing *completionRing,
                                       BeardifierSubmitRing *beardifierRing)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      worlds_.push_back({worldId, generator, ring, completionRing, beardifierRing});

      // 初始化該世界的 frame 釋放狀態
      auto *sectionExec = generator->getSectionExecutor();
      if (sectionExec)
      {
        uint32_t fc = sectionExec->getFrameCount();
        std::lock_guard<std::mutex> flock(frameReleaseMutex_);
        for (uint32_t i = 0; i < fc; ++i)
          frameReleased_[frameKey(worldId, i)] = true;
      }

      LOG_INFO(LOG_CAT, "World %d added to pipeline (%zu worlds total)",
               worldId, worlds_.size());
    }

    void GpuPipelineExecutor::removeWorld(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      worlds_.erase(
          std::remove_if(worlds_.begin(), worlds_.end(),
                         [worldId](const WorldContext &w)
                         { return w.worldId == worldId; }),
          worlds_.end());

      // 清理 frame 釋放狀態
      {
        std::lock_guard<std::mutex> flock(frameReleaseMutex_);
        for (uint32_t i = 0; i < PIPELINE_MAX_FRAMES; ++i)
          frameReleased_.erase(frameKey(worldId, i));
      }

      LOG_INFO(LOG_CAT, "World %d removed from pipeline (%zu worlds remain)",
               worldId, worlds_.size());
    }

    // ============================================================================
    // 啟動 / 停止
    // ============================================================================

    void GpuPipelineExecutor::start()
    {
      if (running_.load())
        return;
      running_.store(true, std::memory_order_release);

      LOG_INFO(LOG_CAT, "Starting 3-thread pipeline (maxBatch=%u)", maxBatchSize_);

      prepThread_ = std::thread(&GpuPipelineExecutor::prepThreadFunc, this);
      gpuThread_ = std::thread(&GpuPipelineExecutor::gpuThreadFunc, this);
      readbackThread_ = std::thread(&GpuPipelineExecutor::readbackThreadFunc, this);
    }

    void GpuPipelineExecutor::stop()
    {
      if (!running_.load())
        return;
      LOG_INFO(LOG_CAT, "Stopping pipeline...");
      running_.store(false, std::memory_order_release);

      // Phase 1: 停止 PrepThread + GpuThread
      preparedQueue_.shutdown();

      // 解除 GpuThread 可能的 waitFrameRelease 阻塞
      {
        std::lock_guard<std::mutex> lock(frameReleaseMutex_);
        for (auto &[k, v] : frameReleased_)
          v = true;
      }
      frameReleaseCv_.notify_all();

      if (prepThread_.joinable())
        prepThread_.join();
      if (gpuThread_.joinable())
        gpuThread_.join();

      // Phase 2: GpuThread 已退出，所有 pending items 都在 readbackQueue
      // 現在安全地讓 ReadbackThread 排空剩餘的 fence wait + memcpy
      readbackQueue_.shutdown();
      if (readbackThread_.joinable())
        readbackThread_.join();

      LOG_INFO(LOG_CAT, "Pipeline stopped. Total: %llu requests, %llu sections, Beardifier: %llu chunks (%.1f%%), %llu re-computed sections (%.1f%%)",
               totalProcessed_.load(), totalSections_.load(),
               beardifierChunks_.load(),
               totalProcessed_.load() > 0 ? 100.0 * beardifierChunks_.load() / totalProcessed_.load() : 0.0,
               beardifierSections_.load(),
               totalSections_.load() > 0 ? 100.0 * beardifierSections_.load() / totalSections_.load() : 0.0);
    }

    bool GpuPipelineExecutor::hasWork() const
    {
      {
        std::lock_guard<std::mutex> lock(worldsMutex_);
        for (auto &w : worlds_)
        {
          if (w.ring && w.ring->hasPending())
            return true;
        }
      }
      if (preparedQueue_.size() > 0)
        return true;
      if (readbackQueue_.size() > 0)
        return true;
      return false;
    }

    uint64_t GpuPipelineExecutor::getIdleDurationUs() const
    {
      uint64_t lastCompletion = lastJobCompletionTimeUs_.load(std::memory_order_relaxed);
      if (lastCompletion == 0)
        return 0;
      auto now = std::chrono::steady_clock::now();
      uint64_t nowUs = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              now.time_since_epoch())
              .count());
      return (nowUs > lastCompletion) ? (nowUs - lastCompletion) : 0;
    }

    uint64_t GpuPipelineExecutor::getInflightCount() const
    {
      uint64_t total = 0;
      std::lock_guard<std::mutex> lock(worldsMutex_);
      for (auto &w : worlds_)
      {
        if (w.ring)
          total += w.ring->getPendingCount();
      }
      return total;
    }

    // ============================================================================
    // Frame 釋放同步 (per-world, per-frame)
    // ============================================================================

    int64_t GpuPipelineExecutor::frameKey(int32_t worldId, uint32_t frameIdx) const
    {
      return (static_cast<int64_t>(worldId) << 32) | frameIdx;
    }

    void GpuPipelineExecutor::waitFrameRelease(int32_t worldId, uint32_t frameIdx)
    {
      int64_t key = frameKey(worldId, frameIdx);
      std::unique_lock<std::mutex> lock(frameReleaseMutex_);
      frameReleaseCv_.wait(lock, [&]
                           {
        auto it = frameReleased_.find(key);
        return (it == frameReleased_.end() || it->second) || !running_.load(); });
      frameReleased_[key] = false;
    }

    void GpuPipelineExecutor::signalFrameRelease(int32_t worldId, uint32_t frameIdx)
    {
      {
        std::lock_guard<std::mutex> lock(frameReleaseMutex_);
        frameReleased_[frameKey(worldId, frameIdx)] = true;
      }
      frameReleaseCv_.notify_all();
    }

    // ============================================================================
    // ReadbackThread — memcpy + biome + 完成追蹤 (多世界)
    // ============================================================================

    void GpuPipelineExecutor::readbackThreadFunc()
    {
      LOG_INFO(LOG_CAT, "ReadbackThread started");

      // 使用 queue 的 pop 返回值作為退出條件，確保 shutdown 時排空所有在途幀
      while (true)
      {
        ReadbackItem item;
        if (!readbackQueue_.pop(item))
          break; // queue 為空 + 已 shutdown

        auto *sectionExec = item.sectionExec;
        size_t sectionsCompleted = 0;
        bool gpuSuccess = false;

        // Steps 0-3 只在 submit 成功時執行 (frameIdx != UINT32_MAX)
        if (item.frameIdx != UINT32_MAX)
        {
          // Step 0: 等待 GPU 完成此幀 (fence wait)
          fprintf(stderr, "[GpuPipeline] ReadbackThread: waiting fence F%u\n", item.frameIdx);
          gpu::GpuResult fenceResult = sectionExec->waitAndReadback(
              item.frameIdx, nullptr, 0);
          fprintf(stderr, "[GpuPipeline] ReadbackThread: fence F%u done (result=%d)\n",
                  item.frameIdx, (int)fenceResult);
          if (fenceResult != gpu::GpuResult::Success)
          {
            LOG_ERROR(LOG_CAT, "ReadbackThread: waitAndReadback failed W%d F%u",
                      item.worldId, item.frameIdx);
            signalFrameRelease(item.worldId, item.frameIdx);
            // 跳過 memcpy，但仍會進入 Step 4 完成追蹤
          }
          else
          {
            gpuSuccess = true;

            // Step 1: Block 讀回
            const uint16_t *gpuBlocks = sectionExec->mapBlockStagingBuffer(item.frameIdx);
            if (gpuBlocks)
            {
              for (size_t i = 0; i < item.targets.size(); ++i)
              {
                if (item.targets[i].outputBlocks)
                {
                  std::memcpy(item.targets[i].outputBlocks,
                              gpuBlocks + i * 4096, BLOCK_READBACK_SIZE);
                  sectionsCompleted++;
                }
              }
              sectionExec->unmapBlockStagingBuffer(item.frameIdx);
            }

            // Step 2: Biome 讀回
            if (!item.targets.empty())
            {
              size_t sc = item.targets.size();
              std::vector<uint16_t> palettes(sc * BIOME_PALETTE_MAX_SIZE);
              std::vector<uint8_t> indices(sc * BIOME_SAMPLE_COUNT);
              std::vector<uint16_t> paletteSizes(sc);

              gpu::GpuResult br = sectionExec->readbackBiomeResultsForFrame(
                  item.frameIdx, sc,
                  palettes.data(), indices.data(), paletteSizes.data());

              if (br == gpu::GpuResult::Success)
              {
                for (size_t s = 0; s < sc; ++s)
                {
                  SectionHeader *hdr = item.targets[s].outputHeader;
                  if (!hdr)
                    continue;
                  std::memcpy(hdr->biome_indices,
                              indices.data() + s * BIOME_SAMPLE_COUNT,
                              BIOME_SAMPLE_COUNT);
                  std::memcpy(hdr->biome_palette,
                              palettes.data() + s * BIOME_PALETTE_MAX_SIZE,
                              BIOME_PALETTE_MAX_SIZE * sizeof(uint16_t));
                  hdr->biome_palette_size = paletteSizes[s];
                  hdr->dominant_biome_id = palettes[s * BIOME_PALETTE_MAX_SIZE];
                }
              }
            }

            // Step 3: 釋放 frame
            signalFrameRelease(item.worldId, item.frameIdx);
            totalSections_.fetch_add(sectionsCompleted, std::memory_order_relaxed);
            if (item.isBeardifierBatch)
              beardifierSections_.fetch_add(sectionsCompleted, std::memory_order_relaxed);
          }
        }
        // else: frameIdx == UINT32_MAX (submit 失敗), 跳過所有 GPU 操作

        // Step 4: Job 完成 + Ring 推進 (無論成功/失敗都執行)
        {
          std::lock_guard<std::mutex> lock(jobCompletionMutex_);
          auto it = activeJobs_.find(item.jobId);
          if (it != activeJobs_.end())
          {
            auto &comp = it->second;
            size_t done = comp->completedBatches.fetch_add(1,
                                                           std::memory_order_relaxed) +
                          1;

            if (done >= comp->totalBatches)
            {
              // 推送完成事件到 CompletionRing (取代直接寫 request.status)
              for (auto *req : comp->requests)
              {
                if (req->status == GPU_GEN_STATUS_PROCESSING)
                {
                  bool hasPendingBeardifier = false;
                  {
                    std::lock_guard<std::mutex> plock(pendingBeardifierMutex_);
                    hasPendingBeardifier = (pendingBeardifiers_.count(req->requestId) > 0);
                  }
                  if (!hasPendingBeardifier && comp->completionRing)
                  {
                    GpuCompletionEvent evt;
                    evt.chunkX = req->chunkX;
                    evt.chunkZ = req->chunkZ;
                    evt.status = GPU_GEN_STATUS_COMPLETE;
                    evt.requestId = req->requestId;
                    std::memset(evt._pad, 0, sizeof(evt._pad));
                    comp->completionRing->push(evt);
                  }
                }
                else if (req->status == GPU_GEN_STATUS_ERROR && comp->completionRing)
                {
                  GpuCompletionEvent evt;
                  evt.chunkX = req->chunkX;
                  evt.chunkZ = req->chunkZ;
                  evt.status = GPU_GEN_STATUS_ERROR;
                  evt.requestId = req->requestId;
                  std::memset(evt._pad, 0, sizeof(evt._pad));
                  comp->completionRing->push(evt);
                }
              }
              totalProcessed_.fetch_add(comp->requestCount,
                                        std::memory_order_relaxed);

              // GPU 延遲釋放: 減少每個 column 的 gpuInflightCount
              // 如果 column 被標記為延遲釋放且此為最後引用，立即歸還內存
              {
                World *world = WorldManager::getInstance().getWorld(item.worldId);
                ChunkColumnPool *pool = world ? &world->getContext().getChunkColumnPool() : nullptr;
                for (auto *req : comp->requests)
                {
                  ChunkColumn *col = reinterpret_cast<ChunkColumn *>(req->columnAddr);
                  if (col && col->gpuRelease())
                  {
                    // 最後一個 GPU 引用 + 已標記延遲釋放 → 執行歸還
                    uint32_t handle = col->getPoolHandle();
                    col->~ChunkColumn();
                    if (pool)
                      pool->deallocateHandle(handle);
                  }
                }
              }

              // 記錄 Job 耗時到共享 header (Java 直讀, 消除 FFM 調用)
              {
                auto nowUs = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
                if (comp->startTimeUs > 0)
                {
                  uint64_t durationUs = nowUs - comp->startTimeUs;
                  lastJobDurationUs_.store(durationUs, std::memory_order_relaxed);
                  // 寫入共享 header
                  if (comp->ring)
                    comp->ring->getHeader()->lastJobDurationUs.store(
                        durationUs, std::memory_order_relaxed);
                }
                lastJobCompletionTimeUs_.store(nowUs, std::memory_order_relaxed);

                // 更新共享 header 的 inflightCount
                if (comp->ring)
                  comp->ring->getHeader()->inflightCount.fetch_sub(
                      static_cast<uint32_t>(comp->requestCount),
                      std::memory_order_relaxed);
              }

              LOG_DEBUG(LOG_CAT, "ReadbackThread: W%d Job %llu done — %zu reqs",
                        item.worldId, item.jobId, comp->requestCount);

              // 按序推進 ring
              while (!jobCompletionOrder_.empty() &&
                     jobCompletionOrder_.front() == nextCompletionJobId_)
              {
                uint64_t cjid = jobCompletionOrder_.front();
                auto cit = activeJobs_.find(cjid);
                if (cit == activeJobs_.end())
                  break;
                auto &cj = cit->second;
                if (cj->completedBatches.load(std::memory_order_relaxed) < cj->totalBatches)
                  break;
                // Beardifier Job 不推進 ring (原始 Job 已推進)
                if (!cj->isBeardifierJob)
                  cj->ring->advanceRead(static_cast<uint32_t>(cj->requestCount));
                activeJobs_.erase(cit);
                jobCompletionOrder_.erase(jobCompletionOrder_.begin());
                nextCompletionJobId_++;
              }
            }
          }
        }
      }

      LOG_INFO(LOG_CAT, "ReadbackThread stopped");
    }

    // ============================================================================
    // GpuThread — Region 管理 + GPU 提交 (多世界)
    // ============================================================================

    void GpuPipelineExecutor::gpuThreadFunc()
    {
      LOG_INFO(LOG_CAT, "GpuThread started");

      auto regionKey = [](int32_t rx, int32_t rz) -> int64_t
      {
        return (static_cast<int64_t>(rx) << 32) | static_cast<uint32_t>(rz);
      };

      // Per-world GPU 狀態追蹤
      struct PerWorldGpuState
      {
        uint32_t currentFrameIdx = 0;
        bool anyVEDispatched = false;
      };
      std::unordered_map<int32_t, PerWorldGpuState> worldGpuState;

      while (true)
      {
        std::shared_ptr<PreprocessedJob> job;
        if (!preparedQueue_.pop(job))
          break; // queue 為空 + 已 shutdown

        auto *gen = job->generator;
        auto *sectionExec = gen->getSectionExecutor();
        auto *veExec = gen->getVEExecutor();
        auto *regionPool = gen->getRegionPool();
        const auto &config = gen->getConfig();

        if (!sectionExec || !veExec || !regionPool)
        {
          LOG_ERROR(LOG_CAT, "GpuThread: W%d executor not initialized", job->worldId);
          continue;
        }

        const uint32_t frameCount = sectionExec->getFrameCount();
        const int32_t veMaxBatch = veExec->getMaxBatchSize();
        const size_t maxChunksPerBatch = config.chunkBatchSize;

        auto &wState = worldGpuState[job->worldId];

        // Step 1: Region 依賴分析 + 分配
        std::unordered_set<int64_t> missingRegions, allRegions;
        for (const auto &chunk : job->chunks)
        {
          gpu::SectionRegionDependency dep =
              gpu::SectionSchedulingHelper::computeDependency(
                  chunk.chunkX, chunk.chunkZ, 0, regionPool);
          for (uint32_t i = 0; i < dep.regionCount; i++)
          {
            int64_t rkey = regionKey(dep.requiredRegions[i].x, dep.requiredRegions[i].z);
            allRegions.insert(rkey);
            if (dep.regionSlots[i] == gpu::REGION_INVALID_SLOT)
              missingRegions.insert(rkey);
          }
        }

        for (int64_t rkey : allRegions)
        {
          if (missingRegions.count(rkey) == 0)
          {
            gpu::RegionPos rp;
            rp.x = static_cast<int32_t>(rkey >> 32);
            rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);
            uint32_t slot = regionPool->getSlot(rp);
            if (slot != gpu::REGION_INVALID_SLOT)
              regionPool->touchSlot(slot);
          }
        }

        std::unordered_map<int64_t, uint32_t> missingRegionSlots;
        std::vector<gpu::VerticalScanParamsUBO> veParams;
        for (int64_t rkey : missingRegions)
        {
          gpu::RegionPos rp;
          rp.x = static_cast<int32_t>(rkey >> 32);
          rp.z = static_cast<int32_t>(rkey & 0xFFFFFFFF);
          uint32_t slot = regionPool->allocateSlot(rp);
          if (slot == gpu::REGION_INVALID_SLOT)
            continue;
          missingRegionSlots[rkey] = slot;
          gpu::VerticalScanParamsUBO param = {};
          param.regionX = rp.x;
          param.regionZ = rp.z;
          param.regionSlot = static_cast<int32_t>(slot);
          param.minWorldY = config.minY;
          param.maxWorldY = config.maxY;
          param.seaLevel = config.seaLevel;
          veParams.push_back(param);
        }

        // Step 2: 構建批次
        struct BatchInfo
        {
          std::vector<gpu::ChunkColumnTaskGroup> columns;
          std::vector<SectionReadbackTarget> targets;
          std::vector<size_t> chunkIndices; // 原始 job->chunks 的索引 (beardifier payload 對應)
          size_t sectionCount = 0;
        };
        std::vector<BatchInfo> allBatches;
        {
          BatchInfo cur;
          size_t bsc = 0;
          size_t chunkIdx = 0;
          for (const auto &chunk : job->chunks)
          {
            gpu::RegionPos rp = gpu::RegionPos::fromChunk(chunk.chunkX, chunk.chunkZ);
            int64_t rkey = regionKey(rp.x, rp.z);
            uint32_t regionSlot;
            auto mit = missingRegionSlots.find(rkey);
            if (mit != missingRegionSlots.end())
              regionSlot = mit->second;
            else
              regionSlot = regionPool->getSlot(rp);
            if (regionSlot == gpu::REGION_INVALID_SLOT)
            {
              chunkIdx++;
              continue;
            }

            gpu::ChunkColumnTaskGroup group;
            std::memset(&group, 0, sizeof(group));
            group.chunkX = chunk.chunkX;
            group.chunkZ = chunk.chunkZ;
            group.sectionMask = chunk.sectionMask;
            group.veData.cache2dSlot = static_cast<int32_t>(regionSlot);

            for (int s = 0; s < 24; ++s)
            {
              if (chunk.sectionMask & (1u << s))
              {
                // Beardifier Job 使用 NORMAL_WITH_STRUCT 變體
                group.sections[s].taskType = job->isBeardifierJob
                                                 ? SectionTaskType::NORMAL_WITH_STRUCT
                                                 : SectionTaskType::NORMAL;
                group.sections[s].outputOffset = static_cast<uint32_t>(bsc * SECTION_STRIDE);
                bsc++;
                cur.targets.push_back(chunk.sectionTargets[s]);
              }
            }
            cur.columns.push_back(group);
            cur.chunkIndices.push_back(chunkIdx);
            if (cur.columns.size() >= maxChunksPerBatch)
            {
              cur.sectionCount = bsc;
              allBatches.push_back(std::move(cur));
              cur = {};
              bsc = 0;
            }
            chunkIdx++;
          }
          if (!cur.columns.empty())
          {
            cur.sectionCount = bsc;
            allBatches.push_back(std::move(cur));
          }
        }

        // 計算實際批次數 (防止 veMaxBatch==0 除零)
        size_t numVEBatches = (veMaxBatch > 0 && !veParams.empty())
                                  ? (veParams.size() + veMaxBatch - 1) / veMaxBatch
                                  : 0;
        size_t totalBatchCount = std::max(allBatches.size(), numVEBatches);

        // 邊界情況: totalBatches==0 (所有 chunk 都失敗/Region 全空)
        // 直接完成此 Job，推進 ring，避免 completion 追蹤死鎖
        if (totalBatchCount == 0)
        {
          LOG_WARN(LOG_CAT, "GpuThread: W%d Job %llu has 0 batches, completing directly",
                   job->worldId, job->jobId);

          // 推送完成事件到 CompletionRing
          for (auto *req : job->requests)
          {
            if (req->status == GPU_GEN_STATUS_PROCESSING && job->completionRing)
            {
              GpuCompletionEvent evt;
              evt.chunkX = req->chunkX;
              evt.chunkZ = req->chunkZ;
              evt.status = GPU_GEN_STATUS_COMPLETE;
              evt.requestId = req->requestId;
              std::memset(evt._pad, 0, sizeof(evt._pad));
              job->completionRing->push(evt);
            }
          }
          totalProcessed_.fetch_add(job->requestCount, std::memory_order_relaxed);

          // GPU 延遲釋放: 0-batch 路徑也需要釋放 column 引用
          {
            World *world = WorldManager::getInstance().getWorld(job->worldId);
            ChunkColumnPool *pool = world ? &world->getContext().getChunkColumnPool() : nullptr;
            for (auto *req : job->requests)
            {
              ChunkColumn *col = reinterpret_cast<ChunkColumn *>(req->columnAddr);
              if (col && col->gpuRelease())
              {
                uint32_t handle = col->getPoolHandle();
                col->~ChunkColumn();
                if (pool)
                  pool->deallocateHandle(handle);
              }
            }
          }

          {
            std::lock_guard<std::mutex> lock(jobCompletionMutex_);
            // 推入一個完成的空 job 到追蹤系統
            auto emptyCompletion = std::make_shared<JobCompletion>();
            emptyCompletion->ring = job->ring;
            emptyCompletion->completionRing = job->completionRing;
            emptyCompletion->requests = job->requests;
            emptyCompletion->requestCount = job->requestCount;
            emptyCompletion->totalBatches = 0;
            emptyCompletion->completedBatches.store(0, std::memory_order_relaxed);
            emptyCompletion->isBeardifierJob = job->isBeardifierJob;
            activeJobs_[job->jobId] = std::move(emptyCompletion);
            jobCompletionOrder_.push_back(job->jobId);

            // 立即嘗試推進 ring (因為此 job 已完成)
            while (!jobCompletionOrder_.empty() &&
                   jobCompletionOrder_.front() == nextCompletionJobId_)
            {
              uint64_t cjid = jobCompletionOrder_.front();
              auto cit = activeJobs_.find(cjid);
              if (cit == activeJobs_.end())
                break;
              auto &cj = cit->second;
              if (cj->totalBatches > 0 &&
                  cj->completedBatches.load(std::memory_order_relaxed) < cj->totalBatches)
                break;
              if (!cj->isBeardifierJob)
                cj->ring->advanceRead(static_cast<uint32_t>(cj->requestCount));
              activeJobs_.erase(cit);
              jobCompletionOrder_.erase(jobCompletionOrder_.begin());
              nextCompletionJobId_++;
            }
          }
          continue;
        }

        // 註冊 Job 完成追蹤
        {
          auto completion = std::make_shared<JobCompletion>();
          completion->ring = job->ring;
          completion->completionRing = job->completionRing;
          completion->requests = job->requests;
          completion->requestCount = job->requestCount;
          completion->totalBatches = totalBatchCount;
          completion->isBeardifierJob = job->isBeardifierJob;
          completion->startTimeUs = static_cast<uint64_t>(
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now().time_since_epoch())
                  .count());
          std::lock_guard<std::mutex> lock(jobCompletionMutex_);
          activeJobs_[job->jobId] = std::move(completion);
          jobCompletionOrder_.push_back(job->jobId);
        }

        // Step 3: 流水線提交
        size_t veOff = 0;
        size_t bi = 0;

        // 只要还有 Chunk Batch 没提交，或者还有 VE Params 没提交，就继续发
        while (bi < allBatches.size() || veOff < veParams.size())
        {
          gpu::VEBatchData veData;
          if (veOff < veParams.size())
          {
            size_t rem = veParams.size() - veOff;
            size_t cnt = std::min(rem, static_cast<size_t>(veMaxBatch));
            veData.params = veParams.data() + veOff;
            veData.regionCount = static_cast<uint32_t>(cnt);
            veData.needsCrossFrameVESync = wState.anyVEDispatched;
            veOff += cnt;
            wState.anyVEDispatched = true;
          }
          else
          {
            veData.params = nullptr;
            veData.regionCount = 0;
            veData.needsCrossFrameVESync = wState.anyVEDispatched;
          }

          // 取出当前的 Chunk Batch (如果没有了，传 nullptr/0 即可，只提交 VE)
          const gpu::ChunkColumnTaskGroup *columns = nullptr;
          size_t columnCount = 0;
          std::vector<SectionReadbackTarget> currentTargets;
          size_t currentSectionCount = 0;

          if (bi < allBatches.size())
          {
            columns = allBatches[bi].columns.data();
            columnCount = allBatches[bi].columns.size();
            currentTargets = std::move(allBatches[bi].targets);
            currentSectionCount = allBatches[bi].sectionCount;
            bi++;
          }

          // 等待空闲帧
          waitFrameRelease(job->worldId, wState.currentFrameIdx);

          // === Beardifier 數據上傳 (在 GPU 提交前) ===
          // 一個 batch 可能包含多個 chunk，每個 chunk 有獨立的 rigid/junction 數據
          // 需要將同一 batch 內所有 chunk 的數據拼接後一次上傳到 SSBO
          bool isBeardifierBatch = job->isBeardifierJob;
          if (isBeardifierBatch && sectionExec->hasBeardifierVariant() &&
              bi > 0 && bi <= allBatches.size())
          {
            auto &batchInfo = allBatches[bi - 1]; // bi 已在上面递增
            uint32_t totalRigids = 0;
            uint32_t totalJunctions = 0;
            size_t totalRigidBytes = 0;
            size_t totalJunctionBytes = 0;

            // 統計此 batch 所有 chunk 的 rigid/junction 總量
            for (size_t ci : batchInfo.chunkIndices)
            {
              if (ci < job->beardifierPayloads.size())
              {
                totalRigids += job->beardifierPayloads[ci].rigidCount;
                totalJunctions += job->beardifierPayloads[ci].junctionCount;
              }
            }
            totalRigidBytes = totalRigids * sizeof(gpu::BeardifierRigid);
            totalJunctionBytes = totalJunctions * sizeof(gpu::BeardifierJunction);

            if (totalRigids > 0 || totalJunctions > 0)
            {
              // 拼接所有 rigid 和 junction 到連續緩衝區
              std::vector<uint8_t> mergedRigids(totalRigidBytes);
              std::vector<uint8_t> mergedJunctions(totalJunctionBytes);
              size_t rigidOff = 0;
              size_t junctionOff = 0;

              for (size_t ci : batchInfo.chunkIndices)
              {
                if (ci >= job->beardifierPayloads.size())
                  continue;
                auto &payload = job->beardifierPayloads[ci];
                const uint8_t *data = payload.data.data();
                size_t rBytes = payload.rigidCount * sizeof(gpu::BeardifierRigid);
                size_t jBytes = payload.junctionCount * sizeof(gpu::BeardifierJunction);

                if (rBytes > 0)
                {
                  std::memcpy(mergedRigids.data() + rigidOff, data, rBytes);
                  rigidOff += rBytes;
                }
                if (jBytes > 0)
                {
                  std::memcpy(mergedJunctions.data() + junctionOff, data + rBytes, jBytes);
                  junctionOff += jBytes;
                }
              }

              sectionExec->uploadBeardifierData(
                  wState.currentFrameIdx,
                  mergedRigids.data(), totalRigids,
                  mergedJunctions.data(), totalJunctions);
            }
          }

          // 提交到 GPU (底层需要支持 columns 为 nullptr 的纯 VE 提交)
          fprintf(stderr, "[GpuPipeline] submitBatchAsync: frame=%u, cols=%zu, VE=%zu, beard=%d\n",
                  wState.currentFrameIdx, (size_t)columnCount, veData.regionCount, (int)isBeardifierBatch);
          uint32_t fi = sectionExec->submitBatchAsync(columns, columnCount, &veData, isBeardifierBatch);
          fprintf(stderr, "[GpuPipeline] submitBatchAsync returned: fi=%u\n", fi);
          if (fi == UINT32_MAX)
          {
            LOG_ERROR(LOG_CAT, "GpuThread: submitBatchAsync failed W%d", job->worldId);
            // 釋放剛消耗的 frame (waitFrameRelease 已將其標記為 consumed)
            signalFrameRelease(job->worldId, wState.currentFrameIdx);
            // 失敗也要推入空 ReadbackItem，否則 completedBatches 永遠達不到 totalBatches
            ReadbackItem failItem;
            failItem.frameIdx = UINT32_MAX; // 標記為失敗
            failItem.jobId = job->jobId;
            failItem.worldId = job->worldId;
            failItem.sectionExec = sectionExec;
            failItem.ring = job->ring;
            failItem.completionRing = job->completionRing;
            failItem.sectionCount = 0;
            failItem.isBeardifierBatch = isBeardifierBatch;
            readbackQueue_.push(std::move(failItem));
            continue;
          }

          // 推入 Readback 队列
          ReadbackItem rItem;
          rItem.frameIdx = fi;
          rItem.jobId = job->jobId;
          rItem.worldId = job->worldId;
          rItem.sectionExec = sectionExec;
          rItem.ring = job->ring;
          rItem.completionRing = job->completionRing;
          rItem.targets = std::move(currentTargets);
          rItem.sectionCount = currentSectionCount;
          rItem.isBeardifierBatch = isBeardifierBatch;
          readbackQueue_.push(std::move(rItem));

          wState.currentFrameIdx = (wState.currentFrameIdx + 1) % frameCount;
        }
      } // end while

      LOG_INFO(LOG_CAT, "GpuThread stopped");
      fprintf(stderr, "[GpuPipeline] GpuThread stopped\n");
    }

    // ============================================================================
    // PrepThread — Round-robin 讀取所有世界 Ring
    // ============================================================================

    void GpuPipelineExecutor::prepThreadFunc()
    {
      LOG_INFO(LOG_CAT, "PrepThread started");

      while (running_.load(std::memory_order_acquire))
      {
        // 快照世界列表
        std::vector<WorldContext> snapshot;
        {
          std::lock_guard<std::mutex> lock(worldsMutex_);
          snapshot = worlds_;
        }

        if (snapshot.empty())
        {
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
          continue;
        }

        bool anyWork = false;
        size_t n = snapshot.size();
        size_t start = prepRoundRobin_ % n;

        for (size_t i = 0; i < n; ++i)
        {
          auto &w = snapshot[(start + i) % n];
          if (!w.ring || !w.ring->isActive() || !w.generator || !w.generator->isInitialized())
            continue;

          // 使用 claimBatch 而非 peekBatch：認領條目並推進 claimIndex，
          // 避免在 readIndex 未推進前重複讀取同一批資料。
          size_t count = w.ring->claimBatch(requestPtrs_.data(), maxBatchSize_);
          if (count == 0)
            continue;

          // 更新共享 header 的 inflightCount (Java 直讀)
          w.ring->getHeader()->inflightCount.fetch_add(
              static_cast<uint32_t>(count), std::memory_order_relaxed);

          // 按優先級排序：priority ASC → unlockValue DESC → playerDistance ASC
          // 確保高優先級、高解鎖價值的 chunk 先進入 GPU 批次
          if (count > 1)
          {
            std::sort(requestPtrs_.data(), requestPtrs_.data() + count,
                      [](const GpuGenRequest *a, const GpuGenRequest *b)
                      {
                        if (a->priority != b->priority)
                          return a->priority < b->priority;
                        if (a->unlockValue != b->unlockValue)
                          return a->unlockValue > b->unlockValue;
                        return a->playerDistance < b->playerDistance;
                      });
          }

          anyWork = true;
          auto job = std::make_shared<PreprocessedJob>();
          job->jobId = nextJobId_.fetch_add(1, std::memory_order_relaxed);
          job->worldId = w.worldId;
          job->generator = w.generator;
          job->ring = w.ring;
          job->completionRing = w.completionRing;
          job->requestCount = count;

          // 收集原始請求 (跳過已取消的)
          job->requests.resize(count);
          for (size_t r = 0; r < count; ++r)
          {
            job->requests[r] = requestPtrs_[r];
            if (requestPtrs_[r]->status != GPU_GEN_STATUS_CANCELLED)
              requestPtrs_[r]->status = GPU_GEN_STATUS_PROCESSING;
          }

          // 轉換為 PreprocessedChunk
          const auto &config = w.generator->getConfig();
          int32_t minSY = config.minY / 16;
          int32_t sectionsPerCol = config.sectionsPerColumn();

          for (size_t r = 0; r < count; ++r)
          {
            GpuGenRequest *req = requestPtrs_[r];

            // 跳過已取消的請求
            if (req->status == GPU_GEN_STATUS_CANCELLED)
              continue;

            // 從裸指針恢復 ChunkColumn* (延遲釋放機制保證有效)
            ChunkColumn *column = reinterpret_cast<ChunkColumn *>(req->columnAddr);
            if (!column)
            {
              req->status = GPU_GEN_STATUS_ERROR;
              LOG_WARN(LOG_CAT, "PrepThread: W%d null columnAddr for chunk (%d,%d)",
                       w.worldId, req->chunkX, req->chunkZ);
              continue;
            }

            PreprocessedChunk chunk;
            chunk.chunkX = req->chunkX;
            chunk.chunkZ = req->chunkZ;
            chunk.sectionMask = 0;
            chunk.sectionTargets = {};

            for (int32_t s = 0; s < sectionsPerCol && s < 24; ++s)
            {
              if (!(req->sectionMask & (1u << s)))
                continue;
              int32_t sectionY = minSY + s;
              // 確保 Section 存在 (若 Java 側未預先建立,則此處建立)
              column->getOrCreateSection(sectionY);
              SectionData *sd = column->ensureSectionInflated(sectionY);
              chunk.sectionMask |= (1u << s);
              chunk.sectionTargets[s].outputBlocks = sd ? sd->blocks : nullptr;
              chunk.sectionTargets[s].outputHeader = sd ? &sd->header : nullptr;
            }

            if (chunk.sectionMask != 0)
            {
              job->chunks.push_back(std::move(chunk));

              // 如果此 chunk 有 Beardifier，記錄到延遲表
              if (req->beardifierMask != 0)
              {
                PendingBeardifier pb;
                pb.chunkX = req->chunkX;
                pb.chunkZ = req->chunkZ;
                pb.requestId = req->requestId;
                pb.beardifierMask = req->beardifierMask;
                pb.worldId = w.worldId;
                pb.originalRequest = req;
                pb.ring = w.ring;
                // 複製受影響 section 的讀回目標
                pb.sectionTargets = job->chunks.back().sectionTargets;

                std::lock_guard<std::mutex> plock(pendingBeardifierMutex_);
                pendingBeardifiers_[req->requestId] = std::move(pb);
              }
            }
          }

          if (!job->chunks.empty())
          {
            LOG_DEBUG(LOG_CAT, "PrepThread: W%d Job %llu — %zu chunks",
                      w.worldId, job->jobId, job->chunks.size());
            preparedQueue_.push(std::move(job));
          }
          else
          {
            w.ring->advanceRead(static_cast<uint32_t>(count));
          }
        }

        // ==================================================================
        // Beardifier Ring 輪詢：檢查每個世界的 BeardifierSubmitRing
        // 當 Java 準備好結構數據後，與延遲表匹配，創建 Beardifier Job
        // ==================================================================
        for (size_t i = 0; i < n; ++i)
        {
          auto &w = snapshot[(start + i) % n];
          if (!w.beardifierRing || !w.beardifierRing->isActive())
            continue;
          if (!w.generator || !w.generator->isInitialized())
            continue;

          // 認領 Beardifier slot
          constexpr size_t MAX_BEARDIFIER_CLAIM = 64;
          BeardifierSlotHeader *slotHeaders[MAX_BEARDIFIER_CLAIM];
          const uint8_t *slotDataPtrs[MAX_BEARDIFIER_CLAIM];

          size_t bCount = w.beardifierRing->claimBatch(
              slotHeaders, slotDataPtrs, MAX_BEARDIFIER_CLAIM);
          if (bCount == 0)
            continue;

          anyWork = true;

          // 嘗試與延遲表匹配
          auto bJob = std::make_shared<PreprocessedJob>();
          bJob->jobId = nextJobId_.fetch_add(1, std::memory_order_relaxed);
          bJob->worldId = w.worldId;
          bJob->generator = w.generator;
          bJob->ring = w.ring;
          bJob->isBeardifierJob = true;
          bJob->requestCount = 0;

          size_t advanceCount = 0;

          {
            std::lock_guard<std::mutex> plock(pendingBeardifierMutex_);

            for (size_t bi = 0; bi < bCount; ++bi)
            {
              auto *slot = slotHeaders[bi];
              auto pit = pendingBeardifiers_.find(slot->requestId);
              if (pit == pendingBeardifiers_.end())
              {
                LOG_WARN(LOG_CAT,
                         "PrepThread: Beardifier slot reqId=%u not found in pending table, skipping",
                         slot->requestId);
                advanceCount++;
                continue;
              }

              PendingBeardifier &pb = pit->second;

              // 創建 PreprocessedChunk (只含受 Beardifier 影響的 section)
              PreprocessedChunk chunk;
              chunk.chunkX = pb.chunkX;
              chunk.chunkZ = pb.chunkZ;
              chunk.sectionMask = pb.beardifierMask;
              chunk.sectionTargets = pb.sectionTargets;

              bJob->chunks.push_back(std::move(chunk));
              bJob->requests.push_back(pb.originalRequest);
              bJob->requestCount++;

              // 複製 Beardifier 數據 (Rigid[] + Junction[])
              PreprocessedJob::BeardifierPayload payload;
              payload.rigidCount = slot->rigidCount;
              payload.junctionCount = slot->junctionCount;
              if (slot->totalDataBytes > 0)
              {
                payload.data.resize(slot->totalDataBytes);
                std::memcpy(payload.data.data(), slotDataPtrs[bi], slot->totalDataBytes);
              }
              bJob->beardifierPayloads.push_back(std::move(payload));

              // 從延遲表移除
              pendingBeardifiers_.erase(pit);
              advanceCount++;

              LOG_DEBUG(LOG_CAT,
                        "PrepThread: W%d Beardifier matched reqId=%u chunk(%d,%d) mask=0x%06X, %u rigids, %u junctions",
                        w.worldId, slot->requestId, pb.chunkX, pb.chunkZ,
                        pb.beardifierMask, slot->rigidCount, slot->junctionCount);
            }
          }

          // 推進 Beardifier Ring readIndex
          if (advanceCount > 0)
            w.beardifierRing->advanceRead(static_cast<uint32_t>(advanceCount));

          if (!bJob->chunks.empty())
          {
            beardifierChunks_.fetch_add(bJob->chunks.size(), std::memory_order_relaxed);
            LOG_DEBUG(LOG_CAT, "PrepThread: W%d BeardifierJob %llu — %zu chunks",
                      w.worldId, bJob->jobId, bJob->chunks.size());
            preparedQueue_.push(std::move(bJob));
          }
        }

        prepRoundRobin_ = (start + 1) % n;

        if (!anyWork)
          std::this_thread::sleep_for(std::chrono::microseconds(100));
      }

      LOG_INFO(LOG_CAT, "PrepThread stopped");
    }
  } // namespace scheduler
} // namespace crust
