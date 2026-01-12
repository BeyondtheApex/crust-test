/**
 * Logger - C++ 日志管理器
 * 
 * 提供统一的日志接口，支持回调到 JVM
 */

#ifndef CRUST_LOGGER_H
#define CRUST_LOGGER_H

#include "crust_core.h"
#include <string>
#include <mutex>
#include <cstdarg>

namespace crust {

// Windows.h 定义了 ERROR 宏，需要取消定义以避免与 LogLevel::ERROR 冲突
#ifdef ERROR
#undef ERROR
#endif

/**
 * 日志级别
 */
enum class LogLevel {
    LOG_DEBUG = 0,
    LOG_INFO = 1,
    LOG_WARN = 2,
    LOG_ERROR = 3
};

/**
 * 日志回调函数类型
 */
using LogCallback = void(*)(int level, const char* category, const char* message);

/**
 * Logger 单例类
 */
class Logger {
public:
    /**
     * 获取 Logger 单例
     */
    static Logger& instance();
    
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
     * 输出日志（格式化字符串）
     * 
     * @param level 日志级别
     * @param category 日志类别
     * @param format 格式化字符串
     * @param ... 可变参数
     */
    void log(LogLevel level, const char* category, const char* format, ...);
    
    /**
     * 输出日志（字符串）
     * 
     * @param level 日志级别
     * @param category 日志类别
     * @param message 日志消息
     */
    void logMessage(LogLevel level, const char* category, const char* message);
    
    /**
     * 辅助方法：格式化字符串
     */
    static std::string format(const char* fmt, ...);
    
private:
    Logger();
    ~Logger();
    
    // 禁用拷贝和赋值
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    
    LogCallback callback_;
    LogLevel minLevel_;
    std::mutex mutex_;
};

// ============================================================================
// 便捷宏定义
// ============================================================================

#define LOG_DEBUG(category, ...) \
    crust::Logger::instance().log(crust::LogLevel::LOG_DEBUG, category, __VA_ARGS__)

#define LOG_INFO(category, ...) \
    crust::Logger::instance().log(crust::LogLevel::LOG_INFO, category, __VA_ARGS__)

#define LOG_WARN(category, ...) \
    crust::Logger::instance().log(crust::LogLevel::LOG_WARN, category, __VA_ARGS__)

#define LOG_ERROR(category, ...) \
    crust::Logger::instance().log(crust::LogLevel::LOG_ERROR, category, __VA_ARGS__)

} // namespace crust

#endif // CRUST_LOGGER_H
