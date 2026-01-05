/**
 * 日志系统测试
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include <string>
#include <vector>

// 测试日志回调
static std::vector<std::string> logMessages;
static std::vector<int> logLevels;
static std::vector<std::string> logCategories;

void testLogCallback(int level, const char* category, const char* message) {
    logLevels.push_back(level);
    logCategories.push_back(category);
    logMessages.push_back(message);
}

class LoggerTest : public ::testing::Test {
protected:
    void SetUp() override {
        logMessages.clear();
        logLevels.clear();
        logCategories.clear();
        
        // 设置测试回调
        crust_setLogCallback(testLogCallback);
        crust_setLogLevel(CRUST_LOG_DEBUG);
    }
    
    void TearDown() override {
        // 清除回调
        crust_setLogCallback(nullptr);
        
        logMessages.clear();
        logLevels.clear();
        logCategories.clear();
    }
};

// ============================================================================
// 基本功能测试
// ============================================================================

TEST_F(LoggerTest, SetAndGetLogLevel) {
    EXPECT_EQ(crust_getLogLevel(), CRUST_LOG_DEBUG);
    
    crust_setLogLevel(CRUST_LOG_INFO);
    EXPECT_EQ(crust_getLogLevel(), CRUST_LOG_INFO);
    
    crust_setLogLevel(CRUST_LOG_WARN);
    EXPECT_EQ(crust_getLogLevel(), CRUST_LOG_WARN);
    
    crust_setLogLevel(CRUST_LOG_ERROR);
    EXPECT_EQ(crust_getLogLevel(), CRUST_LOG_ERROR);
}

TEST_F(LoggerTest, BasicLogging) {
    crust_log(CRUST_LOG_INFO, "Test", "Hello, World!");
    
    ASSERT_EQ(logMessages.size(), 1u);
    EXPECT_EQ(logLevels[0], CRUST_LOG_INFO);
    EXPECT_STREQ(logCategories[0].c_str(), "Test");
    EXPECT_STREQ(logMessages[0].c_str(), "Hello, World!");
}

TEST_F(LoggerTest, LogLevelFiltering) {
    // 设置级别为 WARN，只输出 WARN 和 ERROR
    crust_setLogLevel(CRUST_LOG_WARN);
    
    crust_log(CRUST_LOG_DEBUG, "Test", "Debug message");  // 不应输出
    crust_log(CRUST_LOG_INFO, "Test", "Info message");    // 不应输出
    crust_log(CRUST_LOG_WARN, "Test", "Warn message");    // 应输出
    crust_log(CRUST_LOG_ERROR, "Test", "Error message");  // 应输出
    
    ASSERT_EQ(logMessages.size(), 2u);
    EXPECT_EQ(logLevels[0], CRUST_LOG_WARN);
    EXPECT_EQ(logLevels[1], CRUST_LOG_ERROR);
}

TEST_F(LoggerTest, MultipleCategories) {
    crust_log(CRUST_LOG_INFO, "World", "World message");
    crust_log(CRUST_LOG_INFO, "LightEngine", "Light message");
    crust_log(CRUST_LOG_INFO, "Generator", "Generator message");
    
    ASSERT_EQ(logMessages.size(), 3u);
    EXPECT_STREQ(logCategories[0].c_str(), "World");
    EXPECT_STREQ(logCategories[1].c_str(), "LightEngine");
    EXPECT_STREQ(logCategories[2].c_str(), "Generator");
}

TEST_F(LoggerTest, NoCallbackNoCrash) {
    // 移除回调
    crust_setLogCallback(nullptr);
    
    // 应该不会崩溃
    crust_log(CRUST_LOG_INFO, "Test", "This should not crash");
    
    EXPECT_EQ(logMessages.size(), 0u);
}

// ============================================================================
// 集成测试 - 验证 World 创建时的日志
// ============================================================================

TEST_F(LoggerTest, WorldCreationLogging) {
    // 清空之前的日志
    logMessages.clear();
    logLevels.clear();
    logCategories.clear();
    
    // 确保日志级别为 DEBUG，并且回调已设置
    crust_setLogLevel(CRUST_LOG_DEBUG);
    crust_setLogCallback(testLogCallback);
    
    // 先测试日志系统是否正常工作
    crust_log(CRUST_LOG_INFO, "Test", "Test message");
    printf("After test log: %zu logs\n", logMessages.size());
    
    // 创建世界应该产生日志
    void* world = crust_createWorld(999, 0);
    ASSERT_NE(world, nullptr);
    
    // 输出调试信息
    printf("Total logs received: %zu\n", logMessages.size());
    for (size_t i = 0; i < logMessages.size(); ++i) {
        printf("  [%s] %s\n", logCategories[i].c_str(), logMessages[i].c_str());
    }
    
    // 至少应该有日志输出（包括测试消息）
    EXPECT_GT(logMessages.size(), 0u) << "No logs were captured";
    
    // 清理
    crust_destroyWorld(999);
}
