/**
 * Memory Allocator - mimalloc 包装层
 *
 * 提供统一的内存分配接口
 *
 * 当 CRUST_USE_MIMALLOC 定义时使用 mimalloc
 * 否则使用标准 malloc/free
 */

#ifndef CRUST_MEMORY_ALLOCATOR_H
#define CRUST_MEMORY_ALLOCATOR_H

// 防止 Windows.h 的 min/max 宏干扰 STL
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <cstddef>
#include <cstdlib>
#include <cstring> // for std::memcpy
#include <new>     // for std::bad_alloc
#include <atomic>  // for std::atomic_flag (SpinLock)
#include <thread>  // for std::this_thread::yield
#include <limits>  // for std::numeric_limits

#ifdef _MSC_VER
#include <intrin.h> // for _mm_pause
#endif

#ifdef CRUST_USE_MIMALLOC
#include <mimalloc.h>
#endif

namespace crust
{
  namespace memory
  {

    /**
     * 分配内存
     */
    inline void *allocate(size_t size)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_malloc(size);
#else
      return std::malloc(size);
#endif
    }

    /**
     * 释放内存
     */
    inline void deallocate(void *ptr)
    {
#ifdef CRUST_USE_MIMALLOC
      mi_free(ptr);
#else
      std::free(ptr);
#endif
    }

    /**
     * 重新分配内存
     */
    inline void *reallocate(void *ptr, size_t new_size)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_realloc(ptr, new_size);
#else
      return std::realloc(ptr, new_size);
#endif
    }

    /**
     * 分配对齐内存
     *
     * @note std::aligned_alloc 要求 size 必须是 alignment 的倍数
     *       mimalloc 和 _aligned_malloc 会自动向上取整
     */
    inline void *allocate_aligned(size_t size, size_t alignment)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_malloc_aligned(size, alignment);
#elif defined(_WIN32)
      return _aligned_malloc(size, alignment);
#else
      // std::aligned_alloc 要求 size 是 alignment 的倍数，需手动向上取整
      size_t aligned_size = (size + alignment - 1) / alignment * alignment;
      return std::aligned_alloc(alignment, aligned_size);
#endif
    }

    /**
     * 释放对齐内存
     */
    inline void deallocate_aligned(void *ptr)
    {
#ifdef CRUST_USE_MIMALLOC
      mi_free(ptr);
#elif defined(_WIN32)
      _aligned_free(ptr);
#else
      std::free(ptr);
#endif
    }

    /**
     * 重新分配对齐内存
     *
     * @note 标准库没有 aligned_realloc，需手动实现
     */
    inline void *reallocate_aligned(void *ptr, size_t new_size, size_t alignment)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_realloc_aligned(ptr, new_size, alignment);
#elif defined(_WIN32)
      return _aligned_realloc(ptr, new_size, alignment);
#else
      // 标准库无 aligned_realloc，需手动实现
      if (!ptr)
      {
        return allocate_aligned(new_size, alignment);
      }
      if (new_size == 0)
      {
        deallocate_aligned(ptr);
        return nullptr;
      }
      void *new_ptr = allocate_aligned(new_size, alignment);
      if (new_ptr)
      {
        // 无法知道旧指针的大小，假设调用者保证 new_size >= old_size
        std::memcpy(new_ptr, ptr, new_size);
        deallocate_aligned(ptr);
      }
      return new_ptr;
#endif
    }

    /**
     * 分配清零内存
     */
    inline void *allocate_zeroed(size_t size)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_zalloc(size);
#else
      return std::calloc(1, size);
#endif
    }

    /**
     * 分配清零的数组内存
     */
    inline void *allocate_array(size_t count, size_t elem_size)
    {
#ifdef CRUST_USE_MIMALLOC
      return mi_calloc(count, elem_size);
#else
      return std::calloc(count, elem_size);
#endif
    }

    /**
     * 分配 C++ 对象内存（用于自定义 operator new）
     */
    inline void *allocate_object(size_t size)
    {
#ifdef CRUST_USE_MIMALLOC
      void *p = mi_malloc(size);
      if (!p)
        throw std::bad_alloc();
      return p;
#else
      void *p = std::malloc(size);
      if (!p)
        throw std::bad_alloc();
      return p;
#endif
    }

    /**
     * 释放 C++ 对象内存（用于自定义 operator delete）
     */
    inline void deallocate_object(void *ptr) noexcept
    {
#ifdef CRUST_USE_MIMALLOC
      mi_free(ptr);
#else
      std::free(ptr);
#endif
    }

    // ============================================================================
    // STL 兼容分配器 - 用于 std::vector 等容器
    // ============================================================================

    /**
     * STL 兼容的内存分配器
     *
     * 使用方式：
     *   std::vector<int, crust::memory::Allocator<int>> vec;
     *   crust::memory::Vector<int> vec;  // 使用别名更简洁
     *
     * 优点：
     * - 所有 STL 容器分配都通过此包装
     * - 未来可轻松替换底层分配器
     * - 统一代码风格
     */
    template <typename T>
    class Allocator
    {
    public:
      using value_type = T;
      using size_type = std::size_t;
      using difference_type = std::ptrdiff_t;
      using propagate_on_container_move_assignment = std::true_type;
      using is_always_equal = std::true_type;

      constexpr Allocator() noexcept = default;
      constexpr Allocator(const Allocator &) noexcept = default;

      template <typename U>
      constexpr Allocator(const Allocator<U> &) noexcept {}

      [[nodiscard]] T *allocate(size_type n)
      {
        if (n > (std::numeric_limits<size_type>::max)() / sizeof(T))
        {
          throw std::bad_alloc();
        }
        void *ptr = memory::allocate(n * sizeof(T));
        if (!ptr)
        {
          throw std::bad_alloc();
        }
        return static_cast<T *>(ptr);
      }

      void deallocate(T *ptr, [[maybe_unused]] size_type n) noexcept
      {
        memory::deallocate(ptr);
      }

      template <typename U>
      bool operator==(const Allocator<U> &) const noexcept { return true; }

      template <typename U>
      bool operator!=(const Allocator<U> &) const noexcept { return false; }
    };

  } // namespace memory

  // ============================================================================
  // STL 容器类型别名 - 便捷使用
  // ============================================================================

  // 前置声明避免包含头文件
} // namespace crust

