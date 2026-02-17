/**
 * ThreadStats.h — 線程/服務統計信息
 *
 * 提供每線程利用率、每服務 tick 統計、全局調度器概覽。
 * 所有計數器使用 atomic 或在單線程上下文中更新，讀取時做快照。
 */

#ifndef CRUST_SCHEDULER_THREAD_STATS_H
#define CRUST_SCHEDULER_THREAD_STATS_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // ThreadStats — 每線程統計
    // ============================================================================

    struct ThreadStats
    {
      uint32_t thread_index = 0;          // 線程索引
      std::atomic<uint64_t> active_ns{0}; // 執行任務的累計時間 (ns)
      std::atomic<uint64_t> idle_ns{0};   // 空閒/等待的累計時間 (ns)
      std::atomic<uint64_t> jobs_executed{0};
      std::atomic<uint64_t> jobs_stolen{0};

      /// 利用率 (0.0 ~ 1.0)
      float utilization() const
      {
        uint64_t a = active_ns.load(std::memory_order_relaxed);
        uint64_t i = idle_ns.load(std::memory_order_relaxed);
        uint64_t total = a + i;
        return total > 0 ? static_cast<float>(a) / static_cast<float>(total) : 0.0f;
      }

      void reset()
      {
        active_ns.store(0, std::memory_order_relaxed);
        idle_ns.store(0, std::memory_order_relaxed);
        jobs_executed.store(0, std::memory_order_relaxed);
        jobs_stolen.store(0, std::memory_order_relaxed);
      }
    };

    // ============================================================================
    // ServiceStats — 每服務統計（快照，非 atomic）
    // ============================================================================

    struct ServiceStats
    {
      std::string name;
      uint64_t tick_count = 0;           // 總 tick 次數
      float avg_tick_duration_ms = 0.0f; // 平均 tick 耗時
      float max_tick_duration_ms = 0.0f; // 最大 tick 耗時
      uint32_t overrun_count = 0;        // 超時次數
      float utilization = 0.0f;          // 利用率
      bool running = false;              // 是否在運行
    };

    // ============================================================================
    // ServiceStatsCollector — 服務內部使用的統計收集器
    // ============================================================================

    class ServiceStatsCollector
    {
    public:
      void recordTick(std::chrono::nanoseconds duration, std::chrono::nanoseconds interval)
      {
        tick_count_++;
        float ms = static_cast<float>(duration.count()) / 1e6f;

        // 滑動平均
        if (tick_count_ == 1)
        {
          avg_tick_ms_ = ms;
        }
        else
        {
          constexpr float alpha = 0.05f; // EMA 衰減因子
          avg_tick_ms_ = avg_tick_ms_ * (1.0f - alpha) + ms * alpha;
        }

        if (ms > max_tick_ms_)
          max_tick_ms_ = ms;

        float interval_ms = static_cast<float>(interval.count()) / 1e6f;
        if (ms > interval_ms)
          overrun_count_++;

        total_active_ns_ += static_cast<uint64_t>(duration.count());
        total_elapsed_ns_ += static_cast<uint64_t>(interval.count());
      }

      ServiceStats snapshot(const std::string &name, bool running) const
      {
        ServiceStats s;
        s.name = name;
        s.tick_count = tick_count_;
        s.avg_tick_duration_ms = avg_tick_ms_;
        s.max_tick_duration_ms = max_tick_ms_;
        s.overrun_count = overrun_count_;
        s.utilization = total_elapsed_ns_ > 0
                            ? static_cast<float>(total_active_ns_) / static_cast<float>(total_elapsed_ns_)
                            : 0.0f;
        s.running = running;
        return s;
      }

      void reset()
      {
        tick_count_ = 0;
        avg_tick_ms_ = 0.0f;
        max_tick_ms_ = 0.0f;
        overrun_count_ = 0;
        total_active_ns_ = 0;
        total_elapsed_ns_ = 0;
      }

    private:
      uint64_t tick_count_ = 0;
      float avg_tick_ms_ = 0.0f;
      float max_tick_ms_ = 0.0f;
      uint32_t overrun_count_ = 0;
      uint64_t total_active_ns_ = 0;
      uint64_t total_elapsed_ns_ = 0;
    };

    // ============================================================================
    // SchedulerStats — 全局調度器統計快照
    // ============================================================================

    struct SchedulerStats
    {
      uint32_t total_threads = 0;
      uint32_t active_services = 0;
      uint64_t total_jobs_completed = 0;
      std::vector<ServiceStats> services;
      std::vector<ThreadStats *> thread_stats; // 指向 worker 統計的指針
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_THREAD_STATS_H
