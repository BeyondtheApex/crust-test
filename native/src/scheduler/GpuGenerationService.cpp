/**
 * GpuGenerationService.cpp — GPU 世界生成服務實現
 */

#include "scheduler/GpuGenerationService.h"
#include "scheduler/GpuPipelineExecutor.h"
#include "gpu/WorldGenerator.h"
#include "world/ChunkColumn.h"
#include "memory/SectionData.h"
#include "Logger.h"

#include <algorithm>
#include <cstdlib>

namespace crust
{
  namespace scheduler
  {

    static constexpr const char *LOG_CAT = "GpuGenService";

    // ============================================================================
    // GpuGenRequestRing — 環形緩衝區實現
    // ============================================================================

    GpuGenRequestRing::GpuGenRequestRing(
        int32_t worldId, uint32_t capacity,
        int32_t minSectionY, int32_t maxSectionY)
    {
      // 計算共享記憶體大小: Header (64B) + Request[capacity] (64B each)
      sharedMemorySize_ = sizeof(GpuGenRingHeader) + capacity * sizeof(GpuGenRequest);

      // 64 字節對齊分配
#ifdef _WIN32
      sharedMemory_ = _aligned_malloc(sharedMemorySize_, 64);
#else
      if (posix_memalign(&sharedMemory_, 64, sharedMemorySize_) != 0)
      {
        sharedMemory_ = nullptr;
      }
#endif

      if (!sharedMemory_)
      {
        LOG_ERROR(LOG_CAT, "Failed to allocate ring buffer: {} bytes", sharedMemorySize_);
        return;
      }

      std::memset(sharedMemory_, 0, sharedMemorySize_);

      // 設置指針
      header_ = reinterpret_cast<GpuGenRingHeader *>(sharedMemory_);
      requests_ = reinterpret_cast<GpuGenRequest *>(
          static_cast<uint8_t *>(sharedMemory_) + sizeof(GpuGenRingHeader));

      // 初始化 header
      header_->writeIndex.store(0, std::memory_order_relaxed);
      header_->readIndex.store(0, std::memory_order_relaxed);
      header_->capacity = capacity;
      header_->worldId = worldId;
      header_->minSectionY = minSectionY;
      header_->maxSectionY = maxSectionY;
      header_->flags = GPU_GEN_RING_ACTIVE;

      LOG_INFO(LOG_CAT, "Ring buffer created: world={}, capacity={}, sectionY=[{}, {}], size={}",
               worldId, capacity, minSectionY, maxSectionY, sharedMemorySize_);
    }

    GpuGenRequestRing::~GpuGenRequestRing()
    {
      shutdown();
      if (sharedMemory_)
      {
#ifdef _WIN32
        _aligned_free(sharedMemory_);
#else
        free(sharedMemory_);
#endif
        sharedMemory_ = nullptr;
      }
    }

    bool GpuGenRequestRing::hasPending() const
    {
      if (!header_)
        return false;
      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t r = header_->readIndex.load(std::memory_order_relaxed);
      return w != r;
    }

    uint32_t GpuGenRequestRing::getPendingCount() const
    {
      if (!header_)
        return 0;
      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t r = header_->readIndex.load(std::memory_order_relaxed);
      // writeIndex 和 readIndex 都是单调递增的，直接相减即可
      return w - r;
    }

    size_t GpuGenRequestRing::peekBatch(GpuGenRequest **outPtrs, size_t maxCount)
    {
      if (!header_ || !requests_ || !outPtrs)
        return 0;

      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t r = header_->readIndex.load(std::memory_order_relaxed);

      if (w == r)
        return 0;

      // 单调递增索引，直接相减
      uint32_t available = w - r;
      size_t count = std::min(static_cast<size_t>(available), maxCount);
      uint32_t cap = header_->capacity;

      for (size_t i = 0; i < count; ++i)
      {
        uint32_t idx = (r + static_cast<uint32_t>(i)) % cap;
        outPtrs[i] = &requests_[idx];
      }

      return count;
    }

