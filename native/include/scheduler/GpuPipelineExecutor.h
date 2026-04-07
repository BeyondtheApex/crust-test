/**
 * @file GpuPipelineExecutor.h
 * @brief CPU-GPU 全流水線執行器 (全局共用 3 線程，多世界)
 *
 * 三線程流水線設計:
 *
 *   PrepThread:    [Round-robin 讀取所有世界 Ring → chunkMap → preparedQueue]
 *   GpuThread:     [pop → Region 管理 → VE 參數 → submitBatchAsync → readbackQueue]
 *   ReadbackThread: [pop → memcpy blocks/biomes → 標記 COMPLETE → advanceRead]
 *
 * 時序 (多世界交錯):
 *   PrepThread:     |--W0 J0--|--W1 J0--|--W0 J1--|--W1 J1--|
 *   GpuThread:                |--W0 J0--|--W1 J0--|--W0 J1--|
 *   ReadbackThread:                     |--W0 J0--|--W1 J0--|
 *
 * 全局共用 3 個線程處理所有世界，不會因世界數量增加而爆線程。
 */

#pragma once

#include "gpu/SectionGpuExecutor.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/SectionSchedulingHelper.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "memory/SectionData.h"
#include "scheduler/GpuGenerationService.h"
#include "scheduler/BeardifierSubmitRing.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace crust
{
  namespace gpu
  {
    class WorldGenerator;
  }

  namespace scheduler
  {

    // ============================================================================
    // 線程安全阻塞佇列
    // ============================================================================

    template <typename T>
    class PipelineQueue
    {
    public:
      void push(T item)
      {
        {
          std::lock_guard<std::mutex> lock(mutex_);
          queue_.push(std::move(item));
        }
        cv_.notify_one();
      }

      bool pop(T &out)
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&]
                 { return !queue_.empty() || shutdown_; });
        if (shutdown_ && queue_.empty())
          return false;
        out = std::move(queue_.front());
        queue_.pop();
        return true;
      }

      bool tryPop(T &out, std::chrono::milliseconds timeout)
      {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!cv_.wait_for(lock, timeout, [&]
                          { return !queue_.empty() || shutdown_; }))
          return false;
        if (shutdown_ && queue_.empty())
          return false;
        out = std::move(queue_.front());
        queue_.pop();
        return true;
      }

      void shutdown()
      {
        {
          std::lock_guard<std::mutex> lock(mutex_);
          shutdown_ = true;
        }
        cv_.notify_all();
      }

      size_t size() const
      {
        std::lock_guard<std::mutex> lock(mutex_);
        return queue_.size();
      }

    private:
      mutable std::mutex mutex_;
      std::condition_variable cv_;
      std::queue<T> queue_;
      bool shutdown_ = false;
    };

    // ============================================================================
    // 流水線數據類型
    // ============================================================================

    constexpr uint32_t PIPELINE_MAX_FRAMES = 8;

    /// Section 讀回目標
    struct SectionReadbackTarget
    {
      uint16_t *outputBlocks;
      SectionHeader *outputHeader;
    };

    /// PrepThread 輸出的預處理 Chunk
    struct PreprocessedChunk
    {
      int32_t chunkX;
      int32_t chunkZ;
      uint32_t sectionMask;
      std::array<SectionReadbackTarget, 24> sectionTargets;
    };

    /// PrepThread → GpuThread 的任務單元 (攜帶世界信息)
    struct PreprocessedJob
    {
      uint64_t jobId;
      int32_t worldId;
      gpu::WorldGenerator *generator; ///< 此世界的 generator
      GpuGenRequestRing *ring;        ///< 此世界的 ring (用於 advanceRead)
      GpuCompletionRing *completionRing = nullptr; ///< 完成通知環
      std::vector<PreprocessedChunk> chunks;
      std::vector<GpuGenRequest *> requests;
      size_t requestCount;

      /// 是否為 Beardifier 重算 Job
      bool isBeardifierJob = false;

      /// Beardifier 數據 (僅 isBeardifierJob=true 時有效)
      /// key = chunk 在 chunks[] 中的索引
      struct BeardifierPayload
      {
        uint32_t rigidCount = 0;
        uint32_t junctionCount = 0;
        std::vector<uint8_t> data; ///< Rigid[] + Junction[] 序列化
      };
      std::vector<BeardifierPayload> beardifierPayloads;
    };

    /// GpuThread → ReadbackThread 的讀回單元
    struct ReadbackItem
    {
      uint32_t frameIdx;
      uint64_t jobId;
      int32_t worldId;
      gpu::SectionGpuExecutor *sectionExec; ///< 用於 map/unmap/biome
      GpuGenRequestRing *ring;              ///< 用於 advanceRead
      GpuCompletionRing *completionRing;    ///< 用於推送完成事件
      std::vector<SectionReadbackTarget> targets;
      size_t sectionCount;
      bool isBeardifierBatch = false; ///< 此 batch 是 Beardifier 重計算
    };

    /// Job 完成追蹤 (ReadbackThread 使用)
    struct JobCompletion
    {
      GpuGenRequestRing *ring;
      GpuCompletionRing *completionRing;
      std::vector<GpuGenRequest *> requests;
      size_t requestCount;
      size_t totalBatches;
      std::atomic<size_t> completedBatches{0};
      bool isBeardifierJob = false; ///< Beardifier Job 不需要推進 ring
      uint64_t startTimeUs = 0;    ///< Job 創建時間 (微秒, steady_clock)
    };

    // ============================================================================
    // Beardifier 異步調度數據類型
    // ============================================================================

    /// 延遲 Beardifier 追蹤條目
    /// 當 chunk 的 beardifierMask != 0 時，第一階段完成後插入延遲表。
    /// 等待 Java 提交結構數據後，生成 beardifier job 重算受影響的 section。
    struct PendingBeardifier
    {
      int32_t chunkX;
      int32_t chunkZ;
      uint32_t requestId;
      uint32_t beardifierMask; ///< 需要重算的 section 掩碼
      int32_t worldId;
      GpuGenRequest *originalRequest;
      GpuGenRequestRing *ring;
      std::array<SectionReadbackTarget, 24> sectionTargets;
    };

    /// Beardifier 重算 Job (PrepThread → GpuThread)
    struct BeardifierJob
    {
      uint64_t jobId;
      int32_t worldId;
      gpu::WorldGenerator *generator;
      GpuGenRequestRing *ring;

      /// 要重算的 chunk
      struct BeardifierChunk
      {
        int32_t chunkX;
        int32_t chunkZ;
        uint32_t sectionMask; ///< 只含受 Beardifier 影響的 section
        std::array<SectionReadbackTarget, 24> sectionTargets;

        /// Beardifier 結構數據 (從 ring slot 複製)
        uint32_t rigidCount;
        uint32_t junctionCount;
        std::vector<uint8_t> beardifierData; ///< Rigid[] + Junction[] 序列化數據
      };

      std::vector<BeardifierChunk> chunks;
      std::vector<GpuGenRequest *> requests;
      size_t requestCount;
    };

    // ============================================================================
    // GpuPipelineExecutor — 全局 3 線程，多世界共用
    // ============================================================================

    class GpuPipelineExecutor
    {
    public:
      explicit GpuPipelineExecutor(uint32_t maxBatchSize);
      ~GpuPipelineExecutor();

      GpuPipelineExecutor(const GpuPipelineExecutor &) = delete;
      GpuPipelineExecutor &operator=(const GpuPipelineExecutor &) = delete;

      /// 註冊世界 (線程安全)
      /// @param completionRing 完成通知環 (不可為 nullptr)
      /// @param beardifierRing 可為 nullptr (表示此世界不啟用 Beardifier 異步)
      void addWorld(int32_t worldId, gpu::WorldGenerator *generator,
                    GpuGenRequestRing *ring,
                    GpuCompletionRing *completionRing,
                    BeardifierSubmitRing *beardifierRing = nullptr);

      /// 移除世界 (線程安全)
      void removeWorld(int32_t worldId);

      /// 啟動 3 個流水線線程
      void start();

      /// 停止流水線
      void stop();

      /// 是否有任何世界有未完成工作
      bool hasWork() const;

      /// 統計
      uint64_t getTotalProcessed() const { return totalProcessed_.load(std::memory_order_relaxed); }
      uint64_t getTotalSections() const { return totalSections_.load(std::memory_order_relaxed); }
      uint64_t getBeardifierChunks() const { return beardifierChunks_.load(std::memory_order_relaxed); }
      uint64_t getBeardifierSections() const { return beardifierSections_.load(std::memory_order_relaxed); }

      /// 幀時序查詢 (供 Java AdaptiveBatchScheduler 使用)
      /// 最後一個 Job 的處理耗時 (微秒)，用於 EMA 估算
      uint64_t getLastJobDurationUs() const { return lastJobDurationUs_.load(std::memory_order_relaxed); }
      /// 自最後一個 Job 完成至今的空閒時間 (微秒)
      uint64_t getIdleDurationUs() const;
      /// 當前在飛行中的請求數 (已認領但未完成)
      uint64_t getInflightCount() const;

    private:
      /// 已註冊的世界上下文
      struct WorldContext
      {
        int32_t worldId;
        gpu::WorldGenerator *generator;
        GpuGenRequestRing *ring;
        GpuCompletionRing *completionRing = nullptr;
        BeardifierSubmitRing *beardifierRing = nullptr;
      };

      // === 線程函數 ===
      void prepThreadFunc();
      void gpuThreadFunc();
      void readbackThreadFunc();

      // === Frame 釋放同步 (per-world) ===
      int64_t frameKey(int32_t worldId, uint32_t frameIdx) const;
      void waitFrameRelease(int32_t worldId, uint32_t frameIdx);
      void signalFrameRelease(int32_t worldId, uint32_t frameIdx);

      // === 配置 ===
      uint32_t maxBatchSize_;

      // === 世界管理 ===
      mutable std::mutex worldsMutex_;
      std::vector<WorldContext> worlds_;

      // === 線程 ===
      std::thread prepThread_;
      std::thread gpuThread_;
      std::thread readbackThread_;
      std::atomic<bool> running_{false};

      // === 佇列 ===
      PipelineQueue<std::shared_ptr<PreprocessedJob>> preparedQueue_;
      PipelineQueue<ReadbackItem> readbackQueue_;

      // === Frame 釋放追蹤 (per-world, per-frame) ===
      std::mutex frameReleaseMutex_;
      std::condition_variable frameReleaseCv_;
      std::unordered_map<int64_t, bool> frameReleased_; ///< key = worldId*MAX + frameIdx

      // === Job 完成追蹤 ===
      std::mutex jobCompletionMutex_;
      std::unordered_map<uint64_t, std::shared_ptr<JobCompletion>> activeJobs_;
      std::vector<uint64_t> jobCompletionOrder_;
      uint64_t nextCompletionJobId_ = 0;

      // === 統計 ===
      std::atomic<uint64_t> totalProcessed_{0};
      std::atomic<uint64_t> totalSections_{0};
      std::atomic<uint64_t> beardifierChunks_{0};   ///< 含 Beardifier 的 chunk 數量
      std::atomic<uint64_t> beardifierSections_{0}; ///< Beardifier 重計算的 section 數量
      std::atomic<uint64_t> nextJobId_{0};

      // === 幀時序 (供 Java AdaptiveBatchScheduler) ===
      std::atomic<uint64_t> lastJobDurationUs_{0};      ///< 最後完成 Job 的耗時 (微秒)
      std::atomic<uint64_t> lastJobCompletionTimeUs_{0}; ///< 最後 Job 完成的時間戳 (微秒, steady_clock)

      // === PrepThread 臨時緩衝 ===
      std::vector<GpuGenRequest *> requestPtrs_;

      // === PrepThread round-robin ===
      size_t prepRoundRobin_ = 0;

      // === Beardifier 異步追蹤 ===
      /// 延遲 Beardifier 表 (key = requestId)
      /// PrepThread 第一階段完成後，若 chunk 有 beardifierMask，插入此表。
      /// PrepThread 輪詢 BeardifierSubmitRing 時，與此表匹配後創建 BeardifierJob。
      std::mutex pendingBeardifierMutex_;
      std::unordered_map<uint32_t, PendingBeardifier> pendingBeardifiers_;

      /// Beardifier Job 佇列 (PrepThread → GpuThread，與普通 Job 共享 preparedQueue_)
      /// 使用 PreprocessedJob 的 isBeardifierJob 標誌區分。

      /// BeardifierRing 輪詢臨時緩衝
      std::vector<BeardifierSlotHeader *> beardifierSlotPtrs_;
      std::vector<const uint8_t *> beardifierDataPtrs_;
    };

  } // namespace scheduler
} // namespace crust
