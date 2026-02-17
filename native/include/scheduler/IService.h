/**
 * IService.h — 服務介面與循環配置
 *
 * 每個子系統（GPU、IPC、IO、邏輯等）實現 IService 介面，
 * 註冊到 ServiceScheduler 後由調度器管理其線程和循環。
 */

#ifndef CRUST_SCHEDULER_ISERVICE_H
#define CRUST_SCHEDULER_ISERVICE_H

#include <cstdint>
#include <chrono>

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // LoopConfig — 循環配置
    // ============================================================================

    struct LoopConfig
    {
      uint32_t interval_ms = 16;    // 目標間隔 (ms)，0 = 盡可能快
      bool dedicated_thread = true; // true = 專用線程, false = 共享池
      int cpu_affinity = -1;        // CPU 親和性 (-1 = 自動)
      const char *name = "unnamed"; // 調試名稱（用於統計和日誌）
      bool allow_overrun = false;   // true = 允許 tick 超時不跳幀
    };

    // ============================================================================
    // IService — 服務介面
    // ============================================================================

    /**
     * 所有需要調度器管理的子系統必須實現此介面。
     *
     * 生命周期:
     *   1. 構造 + registerDedicatedService()
     *   2. onStart() — 調度器啟動時調用（在服務線程上）
     *   3. onTick(dt) — 每次循環調用（在服務線程上）
     *   4. onStop()  — 調度器停止時調用（在服務線程上）
     *
     * 線程安全:
     *   - onStart/onTick/onStop 保證在同一線程上序列調用
     *   - 如需跨線程通信，使用 JobHandle 或 atomic
     */
    class IService
    {
    public:
      virtual ~IService() = default;

      /// 服務名稱（用於統計和日誌）
      virtual const char *name() const = 0;

      /// 服務啟動時調用（在服務線程上）
      virtual void onStart() {}

      /// 每次循環調用。dt = 距上次調用的實際時間 (秒)
      virtual void onTick(float dt) = 0;

      /// 服務停止前調用（在服務線程上）
      virtual void onStop() {}

      /// 是否有待處理的工作（用於優化空閒等待）
      virtual bool hasWork() const { return true; }
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_ISERVICE_H
