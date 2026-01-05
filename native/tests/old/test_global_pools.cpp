/**
 * GlobalPools 单元测试
 */

#include <gtest/gtest.h>
#include "memory/GlobalPools.h"

using namespace crust;

class GlobalPoolsTest : public ::testing::Test {
protected:
    void SetUp() override {
        GlobalPools::getInstance().initialize();
    }
    
    void TearDown() override {
        GlobalPools::getInstance().cleanup();
    }
};

TEST_F(GlobalPoolsTest, EmptyAir) {
    const uint16_t* air = GlobalPools::getInstance().getEmptyAir();
    
    ASSERT_NE(air, nullptr);
    
    // 验证全是 0
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        EXPECT_EQ(air[i], 0);
    }
}

TEST_F(GlobalPoolsTest, SolidStone) {
    const uint16_t* stone = GlobalPools::getInstance().getUniformBlock(1);
    
    ASSERT_NE(stone, nullptr);
    
    // 验证全是 1
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        EXPECT_EQ(stone[i], 1);
    }
}

TEST_F(GlobalPoolsTest, UniformBlock) {
    const uint16_t* block42 = GlobalPools::getInstance().getUniformBlock(42);
    
    ASSERT_NE(block42, nullptr);
    
    // 验证全是 42
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        EXPECT_EQ(block42[i], 42);
    }
}

TEST_F(GlobalPoolsTest, UniformBlock_Cached) {
    const uint16_t* first = GlobalPools::getInstance().getUniformBlock(100);
    const uint16_t* second = GlobalPools::getInstance().getUniformBlock(100);
    
    // 应该返回相同的指针 (缓存)
    EXPECT_EQ(first, second);
}

TEST_F(GlobalPoolsTest, UniformBlock_Different) {
    const uint16_t* block100 = GlobalPools::getInstance().getUniformBlock(100);
    const uint16_t* block200 = GlobalPools::getInstance().getUniformBlock(200);
    
    // 不同的 blockId 应该有不同的指针
    EXPECT_NE(block100, block200);
    
    // 验证内容
    EXPECT_EQ(block100[0], 100);
    EXPECT_EQ(block200[0], 200);
}

TEST_F(GlobalPoolsTest, CacheSize) {
    EXPECT_EQ(GlobalPools::getInstance().getUniformCacheSize(), 0);
    
    GlobalPools::getInstance().getUniformBlock(10);
    EXPECT_EQ(GlobalPools::getInstance().getUniformCacheSize(), 1);
    
    GlobalPools::getInstance().getUniformBlock(20);
    EXPECT_EQ(GlobalPools::getInstance().getUniformCacheSize(), 2);
    
    // 重复访问不应增加缓存
    GlobalPools::getInstance().getUniformBlock(10);
    EXPECT_EQ(GlobalPools::getInstance().getUniformCacheSize(), 2);
}

TEST_F(GlobalPoolsTest, Singleton) {
    auto& instance1 = GlobalPools::getInstance();
    auto& instance2 = GlobalPools::getInstance();
    
    // 应该是同一个实例
    EXPECT_EQ(&instance1, &instance2);
}
