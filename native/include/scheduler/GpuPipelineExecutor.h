/**
 * @file GpuPipelineExecutor.h
 * @brief GPU 世界生成執行器 (單 Worker 線程 + executeSectionsPipelined)
 *
 * 設計:
 *   Worker 線程輪詢所有世界的 Ring → 構建 SectionRequest →
 *   呼叫 executeSectionsPipelined() (內建三重緩衝) →
 *   推送完成事件到 CompletionRing → 推進 Ring readIndex
 *
 * executeSectionsPipelined 內部已有 submitBatchAsync + waitAndReadback 三重緩衝，
 * 單線程呼叫即可達到 GPU 飽和。無需外部多線程佇列。
 */

#pragma once

#include "memory/SectionData.h"
#include "scheduler/GpuGenerationService.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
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
    // GpuPipelineExecutor — 單 Worker 線程，多世界輪詢
    // ============================================================================

    class GpuPipelineExecutor
    {
    public:
      explicit GpuPipelineExecutor(uint32_t maxBatchSize);
      ~GpuPipelineExecutor();

      GpuPipelineExecutor(const GpuPipelineExecutor &) = delete;
      GpuPipelineExecutor &operator=(const GpuPipelineExecutor &) = delete;

      /// 註冊世界 (線程安全)
      void addWorld(int32_t worldId, gpu::WorldGenerator *generator,
                    GpuGenRequestRing *ring,
                    GpuCompletionRing *completionRing,
                    BeardifierSubmitRing *beardifierRing = nullptr);

      /// 移除世界 (線程安全)
      void removeWorld(int32_t worldId);

      /// 啟動 Worker 線程
      void start();

      /// 停止 Worker 線程
      void stop();

      /// 是否有任何世界有未完成工作
      bool hasWork() const;

      /// 統計
      uint64_t getTotalProcessed() const { return totalProcessed_.load(std::memory_order_relaxed); }
      uint64_t getTotalSections() const { return totalSections_.load(std::memory_order_relaxed); }
      uint64_t getBeardifierChunks() const { return 0; }
      uint64_t getBeardifierSections() const { return 0; }

      /// 幀時序查詢 (供 Java AdaptiveBatchScheduler 使用)
      uint64_t getLastJobDurationUs() const { return lastJobDurationUs_.load(std::memory_order_relaxed); }
      uint64_t getIdleDurationUs() const;
      uint64_t getInflightCount() const;

    private:
      struct WorldContext
      {
        int32_t worldId;
        gpu::WorldGenerator *generator;
        GpuGenRequestRing *ring;
        GpuCompletionRing *completionRing = nullptr;
      };

      /// Worker 主循環
      void workerFunc();

      /// 處理單個世界的一批請求
      void processWorld(WorldContext &w);

      // === 配置 ===
      uint32_t maxBatchSize_;

      // === 世界管理 ===
      mutable std::mutex worldsMutex_;
      std::vector<WorldContext> worlds_;

      // === 線程 ===
      std::thread workerThread_;
      std::atomic<bool> running_{false};

      // === 統計 ===
      std::atomic<uint64_t> totalProcessed_{0};
      std::atomic<uint64_t> totalSections_{0};
      std::atomic<uint64_t> lastJobDurationUs_{0};
      std::atomic<uint64_t> lastJobCompletionTimeUs_{0};

      // === Worker 臨時緩衝 ===
      std::vector<GpuGenRequest *> requestPtrs_;

      // === Round-robin ===
      size_t roundRobin_ = 0;

      // === Batch ID (用作 lastGpuTaskId) ===
      uint32_t nextBatchId_{1};
    };

  } // namespace scheduler
} // namespace crust