#include <vector>
#include <string>
#include <deque>
#include <list>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace crust
{
  namespace memory
  {

    /// std::vector 使用 crust 分配器
    template <typename T>
    using Vector = std::vector<T, Allocator<T>>;

    /// std::basic_string 使用 crust 分配器
    template <typename CharT, typename Traits = std::char_traits<CharT>>
    using BasicString = std::basic_string<CharT, Traits, Allocator<CharT>>;

    using String = BasicString<char>;
    using WString = BasicString<wchar_t>;

    /// std::deque 使用 crust 分配器
    template <typename T>
    using Deque = std::deque<T, Allocator<T>>;

    /// std::list 使用 crust 分配器
    template <typename T>
    using List = std::list<T, Allocator<T>>;

    /// std::set 使用 crust 分配器
    template <typename Key, typename Compare = std::less<Key>>
    using Set = std::set<Key, Compare, Allocator<Key>>;

    /// std::map 使用 crust 分配器
    template <typename Key, typename Value, typename Compare = std::less<Key>>
    using Map = std::map<Key, Value, Compare, Allocator<std::pair<const Key, Value>>>;

    /// std::unordered_set 使用 crust 分配器
    template <typename Key, typename Hash = std::hash<Key>, typename Equal = std::equal_to<Key>>
    using UnorderedSet = std::unordered_set<Key, Hash, Equal, Allocator<Key>>;

    /// std::unordered_map 使用 crust 分配器
    template <typename Key, typename Value, typename Hash = std::hash<Key>, typename Equal = std::equal_to<Key>>
    using UnorderedMap = std::unordered_map<Key, Value, Hash, Equal, Allocator<std::pair<const Key, Value>>>;

  } // namespace memory

  // ============================================================================
  // SpinLock - 轻量级自旋锁 (1 字节)
  // ============================================================================

  /**
   * 基于 std::atomic_flag 的自旋锁
   *
   * 优点:
   * - 仅 1 字节 vs std::mutex 40-80 字节
   * - 无系统调用开销
   * - 适合极短临界区（如 Tick/Entity 操作）
   *
   * 注意:
   * - 不适合长时间持有锁的场景
   * - 不适合高争用场景
   */
  class SpinLock
  {
  public:
    SpinLock() noexcept = default; // 使用默认构造，std::atomic_flag 默认清除

    // 禁止拷贝和移动
    SpinLock(const SpinLock &) = delete;
    SpinLock &operator=(const SpinLock &) = delete;
    SpinLock(SpinLock &&) = delete;
    SpinLock &operator=(SpinLock &&) = delete;

    void lock() noexcept
    {
      while (flag_.test_and_set(std::memory_order_acquire))
      {
        // 自旋等待，使用 CPU hint 指令减少功耗和总线争用
        cpu_relax();
      }
    }

    void unlock() noexcept
    {
      flag_.clear(std::memory_order_release);
    }

    bool try_lock() noexcept
    {
      return !flag_.test_and_set(std::memory_order_acquire);
    }

  private:
    std::atomic_flag flag_ = ATOMIC_FLAG_INIT;

    /**
     * CPU 自旋等待提示
     * - x86: PAUSE 指令 (减少流水线功耗，避免内存序违规惩罚)
     * - ARM64: YIELD 指令 (提示 CPU 当前线程在等待)
     * - ARM32: NOP (无专用指令)
     * - 其他: yield() 系统调用 (fallback)
     */
    static inline void cpu_relax() noexcept
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
      // MSVC x86/x64
      _mm_pause();
#elif defined(_MSC_VER) && defined(_M_ARM64)
      // MSVC ARM64
      __yield();
#elif defined(__x86_64__) || defined(__i386__)
      // GCC/Clang x86
      __builtin_ia32_pause();
#elif defined(__aarch64__)
      // GCC/Clang ARM64: YIELD 指令
      __asm__ __volatile__("yield" ::: "memory");
#elif defined(__arm__)
      // GCC/Clang ARM32: 使用 WFE (Wait For Event) 比 NOP 更好
      // 但 WFE 需要 SEV 配对，所以用 ISB 作为内存屏障
      __asm__ __volatile__("isb" ::: "memory");
#else
      // 其他平台 fallback
      std::this_thread::yield();
#endif
    }
  };

  /**
   * RAII 风格的锁保护器
   */
  class SpinLockGuard
  {
  public:
    explicit SpinLockGuard(SpinLock &lock) noexcept : lock_(lock)
    {
      lock_.lock();
    }

    ~SpinLockGuard() noexcept
    {
      lock_.unlock();
    }

    // 禁止拷贝和移动
    SpinLockGuard(const SpinLockGuard &) = delete;
    SpinLockGuard &operator=(const SpinLockGuard &) = delete;

  private:
    SpinLock &lock_;
  };

} // namespace crust

#endif // CRUST_MEMORY_ALLOCATOR_H
