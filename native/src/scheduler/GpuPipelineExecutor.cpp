/**
 * @file GpuPipelineExecutor.cpp
 * @brief 單 Worker 線程 GPU 執行器 — 直接呼叫 executeSectionsPipelined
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
                                       BeardifierSubmitRing * /*beardifierRing*/)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      worlds_.push_back({worldId, generator, ring, completionRing});
      LOG_INFO(LOG_CAT, "World %d added (%zu worlds total)", worldId, worlds_.size());
    }

    void GpuPipelineExecutor::removeWorld(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      worlds_.erase(
          std::remove_if(worlds_.begin(), worlds_.end(),
                         [worldId](const WorldContext &w)
                         { return w.worldId == worldId; }),
          worlds_.end());
      LOG_INFO(LOG_CAT, "World %d removed (%zu worlds remain)", worldId, worlds_.size());
    }

    // ============================================================================
    // 啟動 / 停止
    // ============================================================================

    void GpuPipelineExecutor::start()
    {
      if (running_.load())
        return;
      running_.store(true, std::memory_order_release);
      LOG_INFO(LOG_CAT, "Starting worker thread (maxBatch=%u)", maxBatchSize_);
      workerThread_ = std::thread(&GpuPipelineExecutor::workerFunc, this);
    }

    void GpuPipelineExecutor::stop()
    {
      if (!running_.load())
        return;
      LOG_INFO(LOG_CAT, "Stopping worker thread...");
      running_.store(false, std::memory_order_release);
      if (workerThread_.joinable())
        workerThread_.join();
      LOG_INFO(LOG_CAT, "Worker stopped. Total: %llu requests, %llu sections",
               totalProcessed_.load(), totalSections_.load());
    }

    // ============================================================================
    // 查詢
    // ============================================================================

    bool GpuPipelineExecutor::hasWork() const
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      for (auto &w : worlds_)
      {
        if (w.ring && w.ring->hasUnclaimed())
          return true;
      }
      return false;
    }

    uint64_t GpuPipelineExecutor::getIdleDurationUs() const
    {
      uint64_t last = lastJobCompletionTimeUs_.load(std::memory_order_relaxed);
      if (last == 0)
        return 0;
      auto now = std::chrono::steady_clock::now();
      uint64_t nowUs = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              now.time_since_epoch())
              .count());
      return (nowUs > last) ? (nowUs - last) : 0;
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
    // Worker 主循環
    // ============================================================================

    void GpuPipelineExecutor::workerFunc()
    {
      LOG_INFO(LOG_CAT, "Worker thread started");

      while (running_.load(std::memory_order_acquire))
      {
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
        size_t start = roundRobin_ % n;

        for (size_t i = 0; i < n; ++i)
        {
          auto &w = snapshot[(start + i) % n];
          if (!w.ring || !w.ring->isActive() || !w.generator || !w.generator->isInitialized())
            continue;
          if (!w.ring->hasUnclaimed())
            continue;

          anyWork = true;
          processWorld(w);
        }

        roundRobin_ = (start + 1) % n;

        if (!anyWork)
          std::this_thread::sleep_for(std::chrono::microseconds(100));
      }

      LOG_INFO(LOG_CAT, "Worker thread stopped");
    }

    // ============================================================================
    // processWorld — 處理單個世界的一批請求
    // ============================================================================

    void GpuPipelineExecutor::processWorld(WorldContext &w)
    {
      // 認領請求
      size_t count = w.ring->claimBatch(requestPtrs_.data(), maxBatchSize_);
      if (count == 0)
        return;

      // 更新共享 header inflightCount
      w.ring->getHeader()->inflightCount.fetch_add(
          static_cast<uint32_t>(count), std::memory_order_relaxed);

      auto jobStartUs = static_cast<uint64_t>(
          std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count());

      // 按優先級排序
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

      // 準備請求列表和輸出目標
      const auto &spec = w.generator->getPipelineSpec();
      int32_t minSY = spec.minSectionY();
      int32_t sectionsPerCol = spec.sectionsPerColumn();

      // 構建 SectionRequest (直接指向 ChunkColumn 的 SectionData)
      std::vector<gpu::WorldGenerator::SectionRequest> sectionReqs;
      sectionReqs.reserve(count * sectionsPerCol);

      // 追蹤有效請求 (跳過 cancelled / null column)
      std::vector<GpuGenRequest *> validRequests;
      validRequests.reserve(count);

      for (size_t r = 0; r < count; ++r)
      {
        GpuGenRequest *req = requestPtrs_[r];
        if (req->status == GPU_GEN_STATUS_CANCELLED)
          continue;

        ChunkColumn *column = reinterpret_cast<ChunkColumn *>(req->columnAddr);
        if (!column)
        {
          req->status = GPU_GEN_STATUS_ERROR;
          continue;
        }

        req->status = GPU_GEN_STATUS_PROCESSING;
        column->gpuAcquire();
        validRequests.push_back(req);

        for (int32_t s = 0; s < sectionsPerCol && s < 24; ++s)
        {
          if (!(req->sectionMask & (1u << s)))
            continue;
          int32_t sectionY = minSY + s;
          column->getOrCreateSection(sectionY);
          SectionData *sd = column->ensureSectionInflated(sectionY);

          gpu::WorldGenerator::SectionRequest sr{};
          sr.chunkX = req->chunkX;
          sr.chunkZ = req->chunkZ;
          sr.sectionY = sectionY;
          sr.outputBlocks = sd ? sd->blocks : nullptr;
          sr.outputBiomes = nullptr;
          sr.outputHeader = sd ? &sd->header : nullptr;
          sectionReqs.push_back(sr);
        }
      }

      // 執行 (executeSectionsPipelined 內部三重緩衝 + VE 自動預計算)
      size_t sectionsCompleted = 0;
      if (!sectionReqs.empty())
        sectionsCompleted = w.generator->executeSectionsPipelined(sectionReqs);

      totalSections_.fetch_add(sectionsCompleted, std::memory_order_relaxed);

      // 标记 lastGpuTaskId: 只要有数据写入就更新
      uint32_t batchId = nextBatchId_++;
      if (sectionsCompleted > 0)
      {
        for (auto *req : validRequests)
        {
          ChunkColumn *column = reinterpret_cast<ChunkColumn *>(req->columnAddr);
          if (column)
            column->setLastGpuTaskId(batchId);
        }
      }

      // 標記完成 + 推送完成事件到 CompletionRing
      for (auto *req : validRequests)
      {
        if (req->status == GPU_GEN_STATUS_PROCESSING)
        {
          req->status = GPU_GEN_STATUS_COMPLETE;
          if (w.completionRing)
          {
            GpuCompletionEvent evt;
            evt.chunkX = req->chunkX;
            evt.chunkZ = req->chunkZ;
            evt.status = GPU_GEN_STATUS_COMPLETE;
            evt.requestId = req->requestId;
            std::memset(evt._pad, 0, sizeof(evt._pad));
            w.completionRing->push(evt);
          }
        }
      }

      // 推送失敗事件 (error / cancelled)
      for (size_t r = 0; r < count; ++r)
      {
        GpuGenRequest *req = requestPtrs_[r];
        if (req->status == GPU_GEN_STATUS_ERROR && w.completionRing)
        {
          GpuCompletionEvent evt;
          evt.chunkX = req->chunkX;
          evt.chunkZ = req->chunkZ;
          evt.status = GPU_GEN_STATUS_ERROR;
          evt.requestId = req->requestId;
          std::memset(evt._pad, 0, sizeof(evt._pad));
          w.completionRing->push(evt);
        }
      }

      totalProcessed_.fetch_add(count, std::memory_order_relaxed);

      // GPU 延遲釋放: 減少每個 column 的 gpuInflightCount
      {
        World *world = WorldManager::getInstance().getWorld(w.worldId);
        ChunkColumnPool *pool = world ? &world->getContext().getChunkColumnPool() : nullptr;
        for (size_t r = 0; r < count; ++r)
        {
          GpuGenRequest *req = requestPtrs_[r];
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

      // 記錄 Job 耗時
      {
        auto nowUs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
        uint64_t durationUs = nowUs - jobStartUs;
        lastJobDurationUs_.store(durationUs, std::memory_order_relaxed);
        lastJobCompletionTimeUs_.store(nowUs, std::memory_order_relaxed);
        if (w.ring)
        {
          w.ring->getHeader()->lastJobDurationUs.store(durationUs, std::memory_order_relaxed);
          w.ring->getHeader()->inflightCount.fetch_sub(
              static_cast<uint32_t>(count), std::memory_order_relaxed);
        }
      }

      // 推進 Ring readIndex
      w.ring->advanceRead(static_cast<uint32_t>(count));

      LOG_DEBUG(LOG_CAT, "W%d: %zu requests, %zu sections completed",
                w.worldId, count, sectionsCompleted);
    }

  } // namespace scheduler
} // namespace crust
