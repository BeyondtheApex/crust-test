/**
 * BlockStateRegistry 和增量计数器更新测试
 * 
 * 测试新增的 C API：
 * - crust_initBlockStateRegistry
 * - crust_setBlockFlags
 * - crust_setBlockFlagsBulk
 * - crust_updateCountersIncremental
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include "section/Section.h"
#include "BlockStateRegistry.h"

using namespace crust;

// ============================================================================
// BlockStateRegistry 直接测试
// ============================================================================

class BlockStateRegistryTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 使用 C API 初始化
        crust_initBlockStateRegistry(30000);  // 模拟 Minecraft 的约 26000 个 BlockState
        
        // 初始化测试用方块的光照属性
        crust_setBlockLightProperties(50, 14, 0);  // 火把: emission=14, opacity=0
        crust_setBlockLightProperties(89, 15, 0);  // 萤石: emission=15, opacity=0
        crust_setBlockLightProperties(1, 0, 15);   // 石头: emission=0, opacity=15
    }
};

// 测试初始化
TEST_F(BlockStateRegistryTest, Initialize) {
    auto& registry = BlockStateRegistry::instance();
    
    // 空气 (ID 0) 应该总是被识别为 empty
    EXPECT_TRUE(registry.isEmpty(0));
    EXPECT_FALSE(registry.hasFluid(0));
    EXPECT_FALSE(registry.isRandomlyTicking(0));
}

// 测试单个方块属性设置
TEST_F(BlockStateRegistryTest, SetSingleBlockFlags) {
    auto& registry = BlockStateRegistry::instance();
    
    // 设置水 (ID 100) 为 HasFluid
    crust_setBlockFlags(100, 0x04);  // FLAG_HAS_FLUID
    
    EXPECT_TRUE(registry.hasFluid(100));
    EXPECT_FALSE(registry.isEmpty(100));
    EXPECT_FALSE(registry.isRandomlyTicking(100));
    
    // 设置作物 (ID 200) 为 IsRandomlyTicking
    crust_setBlockFlags(200, 0x02);  // FLAG_IS_RANDOMLY_TICKING
    
    EXPECT_TRUE(registry.isRandomlyTicking(200));
    EXPECT_FALSE(registry.isEmpty(200));
    EXPECT_FALSE(registry.hasFluid(200));
    
    // 设置流动的水 (ID 300) 为 HasFluid + IsRandomlyTicking
    crust_setBlockFlags(300, 0x04 | 0x02);
    
    EXPECT_TRUE(registry.hasFluid(300));
    EXPECT_TRUE(registry.isRandomlyTicking(300));
    EXPECT_FALSE(registry.isEmpty(300));
}

// 测试批量设置
TEST_F(BlockStateRegistryTest, SetBlockFlagsBulk) {
    auto& registry = BlockStateRegistry::instance();
    
    uint16_t stateIds[] = {500, 501, 502, 503};
    uint8_t flags[] = {
        0x01,  // 空气
        0x02,  // 随机刻
        0x04,  // 流体
        0x06   // 随机刻 + 流体
    };
    
    crust_setBlockFlagsBulk(stateIds, flags, 4);
    
    EXPECT_TRUE(registry.isEmpty(500));
    EXPECT_TRUE(registry.isRandomlyTicking(501));
    EXPECT_TRUE(registry.hasFluid(502));
    EXPECT_TRUE(registry.hasFluid(503));
    EXPECT_TRUE(registry.isRandomlyTicking(503));
}

// 测试普通方块（无特殊属性）
TEST_F(BlockStateRegistryTest, NormalBlock) {
    auto& registry = BlockStateRegistry::instance();
    
    // 未设置属性的方块应该返回 None (不是 empty, 不是 fluid, 不是 ticking)
    EXPECT_FALSE(registry.isEmpty(1000));
    EXPECT_FALSE(registry.hasFluid(1000));
    EXPECT_FALSE(registry.isRandomlyTicking(1000));
}

// ============================================================================
// 增量计数器更新测试
// ============================================================================

class IncrementalCounterTest : public ::testing::Test {
protected:
    Section* section;
    
    // 测试用 BlockState ID
    static const uint16_t AIR = 0;
    static const uint16_t STONE = 1;
    static const uint16_t WATER = 100;
    static const uint16_t CROP = 200;
    static const uint16_t FLOWING_WATER = 300;
    
    void SetUp() override {
        // 初始化注册表
        crust_initBlockStateRegistry(1000);
        
        // 设置方块属性
        crust_setBlockFlags(STONE, 0x00);      // 普通方块
        crust_setBlockFlags(WATER, 0x04);      // 流体
        crust_setBlockFlags(CROP, 0x02);       // 随机刻
        crust_setBlockFlags(FLOWING_WATER, 0x06);  // 流体 + 随机刻
        
        section = new Section();
    }
    
    void TearDown() override {
        delete section;
    }
};

// 测试 Section::updateCounters 公开方法
TEST_F(IncrementalCounterTest, DirectUpdateCounters) {
    // 初始状态
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    EXPECT_EQ(section->getTickingCount(), 0);
    EXPECT_EQ(section->getFluidCount(), 0);
    
    // 模拟：空气 -> 石头
    section->updateCounters(AIR, STONE);
    EXPECT_EQ(section->getNonEmptyCount(), 1);
    EXPECT_EQ(section->getTickingCount(), 0);
    EXPECT_EQ(section->getFluidCount(), 0);
    
    // 模拟：空气 -> 水
    section->updateCounters(AIR, WATER);
    EXPECT_EQ(section->getNonEmptyCount(), 2);
    EXPECT_EQ(section->getTickingCount(), 0);
    EXPECT_EQ(section->getFluidCount(), 1);
    
    // 模拟：空气 -> 作物
    section->updateCounters(AIR, CROP);
    EXPECT_EQ(section->getNonEmptyCount(), 3);
    EXPECT_EQ(section->getTickingCount(), 1);
    EXPECT_EQ(section->getFluidCount(), 1);
    
    // 模拟：水 -> 流动的水
    section->updateCounters(WATER, FLOWING_WATER);
    EXPECT_EQ(section->getNonEmptyCount(), 3);  // 仍然是 3
    EXPECT_EQ(section->getTickingCount(), 2);   // +1 ticking
    EXPECT_EQ(section->getFluidCount(), 1);     // 仍然是 1（仍是流体）
    
    // 模拟：石头 -> 空气
    section->updateCounters(STONE, AIR);
    EXPECT_EQ(section->getNonEmptyCount(), 2);
    EXPECT_EQ(section->getTickingCount(), 2);
    EXPECT_EQ(section->getFluidCount(), 1);
}

// 测试通过 C API 增量更新
TEST_F(IncrementalCounterTest, ApiUpdateCountersIncremental) {
    // 创建世界和获取 Section handle
    crust_createWorld(999, 0);
    crust_loadSection(999, 0, 0, 0);
    int handle = crust_getSectionHandle(999, 0, 0, 0);
    ASSERT_GT(handle, 0);
    
    // 获取初始计数
    uint16_t nonEmpty = crust_getSectionNonEmptyCount(999, 0, 0, 0);
    uint16_t ticking = crust_getSectionTickingCount(999, 0, 0, 0);
    uint16_t fluid = crust_getSectionFluidCount(999, 0, 0, 0);
    
    EXPECT_EQ(nonEmpty, 0);
    EXPECT_EQ(ticking, 0);
    EXPECT_EQ(fluid, 0);
    
    // 模拟 Java 侧直接写入内存后调用增量更新
    // 空气 -> 水
    crust_updateCountersIncremental(handle, AIR, WATER);
    
    nonEmpty = crust_getSectionNonEmptyCount(999, 0, 0, 0);
    fluid = crust_getSectionFluidCount(999, 0, 0, 0);
    
    EXPECT_EQ(nonEmpty, 1);
    EXPECT_EQ(fluid, 1);
    
    // 空气 -> 作物
    crust_updateCountersIncremental(handle, AIR, CROP);
    
    nonEmpty = crust_getSectionNonEmptyCount(999, 0, 0, 0);
    ticking = crust_getSectionTickingCount(999, 0, 0, 0);
    
    EXPECT_EQ(nonEmpty, 2);
    EXPECT_EQ(ticking, 1);
    
    // 水 -> 空气 (移除水)
    crust_updateCountersIncremental(handle, WATER, AIR);
    
    nonEmpty = crust_getSectionNonEmptyCount(999, 0, 0, 0);
    fluid = crust_getSectionFluidCount(999, 0, 0, 0);
    
    EXPECT_EQ(nonEmpty, 1);  // 只剩作物
    EXPECT_EQ(fluid, 0);      // 流体已移除
    
    // 清理
    crust_releaseHandle(handle);
    crust_destroyWorld(999);
}

// 测试计数器一致性：setBlock vs updateCounters
TEST_F(IncrementalCounterTest, ConsistencyWithSetBlock) {
    // 创建两个 Section
    Section* sectionA = new Section();
    Section* sectionB = new Section();
    
    // Section A: 使用 setBlock（内部调用 updateCounters）
    sectionA->setBlock(0, 0, 0, WATER);
    sectionA->setBlock(1, 0, 0, CROP);
    sectionA->setBlock(2, 0, 0, FLOWING_WATER);
    sectionA->setBlock(0, 0, 0, AIR);  // 移除水
    
    // Section B: 模拟 Java 流程（直接更新计数器）
    // 注意：这里我们只更新计数器，不写入数据，验证计数器逻辑正确性
    sectionB->updateCounters(AIR, WATER);
    sectionB->updateCounters(AIR, CROP);
    sectionB->updateCounters(AIR, FLOWING_WATER);
    sectionB->updateCounters(WATER, AIR);
    
    // 两者计数应该一致
    EXPECT_EQ(sectionA->getNonEmptyCount(), sectionB->getNonEmptyCount());
    EXPECT_EQ(sectionA->getTickingCount(), sectionB->getTickingCount());
    EXPECT_EQ(sectionA->getFluidCount(), sectionB->getFluidCount());
    
    delete sectionA;
    delete sectionB;
}

// 测试水流场景：模拟 Minecraft 水流扩展
TEST_F(IncrementalCounterTest, WaterFlowScenario) {
    // 模拟一桶水放下后向四周扩展
    // 中心是水源，周围是流动的水
    
    // 放置水源
    section->updateCounters(AIR, WATER);
    EXPECT_EQ(section->getFluidCount(), 1);
    EXPECT_EQ(section->getTickingCount(), 0);
    
    // 水向四个方向流动
    section->updateCounters(AIR, FLOWING_WATER);
    section->updateCounters(AIR, FLOWING_WATER);
    section->updateCounters(AIR, FLOWING_WATER);
    section->updateCounters(AIR, FLOWING_WATER);
    
    EXPECT_EQ(section->getNonEmptyCount(), 5);
    EXPECT_EQ(section->getFluidCount(), 5);
    EXPECT_EQ(section->getTickingCount(), 4);  // 只有流动的水需要 tick
    
    // 水流继续扩展
    for (int i = 0; i < 8; i++) {
        section->updateCounters(AIR, FLOWING_WATER);
    }
    
    EXPECT_EQ(section->getNonEmptyCount(), 13);
    EXPECT_EQ(section->getFluidCount(), 13);
    EXPECT_EQ(section->getTickingCount(), 12);
    
    // 水流干涸（变成空气）
    for (int i = 0; i < 12; i++) {
        section->updateCounters(FLOWING_WATER, AIR);
    }
    
    EXPECT_EQ(section->getNonEmptyCount(), 1);   // 只剩水源
    EXPECT_EQ(section->getFluidCount(), 1);
    EXPECT_EQ(section->getTickingCount(), 0);
}
