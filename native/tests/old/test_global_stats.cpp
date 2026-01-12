/**
 * GlobalStats 单元测试
 */

#include <gtest/gtest.h>
#include "memory/GlobalStats.h"
#include "world/World.h"

using namespace crust;

class GlobalStatsTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 每个测试前重置统计
        GlobalStats::getInstance().reset();
    }
};

// ============================================================================
// Section 分配/释放统计
// ============================================================================

TEST_F(GlobalStatsTest, InitialState) {
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsAllocated(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsReleased(), 0);
}

TEST_F(GlobalStatsTest, AllocationTracking) {
    World world(0, true);
    
    // 创建多个 Section
    world.getOrCreateSection(0, 0, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 1);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsAllocated(), 1);
    
    world.getOrCreateSection(1, 0, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 2);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsAllocated(), 2);
    
    world.getOrCreateSection(0, 1, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 3);
}

TEST_F(GlobalStatsTest, ReleaseTracking) {
    World world(0, true);
    
    // 创建 Section
    world.getOrCreateSection(0, 0, 0);
    world.getOrCreateSection(1, 0, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 2);
    
    // unloadSection 只释放 SectionData，不删除句柄
    world.unloadSection(0, 0, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 2);  // 句柄仍然存在
    
    // 使用 unloadChunk 来释放整个 chunk
    world.unloadChunk(0, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 1);  // 只有 (1, 0, 0) 剩余
    
    world.unloadChunk(1, 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
}

TEST_F(GlobalStatsTest, WorldDestructorTracking) {
    {
        World world(0, true);
        world.getOrCreateSection(0, 0, 0);
        world.getOrCreateSection(1, 0, 0);
        world.getOrCreateSection(2, 0, 0);
        EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 3);
    }
    // World 析构应释放所有 Section
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsReleased(), 3);
}

// ============================================================================
// inflate/deflate 统计
// ============================================================================

TEST_F(GlobalStatsTest, InflateTracking) {
    World world(0, true);
    Section* section = world.getOrCreateSection(0, 0, 0);
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 0);
    
    // 第一次写入触发 inflate
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 1);
    
    // 再次写入不应触发 inflate
    section->setBlock(1, 1, 1, 2);
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 1);
}

TEST_F(GlobalStatsTest, DeflateTracking) {
    World world(0, true);
    Section* section = world.getOrCreateSection(0, 0, 0);
    
    // Inflate
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 1);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 0);
    
    // 手动填充全1, 然后调用 deflate (fill会自动转换状态,但不算deflate)
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                section->setBlock(i, j, k, 1);
            }
        }
    }
    EXPECT_EQ(section->getState(), SectionState::INFLATED);
    
    // 现在 deflate 应该转为 UNIFORM
    section->deflate();
    EXPECT_EQ(section->getState(), SectionState::UNIFORM);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 1);
}

TEST_F(GlobalStatsTest, MultipleInflateDeflate) {
    World world(0, true);
    
    for (int i = 0; i < 5; ++i) {
        Section* section = world.getOrCreateSection(i, 0, 0);
        section->setBlock(0, 0, 0, 1);  // Inflate
        
        // 填充全1后 deflate
        for (int x = 0; x < 16; ++x) {
            for (int y = 0; y < 16; ++y) {
                for (int z = 0; z < 16; ++z) {
                    section->setBlock(x, y, z, 1);
                }
            }
        }
        section->deflate();  // Deflate 到 UNIFORM
    }
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 5);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 5);
}

// ============================================================================
// 复杂场景
// ============================================================================

TEST_F(GlobalStatsTest, MultipleWorlds) {
    GlobalStats::getInstance().reset();
    
    World world1(0, true);
    World world2(1, true);
    
    // 各创建2个 Section
    world1.getOrCreateSection(0, 0, 0);
    world1.getOrCreateSection(1, 0, 0);
    
    world2.getOrCreateSection(0, 0, 0);
    world2.getOrCreateSection(1, 0, 0);
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 4);
    
    // Inflate 几个
    world1.setBlock(0, 0, 0, 1);  // 触发 Section(0,0,0) inflate
    world2.setBlock(0, 0, 0, 1);  // 触发 Section(0,0,0) inflate
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 2);
}

TEST_F(GlobalStatsTest, ResetFunctionality) {
    World world(0, true);
    
    // 产生一些统计数据
    world.getOrCreateSection(0, 0, 0);
    world.getOrCreateSection(1, 0, 0);
    world.setBlock(0, 0, 0, 1);
    
    EXPECT_GT(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
    EXPECT_GT(GlobalStats::getInstance().getTotalInflates(), 0);
    
    // 重置
    GlobalStats::getInstance().reset();
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsAllocated(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getCumulativeSectionsReleased(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 0);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 0);
}
