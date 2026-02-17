/**
 * ServiceScheduler.h — 服務導向調度器
 *
 * 管理：
 * 1. 專用循環線程（每個 Service 一個線程，固定時步）
 * 2. 共享工作池（Work-stealing 線程池，處理一次性 Job）
 * 3. 每線程/每服務統計信息
 *
 * 使用方式：
 *   ServiceScheduler scheduler;
 *   scheduler.registerDedicatedService(
 *       std::make_unique<GpuLoopService>(),
 *       { .interval_ms = 1, .name = "GPU" }
 *   );
 *   scheduler.start();
 *   // ...
 *   scheduler.shutdown();
 */

#ifndef CRUST_SCHEDULER_SERVICE_SCHEDULER_H
#define CRUST_SCHEDULER_SERVICE_SCHEDULER_H

#include "scheduler/IService.h"
#include "scheduler/JobTypes.h"
#include "scheduler/ThreadStats.h"
#include "scheduler/WorkStealingQueue.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // ServiceScheduler — 中央調度器
    // ============================================================================

    class ServiceScheduler
    {
    public:
      /**
       * @param workerCount 共享工作池的 worker 數量（0 = auto）
       */
      explicit ServiceScheduler(uint32_t workerCount = 0);
      ~ServiceScheduler();

      // 禁止拷貝/移動
      ServiceScheduler(const ServiceScheduler &) = delete;
      ServiceScheduler &operator=(const ServiceScheduler &) = delete;

      // ========================================================================
      // 服務管理
      // ========================================================================

      /**
       * 註冊服務到專用循環線程。
       * 必須在 start() 之前調用。
       *
       * @param service  服務實例（所有權轉移）
       * @param config   循環配置
       */
      void registerDedicatedService(
          std::unique_ptr<IService> service,
          LoopConfig config);

      // ========================================================================
      // Job 提交
      // ========================================================================

      /// 提交一次性任務到共享工作池
      JobHandle submitJob(
          std::function<void()> task,
          JobPriority priority = JobPriority::NORMAL);

      /// 提交帶依賴的任務
      JobHandle submitJob(
          std::function<void()> task,
          JobHandle dependency,
          JobPriority priority = JobPriority::NORMAL);

      /// 提交批次並行任務（拆成 count 個子任務）
      JobHandle submitParallel(
          std::function<void(int index)> task,
          int count,
          JobPriority priority = JobPriority::NORMAL);

      // ========================================================================
      // 生命週期
      // ========================================================================

      /// 啟動所有線程（服務線程 + 工作池）
      void start();

      /// 優雅停止所有線程
      void shutdown();

      /// 是否正在運行
      bool isRunning() const { return running_.load(std::memory_order_acquire); }

      // ========================================================================
      // 統計
      // ========================================================================

      /// 取得全局統計快照
      SchedulerStats getStats() const;

      /// 取得特定服務的統計
      ServiceStats getServiceStats(const char *name) const;

      /// 取得 worker 線程統計
      const ThreadStats *getWorkerStats(uint32_t index) const;

      /// worker 數量
      uint32_t getWorkerCount() const { return worker_count_; }

      /// 服務數量
      uint32_t getServiceCount() const;

    private:
      // ========================================================================
      // 內部結構
      // ========================================================================

      /// 專用服務條目
      struct DedicatedEntry
      {
        std::unique_ptr<IService> service;
        LoopConfig config;
        std::thread thread;
        ServiceStatsCollector stats;
        std::atomic<bool> active{false};
      };

      // ========================================================================
      // 內部方法
      // ========================================================================

      /// 專用服務的線程函數
      void dedicatedLoop(DedicatedEntry *entry);

      /// 共享工作池的 worker 線程函數
      void workerLoop(uint32_t workerIndex);

      /// 嘗試從全局隊列或其他 worker 偷取一個 Job
      bool tryGetJob(uint32_t workerIndex, Job &outJob);

      /// 喚醒一個空閒 worker
      void wakeWorker();

      // ========================================================================
      // 成員
      // ========================================================================

      // 運行狀態
      std::atomic<bool> running_{false};
      std::atomic<bool> shutdown_requested_{false};

      // 專用服務列表
      std::vector<std::unique_ptr<DedicatedEntry>> services_;
      mutable std::mutex services_mutex_;

      // 共享工作池
      uint32_t worker_count_ = 0;
      std::vector<std::thread> workers_;
      std::vector<std::unique_ptr<ThreadStats>> worker_stats_;
      std::vector<std::unique_ptr<WorkStealingQueue<Job *>>> worker_queues_;

      // 全局 Job 隊列（提交入口）
      std::priority_queue<Job, std::vector<Job>, std::greater<Job>> global_queue_;
      mutable std::mutex queue_mutex_;
      std::condition_variable queue_cv_;

      // 已完成 Job 計數
      std::atomic<uint64_t> total_jobs_completed_{0};

      // Job 存儲（簡單的 pool）
      // 使用 unique_ptr 管理生命週期，Job 完成後釋放
      std::vector<std::unique_ptr<Job>> job_storage_;
      mutable std::mutex storage_mutex_;
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_SERVICE_SCHEDULER_H
