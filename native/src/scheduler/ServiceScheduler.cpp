/**
 * ServiceScheduler.cpp — 服務導向調度器實現
 *
 * 實現：
 * - 專用服務循環線程（固定時步）
 * - 共享工作池（work-stealing）
 * - 統計收集
 */

#include "scheduler/ServiceScheduler.h"
#include "Logger.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <sstream>

#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif

#ifdef __APPLE__
#include <pthread.h>
#include <mach/thread_policy.h>
#include <mach/thread_act.h>
#endif

namespace crust
{
  namespace scheduler
  {

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    // ============================================================================
    // 平台相關：設置線程名稱和 CPU 親和性
    // ============================================================================

    static void setThreadName(const char *name)
    {
#ifdef __linux__
      pthread_setname_np(pthread_self(), name);
#elif defined(__APPLE__)
      pthread_setname_np(name);
#elif defined(_WIN32)
      // Windows: SetThreadDescription (Win10 1607+)
      // 這裡省略，可在需要時加入
#endif
    }

    static void setThreadAffinity([[maybe_unused]] int cpuIndex)
    {
      if (cpuIndex < 0)
        return;
#ifdef __linux__
      cpu_set_t cpuset;
      CPU_ZERO(&cpuset);
      CPU_SET(cpuIndex, &cpuset);
      pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
#elif defined(__APPLE__)
      thread_affinity_policy_data_t policy = {cpuIndex + 1};
      thread_policy_set(
          pthread_mach_thread_np(pthread_self()),
          THREAD_AFFINITY_POLICY,
          reinterpret_cast<thread_policy_t>(&policy), 1);
#endif
    }

    // ============================================================================
    // 構造/析構
    // ============================================================================

    ServiceScheduler::ServiceScheduler(uint32_t workerCount)
    {
      if (workerCount == 0)
      {
        uint32_t hw = std::thread::hardware_concurrency();
        // 保留 2 個核心給 OS/Java/GPU driver
        worker_count_ = hw > 4 ? hw - 2 : (hw > 1 ? 1 : 1);
      }
      else
      {
        worker_count_ = workerCount;
      }

      // 預分配 worker 統計和隊列
      worker_stats_.reserve(worker_count_);
      worker_queues_.reserve(worker_count_);
      for (uint32_t i = 0; i < worker_count_; ++i)
      {
        auto stats = std::make_unique<ThreadStats>();
        stats->thread_index = i;
        worker_stats_.push_back(std::move(stats));
        worker_queues_.push_back(std::make_unique<WorkStealingQueue<Job *>>());
      }
    }

    ServiceScheduler::~ServiceScheduler()
    {
      if (running_.load(std::memory_order_acquire))
      {
        shutdown();
      }
    }

    // ============================================================================
    // 服務管理
    // ============================================================================

    void ServiceScheduler::registerDedicatedService(
        std::unique_ptr<IService> service,
        LoopConfig config)
    {
      auto entry = std::make_unique<DedicatedEntry>();
      entry->service = std::move(service);
      entry->config = config;

      bool isRunning = running_.load(std::memory_order_acquire);

      // 如果調度器已在運行，立即啟動專用線程
      if (isRunning)
      {
        entry->active.store(true, std::memory_order_release);
        entry->thread = std::thread([this, raw = entry.get()]()
                                    { dedicatedLoop(raw); });
        LOG_INFO("Scheduler", "Hot-registered dedicated service '{}'", config.name);
      }

      std::lock_guard<std::mutex> lock(services_mutex_);
      services_.push_back(std::move(entry));
    }

    uint32_t ServiceScheduler::getServiceCount() const
    {
      std::lock_guard<std::mutex> lock(services_mutex_);
      return static_cast<uint32_t>(services_.size());
    }

    // ============================================================================
    // Job 提交
    // ============================================================================

    JobHandle ServiceScheduler::submitJob(
        std::function<void()> task,
        JobPriority priority)
    {
      return submitJob(std::move(task), JobHandle{}, priority);
    }

    JobHandle ServiceScheduler::submitJob(
        std::function<void()> task,
        JobHandle dependency,
        JobPriority priority)
    {
      JobHandle handle = JobHandle::create();

      auto job = std::make_unique<Job>();
      job->task = std::move(task);
      job->priority = priority;
      job->dependency = std::move(dependency);
      job->handle = handle;

      Job *rawPtr = job.get();

      {
        std::lock_guard<std::mutex> lock(storage_mutex_);
        job_storage_.push_back(std::move(job));
      }

      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        global_queue_.push(*rawPtr);
      }

      wakeWorker();
      return handle;
    }

