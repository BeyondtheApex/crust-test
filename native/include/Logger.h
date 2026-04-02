/**
 * Logger - C++ 日志管理器
 *
 * 提供统一的日志接口，支持回调到 JVM
 * 支援 {} 佔位符格式化（類似 fmt/spdlog）
 */

#ifndef CRUST_LOGGER_H
#define CRUST_LOGGER_H

#include "crust_core.h"
#include <string>
#include <mutex>
#include <cstdarg>
#include <cstdio>
#include <sstream>
#include <iomanip>
#include <type_traits>
#include <cctype>
#include <algorithm>

namespace crust
{

// Windows.h 定义了 ERROR 宏，需要取消定义以避免与 LogLevel::ERROR 冲突
#ifdef ERROR
#undef ERROR
#endif

  /**
   * 日志级别
   */
  enum class LogLevel
  {
    LOG_DEBUG = 0,
    LOG_INFO = 1,
    LOG_WARN = 2,
    LOG_ERROR = 3
  };

  /**
   * 日志回调函数类型
   */
  using LogCallback = void (*)(int level, const char *category, const char *message);

  /**
   * Logger 单例类
   *
   * 支援兩種格式化風格：
   * 1. {} 佔位符（fmt/spdlog 風格）
   * 2. %d, %s 等（printf 風格）
   */
  class Logger
  {
  public:
    /**
     * 获取 Logger 单例
     */
    static Logger &instance();

    /**
     * 设置日志回调函数
     * @param callback 回调函数指针，nullptr 表示禁用日志
     */
    void setCallback(LogCallback callback);

    /**
     * 设置最小日志级别
     * @param level 最小日志级别
     */
    void setLevel(LogLevel level);

    /**
     * 获取当前日志级别
     */
    LogLevel getLevel() const;

    /**
     * 输出日志（支援 {} 佔位符和 printf 風格格式化）
     *
     * @param level 日志级别
     * @param category 日志类别
     * @param format 格式化字符串
     * @param args 可变参数
     */
    template <typename... Args>
    void log(LogLevel level, const char *category, const char *format, Args &&...args)
    {
      // 检查日志级别
      if (static_cast<int>(level) < static_cast<int>(minLevel_))
      {
        return;
      }

      // 根據格式字串類型選擇格式化方法
      std::string message;
      if (hasBraceFormat(format))
      {
        // 使用 {} 風格格式化
        message = formatBrace(format, std::forward<Args>(args)...);
      }
      else
      {
        // 使用 printf 風格格式化
        message = formatPrintf(format, std::forward<Args>(args)...);
      }

      // 调用回调
      std::lock_guard<std::mutex> lock(mutex_);
      if (callback_)
      {
        callback_(static_cast<int>(level), category, message.c_str());
      }
    }

    /**
     * 输出日志（字符串，无格式化）
     *
     * @param level 日志级别
     * @param category 日志类别
     * @param message 日志消息
     */
    void logMessage(LogLevel level, const char *category, const char *message);

    /**
     * 辅助方法：printf 风格格式化字符串
     */
    static std::string format(const char *fmt, ...);

  private:
    Logger();
    ~Logger();

    // 禁用拷贝和赋值
    Logger(const Logger &) = delete;
    Logger &operator=(const Logger &) = delete;

    // 檢測格式字串是否包含 {} 佔位符
    static bool hasBraceFormat(const char *format)
    {
      const char *ptr = format;
      while (*ptr)
      {
        if (*ptr == '{' && (*(ptr + 1) == '}' || *(ptr + 1) == ':'))
        {
          return true;
        }
        ++ptr;
      }
      return false;
    }

    // ========== {} 風格格式化 ==========

    static std::string formatBrace(const char *format)
    {
      return std::string(format);
    }

