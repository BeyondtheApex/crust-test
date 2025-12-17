/**
 * MemoryPool 单元测试
 */

#include <gtest/gtest.h>
#include "memory/MemoryPool.h"

using namespace crust;

class MemoryPoolTest : public ::testing::Test {
protected:
    SectionPool* pool;
    
    void SetUp() override {
        pool = new SectionPool(16);
    }
    
    void TearDown() override {
        delete pool;
    }
};

// 测试分配
TEST_F(MemoryPoolTest, Allocate) {
    Section* s1 = pool->allocate();
    EXPECT_NE(s1, nullptr);
    EXPECT_TRUE(s1->isEmpty());
    
    Section* s2 = pool->allocate();
    EXPECT_NE(s2, nullptr);
    EXPECT_NE(s1, s2);
    
    pool->release(s1);
    pool->release(s2);
}

// 测试空气单例
TEST_F(MemoryPoolTest, AirSingleton) {
    Section* air = pool->getAirSection();
    EXPECT_NE(air, nullptr);
    EXPECT_TRUE(air->isEmpty());
    EXPECT_TRUE(pool->isSingleton(air));
    
    // 多次获取应该是同一个
    Section* air2 = pool->getAirSection();
    EXPECT_EQ(air, air2);
}

// 测试 COW
TEST_F(MemoryPoolTest, CopyOnWrite) {
    Section* s1 = pool->allocate();
    s1->setBlock(0, 0, 0, 100);
    s1->addRef(); // 模拟共享
    
    EXPECT_TRUE(s1->isShared());
    
    Section* writable = pool->getWritable(s1);
    
    // 应该返回新副本
    EXPECT_NE(writable, s1);
    EXPECT_EQ(writable->getBlock(0, 0, 0), 100);
    
    // 修改副本不影响原始
    writable->setBlock(0, 0, 0, 200);
    EXPECT_EQ(s1->getBlock(0, 0, 0), 100);
    
    pool->release(s1);
    pool->release(writable);
}

// 测试去重
TEST_F(MemoryPoolTest, Deduplication) {
    Section* s1 = pool->allocate();
    s1->fill(42);
    
    Section* dedup1 = pool->deduplicate(s1);
    EXPECT_EQ(dedup1, s1); // 首次添加
    
    Section* s2 = pool->allocate();
    s2->fill(42);
    
    Section* dedup2 = pool->deduplicate(s2);
    EXPECT_EQ(dedup2, s1); // 应该返回已存在的
    EXPECT_GT(pool->getDeduplicatedCount(), 0);
    
    pool->release(s1);
}

// 测试内存管理器
TEST(MemoryManagerTest, Singleton) {
    MemoryManager& m1 = MemoryManager::getInstance();
    MemoryManager& m2 = MemoryManager::getInstance();
    EXPECT_EQ(&m1, &m2);
}

TEST(MemoryManagerTest, Stats) {
    auto stats = MemoryManager::getInstance().getStats();
    EXPECT_GE(stats.sectionsAllocated, 0);
}