    JobHandle ServiceScheduler::submitParallel(
        std::function<void(int)> task,
        int count,
        JobPriority priority)
    {
      if (count <= 0)
        return JobHandle{};

      // 創建一個共享的原子計數器追踪完成數
      auto remaining = std::make_shared<std::atomic<int>>(count);
      JobHandle groupHandle = JobHandle::create();

      for (int i = 0; i < count; ++i)
      {
        auto capturedTask = task; // 每個子任務複製一份
        auto capturedRemaining = remaining;
        auto capturedHandle = groupHandle;

        submitJob(
            [capturedTask, i, capturedRemaining, capturedHandle]() mutable
            {
              capturedTask(i);
              if (capturedRemaining->fetch_sub(1, std::memory_order_acq_rel) == 1)
              {
                // 最後一個子任務完成，標記整組完成
                capturedHandle.markComplete();
              }
            },
            priority);
      }

      return groupHandle;
    }

    // ============================================================================
    // 生命週期
    // ============================================================================

    void ServiceScheduler::start()
    {
      bool expected = false;
      if (!running_.compare_exchange_strong(expected, true))
      {
        return; // 已經在運行
      }

      shutdown_requested_.store(false, std::memory_order_release);

      LOG_INFO("Scheduler", "Starting with {} workers, {} dedicated services",
               worker_count_, services_.size());

      // 啟動專用服務線程
      for (auto &entry : services_)
      {
        entry->active.store(true, std::memory_order_release);
        entry->thread = std::thread([this, raw = entry.get()]()
                                    { dedicatedLoop(raw); });
      }

      // 啟動共享工作池
      workers_.reserve(worker_count_);
      for (uint32_t i = 0; i < worker_count_; ++i)
      {
        workers_.emplace_back([this, i]()
                              { workerLoop(i); });
      }

      LOG_INFO("Scheduler", "All threads started");
    }

    void ServiceScheduler::shutdown()
    {
      bool expected = true;
      if (!running_.compare_exchange_strong(expected, false))
      {
        return; // 已經停止
      }

      LOG_INFO("Scheduler", "Shutting down...");

      shutdown_requested_.store(true, std::memory_order_release);

      // 停止所有專用服務
      for (auto &entry : services_)
      {
        entry->active.store(false, std::memory_order_release);
      }

      // 喚醒所有 worker
      queue_cv_.notify_all();

      // 等待 worker 線程結束
      for (auto &w : workers_)
      {
        if (w.joinable())
          w.join();
      }
      workers_.clear();

      // 等待專用服務線程結束
      for (auto &entry : services_)
      {
        if (entry->thread.joinable())
          entry->thread.join();
      }

      // 清理待處理的 Job
      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (!global_queue_.empty())
        {
          Job job = global_queue_.top();
          job.handle.markComplete(); // 標記為完成（取消）
          global_queue_.pop();
        }
      }

      {
        std::lock_guard<std::mutex> lock(storage_mutex_);
        job_storage_.clear();
      }

