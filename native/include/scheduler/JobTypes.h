/**
 * JobTypes.h — Job System 基礎類型
 *
 * 定義 Job、JobHandle、JobPriority 等核心類型。
 * JobHandle 基於 atomic counter，支持等待和依賴檢查。
 */

#ifndef CRUST_SCHEDULER_JOB_TYPES_H
#define CRUST_SCHEDULER_JOB_TYPES_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <thread>

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // JobPriority — 任務優先級
    // ============================================================================

    enum class JobPriority : uint8_t
    {
      CRITICAL = 0,  // 最高優先級（GPU fence callback 等）
      HIGH = 1,      // 高優先級（遊戲邏輯 tick）
      NORMAL = 2,    // 普通（默認）
      LOW = 3,       // 低優先級（預載入等）
      BACKGROUND = 4 // 背景任務（統計、日誌等）
    };

    // ============================================================================
    // JobHandle — 任務句柄（用於等待和依賴）
    // ============================================================================

    /**
     * 基於 shared_ptr<atomic<bool>> 的輕量句柄。
     * - isComplete()  : 非阻塞檢查
     * - wait()        : 自旋等待（短時任務）
     * - valid()       : 檢查句柄是否有效
     */
    class JobHandle
    {
    public:
      JobHandle() : completed_(nullptr) {}

      explicit JobHandle(std::shared_ptr<std::atomic<bool>> flag)
          : completed_(std::move(flag)) {}

      /// 非阻塞檢查是否完成
      bool isComplete() const
      {
        return !completed_ || completed_->load(std::memory_order_acquire);
      }

      /// 自旋等待完成（適用於短時任務）
      void wait() const
      {
        if (!completed_)
          return;
        while (!completed_->load(std::memory_order_acquire))
        {
          // Yield to avoid burning CPU
          std::this_thread::yield();
        }
      }

      /// 句柄是否有效
      bool valid() const { return completed_ != nullptr; }

      /// 標記完成（由調度器內部調用）
      void markComplete()
      {
        if (completed_)
        {
          completed_->store(true, std::memory_order_release);
        }
      }

      /// 創建一個新的未完成句柄
      static JobHandle create()
      {
        return JobHandle(std::make_shared<std::atomic<bool>>(false));
      }

    private:
      std::shared_ptr<std::atomic<bool>> completed_;
    };

    // ============================================================================
    // Job — 工作單元
    // ============================================================================

    struct Job
    {
      std::function<void()> task; // 實際工作函數
      JobPriority priority = JobPriority::NORMAL;
      JobHandle dependency; // 可選：等待此 handle 完成後才執行
      JobHandle handle;     // 此 Job 自身的完成句柄

      /// 是否準備好執行（依賴已滿足）
      bool isReady() const
      {
        return !dependency.valid() || dependency.isComplete();
      }

      /// 優先級比較（用於 priority queue，低數值 = 高優先級）
      bool operator>(const Job &other) const
      {
        return static_cast<uint8_t>(priority) > static_cast<uint8_t>(other.priority);
      }
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_JOB_TYPES_H
