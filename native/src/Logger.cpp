/**
 * Logger - C++ 日志管理器实现
 */

#include "Logger.h"
#include <cstdio>
#include <cstring>

namespace crust {

Logger::Logger() : callback_(nullptr), minLevel_(LogLevel::LOG_INFO) {
}

Logger::~Logger() {
}

Logger& Logger::instance() {
    static Logger instance;
    return instance;
}

void Logger::setCallback(LogCallback callback) {
    std::lock_guard<std::mutex> lock(mutex_);
    callback_ = callback;
}

void Logger::setLevel(LogLevel level) {
    std::lock_guard<std::mutex> lock(mutex_);
    minLevel_ = level;
}

LogLevel Logger::getLevel() const {
    return minLevel_;
}

void Logger::log(LogLevel level, const char* category, const char* format, ...) {
    // 检查日志级别
    if (static_cast<int>(level) < static_cast<int>(minLevel_)) {
        return;
    }
    
    // 格式化消息
    char buffer[4096];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    
    // 调用回调
    std::lock_guard<std::mutex> lock(mutex_);
    if (callback_) {
        callback_(static_cast<int>(level), category, buffer);
    }
}

void Logger::logMessage(LogLevel level, const char* category, const char* message) {
    // 检查日志级别
    if (static_cast<int>(level) < static_cast<int>(minLevel_)) {
        return;
    }
    
    // 检查回调是否设置
    if (!callback_) {
        return;
    }
    
    // 调用回调
    std::lock_guard<std::mutex> lock(mutex_);
    if (callback_) {
        callback_(static_cast<int>(level), category, message);
    }
}

std::string Logger::format(const char* fmt, ...) {
    char buffer[4096];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    return std::string(buffer);
}

} // namespace crust