      LOG_INFO("Scheduler", "Shutdown complete");
    }

    // ============================================================================
    // 專用服務循環
    // ============================================================================

    void ServiceScheduler::dedicatedLoop(DedicatedEntry *entry)
    {
      const auto &config = entry->config;

      // 設置線程名稱和親和性
      std::string threadName = std::string("crust_svc_") + config.name;
      setThreadName(threadName.c_str());
      setThreadAffinity(config.cpu_affinity);

      LOG_INFO("Scheduler", "Service '{}' started on dedicated thread", config.name);

      // 調用 onStart
      entry->service->onStart();

      auto interval = std::chrono::milliseconds(config.interval_ms);
      auto lastTick = Clock::now();
      // 固定時步 accumulator（僅在 interval > 0 時使用）
      auto accumulator = std::chrono::nanoseconds(0);

      while (entry->active.load(std::memory_order_acquire))
      {
        auto now = Clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(now - lastTick);
        lastTick = now;

        if (config.interval_ms == 0)
        {
          // 無間隔：盡可能快地跑
          float dt = static_cast<float>(elapsed.count()) / 1e9f;
          auto tickStart = Clock::now();
          entry->service->onTick(dt);
          auto tickEnd = Clock::now();

          auto tickDuration = std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd - tickStart);
          entry->stats.recordTick(tickDuration, elapsed);
          continue;
        }

        // 固定時步模式
        accumulator += elapsed;

        if (accumulator >= interval)
        {
          float dt = static_cast<float>(interval.count()) / 1e6f / 1000.0f;
          auto tickStart = Clock::now();
          entry->service->onTick(dt);
          auto tickEnd = Clock::now();

          auto tickDuration = std::chrono::duration_cast<std::chrono::nanoseconds>(tickEnd - tickStart);
          entry->stats.recordTick(tickDuration, interval);

          accumulator -= interval;

          // 防止累積過多（超過 3 倍間隔則截斷）
          if (accumulator > interval * 3)
          {
            accumulator = interval;
          }
        }
        else
        {
          // 還沒到 tick 時間，短暫休眠
          auto sleepTime = interval - accumulator;
          if (sleepTime > 500us)
          {
            std::this_thread::sleep_for(sleepTime - 200us); // 留一點餘量
          }
          else
          {
            std::this_thread::yield();
          }
        }
      }

      // 調用 onStop
      entry->service->onStop();
      LOG_INFO("Scheduler", "Service '{}' stopped", config.name);
    }

    // ============================================================================
    // 共享工作池 Worker
    // ============================================================================

    void ServiceScheduler::workerLoop(uint32_t workerIndex)
    {
      std::string threadName = "crust_wrk_" + std::to_string(workerIndex);
      setThreadName(threadName.c_str());

      auto *stats = worker_stats_[workerIndex].get();

      LOG_INFO("Scheduler", "Worker {} started", workerIndex);

      while (!shutdown_requested_.load(std::memory_order_acquire))
      {
        Job job;
        auto idleStart = Clock::now();

        if (tryGetJob(workerIndex, job))
        {
          auto idleEnd = Clock::now();
          stats->idle_ns.fetch_add(
              static_cast<uint64_t>(
                  std::chrono::duration_cast<std::chrono::nanoseconds>(
                      idleEnd - idleStart)
                      .count()),
              std::memory_order_relaxed);

          // 檢查依賴
          if (!job.isReady())
          {
            // 依賴未滿足，重新入隊
            std::lock_guard<std::mutex> lock(queue_mutex_);
            global_queue_.push(job);
            continue;
          }

          // 執行 Job
          auto activeStart = Clock::now();
          if (job.task)
          {
            job.task();
          }
          job.handle.markComplete();
          auto activeEnd = Clock::now();

          stats->active_ns.fetch_add(
              static_cast<uint64_t>(
                  std::chrono::duration_cast<std::chrono::nanoseconds>(
                      activeEnd - activeStart)
                      .count()),
              std::memory_order_relaxed);
          stats->jobs_executed.fetch_add(1, std::memory_order_relaxed);
          total_jobs_completed_.fetch_add(1, std::memory_order_relaxed);
        }
        else
        {
          // 沒有 Job，等待喚醒
          std::unique_lock<std::mutex> lock(queue_mutex_);
          queue_cv_.wait_for(lock, 1ms, [this]()
                             { return shutdown_requested_.load(std::memory_order_relaxed) ||
                                      !global_queue_.empty(); });

          auto idleEnd = Clock::now();
          stats->idle_ns.fetch_add(
              static_cast<uint64_t>(
                  std::chrono::duration_cast<std::chrono::nanoseconds>(
                      idleEnd - idleStart)
                      .count()),
              std::memory_order_relaxed);
        }
      }

      LOG_INFO("Scheduler", "Worker {} stopped", workerIndex);
    }

    // ============================================================================
    // Job 獲取
    // ============================================================================

    bool ServiceScheduler::tryGetJob(uint32_t workerIndex, Job &outJob)
    {
      // 1. 先嘗試從全局隊列獲取
      {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (!global_queue_.empty())
        {
          outJob = global_queue_.top();
          global_queue_.pop();
          return true;
        }
      }

      // 2. 嘗試從其他 worker 偷取（round-robin）
      for (uint32_t i = 1; i < worker_count_; ++i)
      {
        uint32_t victim = (workerIndex + i) % worker_count_;
        Job *stolen = nullptr;
        if (worker_queues_[victim]->steal(stolen) && stolen != nullptr)
        {
          outJob = *stolen;
          worker_stats_[workerIndex]->jobs_stolen.fetch_add(
              1, std::memory_order_relaxed);
          return true;
        }
      }

      return false;
    }

    void ServiceScheduler::wakeWorker()
    {
      queue_cv_.notify_one();
    }

    // ============================================================================
    // 統計
    // ============================================================================

    SchedulerStats ServiceScheduler::getStats() const
    {
      SchedulerStats stats;
      stats.total_threads = worker_count_ +
                            static_cast<uint32_t>(services_.size());
      stats.total_jobs_completed = total_jobs_completed_.load(
          std::memory_order_relaxed);

      // 收集服務統計
      {
        std::lock_guard<std::mutex> lock(services_mutex_);
        stats.active_services = static_cast<uint32_t>(services_.size());
        for (const auto &entry : services_)
        {
          stats.services.push_back(
              entry->stats.snapshot(
                  entry->config.name,
                  entry->active.load(std::memory_order_relaxed)));
        }
      }

      // 收集 worker 統計指針
      for (const auto &ws : worker_stats_)
      {
        stats.thread_stats.push_back(ws.get());
      }

      return stats;
    }

    ServiceStats ServiceScheduler::getServiceStats(const char *name) const
    {
      std::lock_guard<std::mutex> lock(services_mutex_);
      for (const auto &entry : services_)
      {
        if (std::string(entry->config.name) == name)
        {
          return entry->stats.snapshot(
              entry->config.name,
              entry->active.load(std::memory_order_relaxed));
        }
      }
      return ServiceStats{};
    }

    const ThreadStats *ServiceScheduler::getWorkerStats(uint32_t index) const
    {
      if (index < worker_stats_.size())
      {
        return worker_stats_[index].get();
      }
      return nullptr;
    }

  } // namespace scheduler
} // namespace crust