    size_t GpuGenRequestRing::claimBatch(GpuGenRequest **outPtrs, size_t maxCount)
    {
      if (!header_ || !requests_ || !outPtrs)
        return 0;

      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t c = claimIndex_.load(std::memory_order_relaxed);

      if (w == c)
        return 0;

      uint32_t cap = header_->capacity;
      // 单调递增索引，直接相减
      uint32_t available = w - c;
      size_t count = std::min(static_cast<size_t>(available), maxCount);

      for (size_t i = 0; i < count; ++i)
      {
        uint32_t idx = (c + static_cast<uint32_t>(i)) % cap;
        outPtrs[i] = &requests_[idx];
      }

      // 推進 claimIndex (单调递增，不回绕)
      claimIndex_.store(c + static_cast<uint32_t>(count),
                        std::memory_order_release);
      return count;
    }

    void GpuGenRequestRing::advanceRead(uint32_t count)
    {
      if (!header_)
        return;
      uint32_t r = header_->readIndex.load(std::memory_order_relaxed);
      // 单调递增，不回绕 (与 writeIndex 保持一致)
      header_->readIndex.store(r + count, std::memory_order_release);
    }

    void GpuGenRequestRing::resetClaim()
    {
      uint32_t r = header_ ? header_->readIndex.load(std::memory_order_relaxed) : 0;
      claimIndex_.store(r, std::memory_order_relaxed);
    }

    bool GpuGenRequestRing::hasUnclaimed() const
    {
      if (!header_)
        return false;
      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t c = claimIndex_.load(std::memory_order_relaxed);
      return w != c;
    }

    bool GpuGenRequestRing::isActive() const
    {
      if (!header_)
        return false;
      return (header_->flags & GPU_GEN_RING_ACTIVE) &&
             !(header_->flags & GPU_GEN_RING_SHUTDOWN);
    }

    void GpuGenRequestRing::shutdown()
    {
      if (header_)
      {
        header_->flags |= GPU_GEN_RING_SHUTDOWN;
      }
    }

    // ============================================================================
    // GpuCompletionRing — 完成環形緩衝區實現 (Native 寫 / Java 讀)
    // ============================================================================

    GpuCompletionRing::GpuCompletionRing(uint32_t capacity)
    {
      memorySize_ = sizeof(GpuCompletionRingHeader) + capacity * sizeof(GpuCompletionEvent);
#ifdef _WIN32
      memory_ = _aligned_malloc(memorySize_, 64);
#else
      if (posix_memalign(&memory_, 64, memorySize_) != 0)
        memory_ = nullptr;
#endif
      if (!memory_)
      {
        LOG_ERROR(LOG_CAT, "Failed to allocate completion ring: {} bytes", memorySize_);
        return;
      }
      std::memset(memory_, 0, memorySize_);
      header_ = reinterpret_cast<GpuCompletionRingHeader *>(memory_);
      events_ = reinterpret_cast<GpuCompletionEvent *>(
          static_cast<uint8_t *>(memory_) + sizeof(GpuCompletionRingHeader));
      header_->capacity = capacity;
      header_->flags = GPU_GEN_RING_ACTIVE;
      LOG_INFO(LOG_CAT, "Completion ring created: capacity={}, size={}", capacity, memorySize_);
    }

    GpuCompletionRing::~GpuCompletionRing()
    {
      if (memory_)
      {
#ifdef _WIN32
        _aligned_free(memory_);
#else
        free(memory_);
#endif
        memory_ = nullptr;
      }
    }

    bool GpuCompletionRing::push(const GpuCompletionEvent &event)
    {
      if (!header_ || !events_)
        return false;
      uint32_t w = header_->writeIndex.load(std::memory_order_relaxed);
      uint32_t r = header_->readIndex.load(std::memory_order_acquire);
      if (w - r >= header_->capacity)
        return false; // full
      uint32_t slot = w % header_->capacity;
      events_[slot] = event;
      header_->writeIndex.store(w + 1, std::memory_order_release);
      return true;
    }

    size_t GpuCompletionRing::pushBatch(const GpuCompletionEvent *events, size_t count)
    {
      size_t pushed = 0;
      for (size_t i = 0; i < count; ++i)
      {
        if (!push(events[i]))
          break;
        pushed++;
      }
      return pushed;
    }

