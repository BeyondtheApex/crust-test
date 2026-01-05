/**
 * Section 计数器测试
 * 
 * 测试新增的计数器功能
 */

#include <gtest/gtest.h>
#include "section/Section.h"
#include "BlockStateRegistry.h"

using namespace crust;

class SectionCounterTest : public ::testing::Test {
protected:
    Section* section;
    
    void SetUp() override {
        // 初始化 BlockStateRegistry
        auto& registry = BlockStateRegistry::instance();
        registry.initialize(1000);
        
        // 注册测试用的方块属性
        registry.setBlockFlags(0, BlockFlags::IsEmpty);                          // 空气
        registry.setBlockFlags(1, BlockFlags::None);                             // 普通方块（石头）
        registry.setBlockFlags(2, BlockFlags::IsRandomlyTicking);                // 作物
        registry.setBlockFlags(3, BlockFlags::HasFluid);                         // 水
        registry.setBlockFlags(4, BlockFlags::IsRandomlyTicking | BlockFlags::HasFluid); // 流动的水
        
        section = new Section();
    }
    
    void TearDown() override {
        delete section;
    }
};

// 测试初始计数器
TEST_F(SectionCounterTest, InitialCounters) {
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    EXPECT_EQ(section->getTickingCount(), 0);
    EXPECT_EQ(section->getFluidCount(), 0);
    EXPECT_TRUE(section->isEmpty());
}

// 测试普通方块计数
TEST_F(SectionCounterTest, NonEmptyCount) {
    // 放置 5 个普通方块
    section->setBlock(0, 0, 0, 1);  // 石头
    section->setBlock(1, 0, 0, 1);
    section->setBlock(2, 0, 0, 1);
    section->setBlock(3, 0, 0, 1);
    section->setBlock(4, 0, 0, 1);
    
    EXPECT_EQ(section->getNonEmptyCount(), 5);
    EXPECT_FALSE(section->isEmpty());
    
    // 移除一个
    section->setBlock(2, 0, 0, 0);  // 变成空气
    EXPECT_EQ(section->getNonEmptyCount(), 4);
    
    // 全部移除
    section->setBlock(0, 0, 0, 0);
    section->setBlock(1, 0, 0, 0);
    section->setBlock(3, 0, 0, 0);
    section->setBlock(4, 0, 0, 0);
    
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    EXPECT_TRUE(section->isEmpty());
}

// 测试随机刻方块计数
TEST_F(SectionCounterTest, TickingCount) {
    // 放置普通方块（不需要 ticking）
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(section->getTickingCount(), 0);
    
    // 放置作物（需要 ticking）
    section->setBlock(1, 0, 0, 2);
    section->setBlock(2, 0, 0, 2);
    EXPECT_EQ(section->getTickingCount(), 2);
    EXPECT_EQ(section->getNonEmptyCount(), 3);  // 1 石头 + 2 作物
    
    // 作物成熟变成普通方块
    section->setBlock(1, 0, 0, 1);
    EXPECT_EQ(section->getTickingCount(), 1);
    EXPECT_EQ(section->getNonEmptyCount(), 3);
}

// 测试流体计数
TEST_F(SectionCounterTest, FluidCount) {
    // 放置水
    section->setBlock(0, 0, 0, 3);
    section->setBlock(1, 0, 0, 3);
    EXPECT_EQ(section->getFluidCount(), 2);
    EXPECT_EQ(section->getNonEmptyCount(), 2);
    
    // 水流动（既是 fluid 又是 ticking）
    section->setBlock(2, 0, 0, 4);
    EXPECT_EQ(section->getFluidCount(), 3);
    EXPECT_EQ(section->getTickingCount(), 1);
    EXPECT_EQ(section->getNonEmptyCount(), 3);
    
    // 水变干
    section->setBlock(0, 0, 0, 0);
    EXPECT_EQ(section->getFluidCount(), 2);
    EXPECT_EQ(section->getNonEmptyCount(), 2);
}

// 测试混合方块类型
TEST_F(SectionCounterTest, MixedBlocks) {
    section->setBlock(0, 0, 0, 1);  // 石头：nonEmpty
    section->setBlock(1, 0, 0, 2);  // 作物：nonEmpty + ticking
    section->setBlock(2, 0, 0, 3);  // 水：nonEmpty + fluid
    section->setBlock(3, 0, 0, 4);  // 流动的水：nonEmpty + fluid + ticking
    
    EXPECT_EQ(section->getNonEmptyCount(), 4);
    EXPECT_EQ(section->getTickingCount(), 2);   // 作物 + 流动的水
    EXPECT_EQ(section->getFluidCount(), 2);     // 水 + 流动的水
    
    EXPECT_FALSE(section->isEmpty());
}

// 测试替换方块
TEST_F(SectionCounterTest, ReplaceBlock) {
    // 石头 -> 作物
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(section->getNonEmptyCount(), 1);
    EXPECT_EQ(section->getTickingCount(), 0);
    
    section->setBlock(0, 0, 0, 2);
    EXPECT_EQ(section->getNonEmptyCount(), 1);  // 还是 1 个
    EXPECT_EQ(section->getTickingCount(), 1);   // 现在需要 ticking
    
    // 作物 -> 水
    section->setBlock(0, 0, 0, 3);
    EXPECT_EQ(section->getNonEmptyCount(), 1);
    EXPECT_EQ(section->getTickingCount(), 0);   // 不再 ticking
    EXPECT_EQ(section->getFluidCount(), 1);     // 现在有流体
}

// 测试大量方块
TEST_F(SectionCounterTest, BulkBlocks) {
    // 填充整个 Section（4096 个方块）
    section->fill(1);
    EXPECT_EQ(section->getNonEmptyCount(), 4096);
    EXPECT_FALSE(section->isEmpty());
    
    // 清空
    section->fill(0);
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    EXPECT_TRUE(section->isEmpty());
}

// 测试计数器与 isEmpty 一致性
TEST_F(SectionCounterTest, IsEmptyConsistency) {
    EXPECT_TRUE(section->isEmpty());
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    
    section->setBlock(5, 5, 5, 1);
    EXPECT_FALSE(section->isEmpty());
    EXPECT_GT(section->getNonEmptyCount(), 0);
    
    section->setBlock(5, 5, 5, 0);
    EXPECT_TRUE(section->isEmpty());
    EXPECT_EQ(section->getNonEmptyCount(), 0);
}

// 边界测试：计数器不会溢出
TEST_F(SectionCounterTest, NoOverflow) {
    // Section 最多 4096 个方块
    for (int i = 0; i < 4096; ++i) {
        int x = (i & 0x0F);
        int y = (i >> 4) & 0x0F;
        int z = (i >> 8) & 0x0F;
        section->setBlock(x, y, z, 1);
    }
    
    EXPECT_EQ(section->getNonEmptyCount(), 4096);
    EXPECT_LE(section->getNonEmptyCount(), 4096);  // 不应该超过
    
    // 全部移除
    for (int i = 0; i < 4096; ++i) {
        int x = (i & 0x0F);
        int y = (i >> 4) & 0x0F;
        int z = (i >> 8) & 0x0F;
        section->setBlock(x, y, z, 0);
    }
    
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    EXPECT_GE(section->getNonEmptyCount(), 0);  // 不应该是负数
}

// 测试设置相同方块不影响计数器
TEST_F(SectionCounterTest, NoChangeOnSameBlock) {
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(section->getNonEmptyCount(), 1);
    
    // 再次设置相同方块
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(section->getNonEmptyCount(), 1);  // 计数器不变
}