    template <typename T, typename... Rest>
    static std::string formatBrace(const char *format, T &&first, Rest &&...rest)
    {
      std::ostringstream oss;
      const char *ptr = format;

      while (*ptr)
      {
        if (*ptr == '{' && *(ptr + 1) == '}')
        {
          // 找到 {} 佔位符，輸出參數值
          formatValue(oss, std::forward<T>(first));
          ptr += 2;
          // 遞迴處理剩餘的參數和格式字串
          oss << formatBrace(ptr, std::forward<Rest>(rest)...);
          return oss.str();
        }
        else if (*ptr == '{' && *(ptr + 1) == ':')
        {
          // 處理 {:.2f} 等格式
          const char *end = ptr + 2;
          while (*end && *end != '}')
            end++;
          if (*end == '}')
          {
            // 提取格式說明符
            std::string spec(ptr + 2, end);
            formatValueWithSpec(oss, spec, std::forward<T>(first));
            ptr = end + 1;
            oss << formatBrace(ptr, std::forward<Rest>(rest)...);
            return oss.str();
          }
        }
        oss << *ptr++;
      }
      return oss.str();
    }

    // 輸出單個值
    template <typename T>
    static void formatValue(std::ostringstream &oss, T &&value)
    {
      oss << std::forward<T>(value);
    }

    // 輸出帶格式的值
    template <typename T>
    static void formatValueWithSpec(std::ostringstream &oss, const std::string &spec, T &&value)
    {
      // 解析格式說明符，例如 ".2f"
      if (!spec.empty() && spec[0] == '.')
      {
        size_t pos = 1;
        int precision = 0;
        while (pos < spec.size() && std::isdigit(spec[pos]))
        {
          precision = precision * 10 + (spec[pos] - '0');
          pos++;
        }
        if (pos < spec.size() && spec[pos] == 'f')
        {
          oss << std::fixed;
          oss.precision(precision);
        }
      }
      oss << std::forward<T>(value);
    }

    // ========== printf 風格格式化 ==========

    template <typename... Args>
    static std::string formatPrintf(const char *format, Args &&...args)
    {
      // 使用 snprintf 來格式化
      char buffer[4096];
#ifdef _MSC_VER
      int len = _snprintf_s(buffer, sizeof(buffer), _TRUNCATE, format, args...);
#else
// 禁用格式字串安全警告
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-security"
      int len = snprintf(buffer, sizeof(buffer), format, args...);
#pragma GCC diagnostic pop
#endif
      if (len < 0)
      {
        return std::string(format); // 格式化失敗，返回原始字串
      }
      return std::string(buffer, (std::min)(len, static_cast<int>(sizeof(buffer) - 1)));
    }

    LogCallback callback_;
    LogLevel minLevel_;
    std::mutex mutex_;
  };

  // ============================================================================
  // 便捷宏定义 (支援 CRUST_MIN_LOG_LEVEL 編譯期消除)
  // ============================================================================

#ifndef CRUST_MIN_LOG_LEVEL
#define CRUST_MIN_LOG_LEVEL 0
#endif

#if CRUST_MIN_LOG_LEVEL <= 0
#define LOG_DEBUG(category, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_DEBUG, category, __VA_ARGS__)
#else
#define LOG_DEBUG(category, ...) ((void)0)
#endif

#if CRUST_MIN_LOG_LEVEL <= 1
#define LOG_INFO(category, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_INFO, category, __VA_ARGS__)
#else
#define LOG_INFO(category, ...) ((void)0)
#endif

#if CRUST_MIN_LOG_LEVEL <= 2
#define LOG_WARN(category, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_WARN, category, __VA_ARGS__)
#else
#define LOG_WARN(category, ...) ((void)0)
#endif

#if CRUST_MIN_LOG_LEVEL <= 3
#define LOG_ERROR(category, ...) \
  crust::Logger::instance().log(crust::LogLevel::LOG_ERROR, category, __VA_ARGS__)
#else
#define LOG_ERROR(category, ...) ((void)0)
#endif

} // namespace crust

#endif // CRUST_LOGGER_H