    // ============================================================================
    // GpuGenerationService — 多世界 IService 實現
    // ============================================================================

    GpuGenerationService::GpuGenerationService(uint32_t maxBatchSize, bool usePipeline)
        : maxBatchSize_(maxBatchSize), usePipeline_(usePipeline)
    {
      requestPtrs_.resize(maxBatchSize);
      if (usePipeline_)
      {

        const uint32_t pipelineBatchSize = maxBatchSize * 4;
        pipelineExecutor_ = std::make_unique<GpuPipelineExecutor>(pipelineBatchSize);
      }
    }

    GpuGenerationService::~GpuGenerationService()
    {
      if (pipelineExecutor_)
      {
        pipelineExecutor_->stop();
        pipelineExecutor_.reset();
      }
    }

    bool GpuGenerationService::addWorld(
        int32_t worldId,
        gpu::WorldGenerator *generator,
        std::unique_ptr<GpuGenRequestRing> ring,
        std::unique_ptr<GpuCompletionRing> completionRing,
        std::unique_ptr<BeardifierSubmitRing> beardifierRing)
    {
      if (!generator || !ring || !completionRing)
      {
        LOG_ERROR(LOG_CAT, "addWorld({}): null generator, ring, or completionRing", worldId);
        return false;
      }
      std::lock_guard<std::mutex> lock(worldsMutex_);
      if (worlds_.count(worldId))
      {
        LOG_WARN(LOG_CAT, "addWorld({}): already exists", worldId);
        return false;
      }

      auto entry = std::make_shared<GpuGenWorldEntry>();
      entry->worldId = worldId;
      entry->generator = generator;
      entry->ring = std::move(ring);
      entry->completionRing = std::move(completionRing);
      entry->beardifierRing = std::move(beardifierRing);
      worlds_[worldId] = std::move(entry);

      // 流水線模式: 註冊世界到全局 pipeline executor
      if (usePipeline_ && pipelineExecutor_)
      {
        pipelineExecutor_->addWorld(worldId, generator,
                                     worlds_[worldId]->ring.get(),
                                     worlds_[worldId]->completionRing.get(),
                                     worlds_[worldId]->beardifierRing.get());
      }

      LOG_INFO(LOG_CAT, "World {} added ({} worlds total, pipeline={}, beardifier={})",
               worldId, worlds_.size(), usePipeline_,
               worlds_[worldId]->beardifierRing != nullptr);
      return true;
    }

    void GpuGenerationService::removeWorld(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);

      // 從全局 pipeline executor 移除世界
      if (usePipeline_ && pipelineExecutor_)
      {
        pipelineExecutor_->removeWorld(worldId);
      }

      auto it = worlds_.find(worldId);
      if (it != worlds_.end())
      {
        it->second->ring->shutdown();
        worlds_.erase(it);
        LOG_INFO(LOG_CAT, "World {} removed ({} worlds remaining)", worldId, worlds_.size());
      }
    }

    GpuGenRequestRing *GpuGenerationService::getRing(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      auto it = worlds_.find(worldId);
      return (it != worlds_.end()) ? it->second->ring.get() : nullptr;
    }

    GpuCompletionRing *GpuGenerationService::getCompletionRing(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      auto it = worlds_.find(worldId);
      return (it != worlds_.end()) ? it->second->completionRing.get() : nullptr;
    }

