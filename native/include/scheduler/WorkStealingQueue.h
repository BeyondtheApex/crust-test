/**
 * WorkStealingQueue.h — Lock-free 工作竊取雙端隊列
 *
 * Chase-Lev work-stealing deque 的簡化實現。
 * - 擁有者線程從 bottom 推入/彈出（LIFO，cache 友好）
 * - 竊取者從 top 偷取（FIFO）
 *
 * 參考: "Dynamic Circular Work-Stealing Deque" (Chase & Lev, 2005)
 */

#ifndef CRUST_SCHEDULER_WORK_STEALING_QUEUE_H
#define CRUST_SCHEDULER_WORK_STEALING_QUEUE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace crust
{
  namespace scheduler
  {

    /**
     * 固定大小的 work-stealing 隊列。
     * T 必須是可平凡複製的類型（如指針或小結構體）。
     *
     * @tparam T      元素類型
     * @tparam LOG_N  容量 = 2^LOG_N（默認 12 = 4096 個元素）
     */
    template <typename T, size_t LOG_N = 12>
    class WorkStealingQueue
    {
      static constexpr size_t CAPACITY = 1ULL << LOG_N;
      static constexpr size_t MASK = CAPACITY - 1;

    public:
      WorkStealingQueue() : buffer_(CAPACITY), top_(0), bottom_(0) {}

      /// 擁有者線程推入（只能由擁有者線程調用）
      bool push(const T &item)
      {
        int64_t b = bottom_.load(std::memory_order_relaxed);
        int64_t t = top_.load(std::memory_order_acquire);

        if (b - t >= static_cast<int64_t>(CAPACITY))
        {
          return false; // 隊列滿
        }

        buffer_[static_cast<size_t>(b & MASK)] = item;
        // 確保 item 寫入在 bottom 更新之前對其他線程可見
        bottom_.store(b + 1, std::memory_order_release);
        return true;
      }

      /// 擁有者線程彈出（LIFO，只能由擁有者線程調用）
      bool pop(T &out)
      {
        int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
        bottom_.store(b, std::memory_order_relaxed);

        // Full fence 確保 bottom 更新對竊取者可見
        std::atomic_thread_fence(std::memory_order_seq_cst);

        int64_t t = top_.load(std::memory_order_relaxed);

        if (t <= b)
        {
          // 隊列非空
          out = buffer_[static_cast<size_t>(b & MASK)];

          if (t == b)
          {
            // 最後一個元素，需要與竊取者競爭
            if (!top_.compare_exchange_strong(
                    t, t + 1,
                    std::memory_order_seq_cst,
                    std::memory_order_relaxed))
            {
              // 竊取者搶先了
              bottom_.store(t + 1, std::memory_order_relaxed);
              return false;
            }
            bottom_.store(t + 1, std::memory_order_relaxed);
          }
          return true;
        }

        // 隊列為空
        bottom_.store(t, std::memory_order_relaxed);
        return false;
      }

      /// 竊取者偷取（FIFO，可由任意線程調用）
      bool steal(T &out)
      {
        int64_t t = top_.load(std::memory_order_acquire);

        // Fence 確保讀取 top 和 bottom 的順序
        std::atomic_thread_fence(std::memory_order_seq_cst);

        int64_t b = bottom_.load(std::memory_order_acquire);

        if (t >= b)
        {
          return false; // 空隊列
        }

        out = buffer_[static_cast<size_t>(t & MASK)];

        if (!top_.compare_exchange_strong(
                t, t + 1,
                std::memory_order_seq_cst,
                std::memory_order_relaxed))
        {
          // 其他竊取者或擁有者搶先了
          return false;
        }

        return true;
      }

      /// 當前大小（近似值，用於統計）
      size_t size() const
      {
        int64_t b = bottom_.load(std::memory_order_relaxed);
        int64_t t = top_.load(std::memory_order_relaxed);
        return static_cast<size_t>(b > t ? b - t : 0);
      }

      bool empty() const { return size() == 0; }

      static constexpr size_t capacity() { return CAPACITY; }

    private:
      std::vector<T> buffer_;
      std::atomic<int64_t> top_;
      std::atomic<int64_t> bottom_;
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_WORK_STEALING_QUEUE_H