    BeardifierSubmitRing *GpuGenerationService::getBeardifierRing(int32_t worldId)
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      auto it = worlds_.find(worldId);
      return (it != worlds_.end()) ? it->second->beardifierRing.get() : nullptr;
    }

    void GpuGenerationService::onStart()
    {
      LOG_INFO(LOG_CAT, "GPU Generation Service started ({} worlds, pipeline={})",
               worlds_.size(), usePipeline_);

      // 流水線模式: 啟動全局 executor
      if (usePipeline_ && pipelineExecutor_)
      {
        pipelineExecutor_->start();
      }
    }

    void GpuGenerationService::onTick(float /*dt*/)
    {
      // 流水線模式: pipeline executor 自主運行，onTick 無需操作
      if (usePipeline_)
        return;

      // 原始串行模式: 快照處理
      // 即使 removeWorld() 刪除 map entry，shared_ptr 保持 entry 存活
      std::vector<std::shared_ptr<GpuGenWorldEntry>> snapshot;
      {
        std::lock_guard<std::mutex> lock(worldsMutex_);
        if (worlds_.empty())
          return;
        snapshot.reserve(worlds_.size());
        for (auto &[wid, entry] : worlds_)
          snapshot.push_back(entry);
      }

      // Round-robin: 每次 tick 從不同世界開始，確保公平
      size_t n = snapshot.size();
      size_t start = roundRobinStart_ % n;
      for (size_t i = 0; i < n; ++i)
      {
        processWorld(*snapshot[(start + i) % n]);
      }
      roundRobinStart_ = (start + 1) % n;
    }

    void GpuGenerationService::processWorld(GpuGenWorldEntry &entry)
    {
      auto *gen = entry.generator;
      auto *ring = entry.ring.get();
      auto *completionRing = entry.completionRing.get();
      if (!gen || !ring || !ring->isActive())
        return;
      if (!gen->isInitialized())
        return;

      // Step 1: 取得待處理請求
      size_t count = ring->peekBatch(requestPtrs_.data(), maxBatchSize_);
      if (count == 0)
        return;

      // Step 2: 轉換為 SectionRequest
      const auto &spec = gen->getPipelineSpec();
      int32_t minSY = spec.minSectionY();
      int32_t sectionsPerCol = spec.sectionsPerColumn();

      std::vector<gpu::WorldGenerator::SectionRequest> sectionRequests;
      sectionRequests.reserve(count * 24);

      for (size_t i = 0; i < count; ++i)
      {
        GpuGenRequest *req = requestPtrs_[i];

        // 跳過已取消的請求
        if (req->status == GPU_GEN_STATUS_CANCELLED)
          continue;

        req->status = GPU_GEN_STATUS_PROCESSING;

        // 從裸指針恢復 ChunkColumn* (延遲釋放機制保證有效)
        ChunkColumn *column = reinterpret_cast<ChunkColumn *>(req->columnAddr);
        if (!column)
        {
          req->status = GPU_GEN_STATUS_ERROR;
          continue;
        }

        for (int32_t s = 0; s < sectionsPerCol && s < 24; ++s)
        {
          if (!(req->sectionMask & (1u << s)))
            continue;

          int32_t sectionY = minSY + s;
          // 確保 Section 存在 (若 Java 側未預先建立,則此處建立)
          column->getOrCreateSection(sectionY);
          SectionData *sd = column->ensureSectionInflated(sectionY);

          gpu::WorldGenerator::SectionRequest sr;
          sr.chunkX = req->chunkX;
          sr.chunkZ = req->chunkZ;
          sr.sectionY = sectionY;
          sr.outputBlocks = sd ? sd->blocks : nullptr;
          sr.outputBiomes = nullptr;
          sr.outputHeader = sd ? &sd->header : nullptr;
          sectionRequests.push_back(sr);
        }
      }

      // Step 3: 呼叫 WorldGenerator (三重緩衝流水線)
      size_t generated = 0;
      if (!sectionRequests.empty())
      {
        generated = gen->executeSectionsPipelined(sectionRequests);
      }

      // Step 4: 推送完成事件到 CompletionRing + 推進 readIndex
      for (size_t i = 0; i < count; ++i)
      {
        GpuGenRequest *req = requestPtrs_[i];
        uint8_t finalStatus = (req->status == GPU_GEN_STATUS_PROCESSING)
                                  ? GPU_GEN_STATUS_COMPLETE
                                  : req->status;
        if (completionRing && finalStatus != GPU_GEN_STATUS_CANCELLED)
        {
          GpuCompletionEvent evt;
          evt.chunkX = req->chunkX;
          evt.chunkZ = req->chunkZ;
          evt.status = finalStatus;
          evt.requestId = req->requestId;
          std::memset(evt._pad, 0, sizeof(evt._pad));
          completionRing->push(evt);
        }
      }
      ring->advanceRead(static_cast<uint32_t>(count));

      entry.totalProcessed.fetch_add(count, std::memory_order_relaxed);
      entry.totalSections.fetch_add(generated, std::memory_order_relaxed);

      if (count > 0)
      {
        LOG_DEBUG(LOG_CAT, "World {}: {} requests, {} sections",
                  entry.worldId, count, generated);
      }
    }

    void GpuGenerationService::onStop()
    {
      // 停止全局 pipeline executor
      if (pipelineExecutor_)
      {
        pipelineExecutor_->stop();
      }

      std::lock_guard<std::mutex> lock(worldsMutex_);
      uint64_t totalReq = 0, totalSec = 0;
      for (auto &[wid, entry] : worlds_)
      {
        uint64_t r = entry->totalProcessed.load(std::memory_order_relaxed);
        uint64_t s = entry->totalSections.load(std::memory_order_relaxed);
        totalReq += r;
        totalSec += s;
        LOG_INFO(LOG_CAT, "  World {}: {} requests, {} sections", wid, r, s);
      }

      // 流水線模式: 從全局 executor 獲取統計
      if (pipelineExecutor_)
      {
        totalReq += pipelineExecutor_->getTotalProcessed();
        totalSec += pipelineExecutor_->getTotalSections();
        uint64_t bChunks = pipelineExecutor_->getBeardifierChunks();
        uint64_t bSections = pipelineExecutor_->getBeardifierSections();
        if (bChunks > 0 || bSections > 0)
        {
          LOG_INFO(LOG_CAT, "  Beardifier: {} chunks ({:.1f}%), {} re-computed sections ({:.1f}%)",
                   bChunks,
                   totalReq > 0 ? 100.0 * bChunks / totalReq : 0.0,
                   bSections,
                   totalSec > 0 ? 100.0 * bSections / totalSec : 0.0);
        }
      }

      LOG_INFO(LOG_CAT, "GPU Generation Service stopped. Total: {} requests, {} sections",
               totalReq, totalSec);
    }

    bool GpuGenerationService::hasWork() const
    {
      // 流水線模式: 委託全局 executor
      if (usePipeline_ && pipelineExecutor_)
      {
        return pipelineExecutor_->hasWork();
      }

      std::lock_guard<std::mutex> lock(worldsMutex_);
      for (auto &[wid, entry] : worlds_)
      {
        if (entry->ring && entry->ring->hasPending())
          return true;
      }
      return false;
    }

    uint64_t GpuGenerationService::getTotalRequestsProcessed(int32_t worldId) const
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      auto it = worlds_.find(worldId);
      return (it != worlds_.end()) ? it->second->totalProcessed.load(std::memory_order_relaxed) : 0;
    }

    uint64_t GpuGenerationService::getTotalSectionsGenerated(int32_t worldId) const
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      auto it = worlds_.find(worldId);
      return (it != worlds_.end()) ? it->second->totalSections.load(std::memory_order_relaxed) : 0;
    }

    uint64_t GpuGenerationService::getTotalRequestsProcessed() const
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      uint64_t total = 0;
      for (auto &[wid, entry] : worlds_)
        total += entry->totalProcessed.load(std::memory_order_relaxed);
      return total;
    }

    uint64_t GpuGenerationService::getTotalSectionsGenerated() const
    {
      std::lock_guard<std::mutex> lock(worldsMutex_);
      uint64_t total = 0;
      for (auto &[wid, entry] : worlds_)
        total += entry->totalSections.load(std::memory_order_relaxed);
      return total;
    }

    uint64_t GpuGenerationService::getLastJobDurationUs() const
    {
      return pipelineExecutor_ ? pipelineExecutor_->getLastJobDurationUs() : 0;
    }

    uint64_t GpuGenerationService::getIdleDurationUs() const
    {
      return pipelineExecutor_ ? pipelineExecutor_->getIdleDurationUs() : 0;
    }

    uint64_t GpuGenerationService::getInflightCount() const
    {
      return pipelineExecutor_ ? pipelineExecutor_->getInflightCount() : 0;
    }

  } // namespace scheduler
} // namespace crust
