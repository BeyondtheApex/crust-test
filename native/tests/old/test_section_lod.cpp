/**
 * Section LOD 系统测试
 */

#include <gtest/gtest.h>
#include "section/Section.h"
#include "memory/GlobalPools.h"
#include "BlockStateRegistry.h"
#include <chrono>

using namespace crust;

// 测试前初始化
class SectionLODTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 初始化全局池
        GlobalPools::getInstance().initialize();
        
        // 初始化 BlockStateRegistry
        auto& registry = BlockStateRegistry::instance();
        registry.initialize(1000);
        
        // 设置一些基本方块属性
        registry.setBlockFlags(0, BlockFlags::IsEmpty);
        registry.setBlockFlags(1, BlockFlags::None); // 石头
        registry.setBlockFlags(2, BlockFlags::None); // 草方块
        registry.setBlockFlags(3, BlockFlags::None); // 泥土
        registry.setBlockFlags(8, BlockFlags::HasFluid); // 水
        registry.setBlockFlags(10, BlockFlags::HasFluid); // 岩浆
        registry.setBlockFlags(59, BlockFlags::IsRandomlyTicking); // 小麦
    }
    
    void TearDown() override {
        GlobalPools::getInstance().cleanup();
    }
};

// ============================================================================
// 状态转换测试
// ============================================================================

TEST_F(SectionLODTest, InitialState_EMPTY) {
    Section section;
    
    EXPECT_EQ(section.getState(), SectionState::EMPTY);
    EXPECT_TRUE(section.isEmpty());
    EXPECT_EQ(section.getBlock(0, 0, 0), 0);
    EXPECT_EQ(section.getNonEmptyCount(), 0);
}

TEST_F(SectionLODTest, ConstructUniform) {
    Section section(1); // 石头
    
    EXPECT_EQ(section.getState(), SectionState::UNIFORM);
    EXPECT_EQ(section.getBlock(0, 0, 0), 1);
    EXPECT_EQ(section.getBlock(15, 15, 15), 1);
    EXPECT_EQ(section.getNonEmptyCount(), 4096);
}

TEST_F(SectionLODTest, EMPTY_to_INFLATED) {
    Section section;
    
    // 写入触发 inflate
    section.setBlock(0, 0, 0, 1);
    
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    EXPECT_EQ(section.getBlock(0, 0, 0), 1);
    EXPECT_EQ(section.getNonEmptyCount(), 1);
}

TEST_F(SectionLODTest, UNIFORM_to_INFLATED) {
    Section section(1); // 全石头
    
    // 修改一个方块
    section.setBlock(5, 5, 5, 2); // 草方块
    
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    EXPECT_EQ(section.getBlock(5, 5, 5), 2);
    EXPECT_EQ(section.getBlock(0, 0, 0), 1); // 其他还是石头
    EXPECT_EQ(section.getNonEmptyCount(), 4096);
}

TEST_F(SectionLODTest, INFLATED_to_UNIFORM_deflate) {
    Section section;
    
    // inflate
    section.fill(1); // 全石头
    EXPECT_EQ(section.getState(), SectionState::UNIFORM);
    
    // 强制 inflate (写入不同的块ID触发CoW)
    section.setBlock(0, 0, 0, 2);  // 写入不同的块
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    
    // 改回石头，使得deflate可以归约为UNIFORM
    section.setBlock(0, 0, 0, 1);
    
    // deflate 回 UNIFORM
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::UNIFORM);
    EXPECT_EQ(section.getBlock(0, 0, 0), 1);
}

TEST_F(SectionLODTest, INFLATED_to_LOD_ONLY_deflate) {
    Section section;
    
    // 填充一半
    for (int i = 0; i < SECTION_SIZE / 2; ++i) {
        for (int j = 0; j < SECTION_SIZE; ++j) {
            for (int k = 0; k < SECTION_SIZE; ++k) {
                section.setBlock(i, j, k, 1);
            }
        }
    }
    
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    EXPECT_EQ(section.getNonEmptyCount(), 2048);
    
    // deflate 到 LOD_ONLY (非 uniform)
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::LOD_ONLY);
    
    // LOD 应该正确
    EXPECT_EQ(section.getNonEmptyCount(), 2048);
    EXPECT_EQ(section.getLOD().dominant_block_id, 1);
}

// ============================================================================
// 计数器测试
// ============================================================================

TEST_F(SectionLODTest, Counter_NonEmptyCount) {
    Section section;
    
    EXPECT_EQ(section.getNonEmptyCount(), 0);
    
    section.setBlock(0, 0, 0, 1);
    EXPECT_EQ(section.getNonEmptyCount(), 1);
    
    section.setBlock(1, 1, 1, 2);
    EXPECT_EQ(section.getNonEmptyCount(), 2);
    
    // 覆盖已有方块
    section.setBlock(0, 0, 0, 3);
    EXPECT_EQ(section.getNonEmptyCount(), 2);
    
    // 删除方块
    section.setBlock(0, 0, 0, 0);
    EXPECT_EQ(section.getNonEmptyCount(), 1);
}

TEST_F(SectionLODTest, Counter_TickingCount) {
    Section section;
    
    EXPECT_EQ(section.getTickingCount(), 0);
    
    // 小麦 (需要 tick)
    section.setBlock(0, 0, 0, 59);
    EXPECT_EQ(section.getTickingCount(), 1);
    
    section.setBlock(1, 1, 1, 59);
    EXPECT_EQ(section.getTickingCount(), 2);
    
    // 替换为石头
    section.setBlock(0, 0, 0, 1);
    EXPECT_EQ(section.getTickingCount(), 1);
}

TEST_F(SectionLODTest, Counter_FluidCount) {
    Section section;
    
    EXPECT_EQ(section.getFluidCount(), 0);
    
    // 水
    section.setBlock(0, 0, 0, 8);
    EXPECT_EQ(section.getFluidCount(), 1);
    
    // 岩浆
    section.setBlock(1, 1, 1, 10);
    EXPECT_EQ(section.getFluidCount(), 2);
    
    // 替换为空气
    section.setBlock(0, 0, 0, 0);
    EXPECT_EQ(section.getFluidCount(), 1);
}

// ============================================================================
// LOD 计算测试
// ============================================================================

TEST_F(SectionLODTest, LOD_DominantBlock) {
    Section section;
    
    // 填充 80% 石头, 20% 泥土
    int stoneCount = 0;
    int dirtCount = 0;
    
    for (int y = 0; y < SECTION_SIZE; ++y) {
        for (int z = 0; z < SECTION_SIZE; ++z) {
            for (int x = 0; x < SECTION_SIZE; ++x) {
                if (y < 12) {
                    section.setBlock(x, y, z, 1); // 石头
                    stoneCount++;
                } else {
                    section.setBlock(x, y, z, 3); // 泥土
                    dirtCount++;
                }
            }
        }
    }
    
    section.recomputeLOD();
    
    EXPECT_EQ(section.getLOD().dominant_block_id, 1); // 石头是主导
    EXPECT_EQ(section.getNonEmptyCount(), stoneCount + dirtCount);
}

// ============================================================================
// 内存共享测试
// ============================================================================

TEST_F(SectionLODTest, SharedMemory_Uniform) {
    Section section1(1);
    Section section2(1);
    
    // 两个 UNIFORM Section 应该共享内存
    EXPECT_EQ(section1.getBlockDataPtr(), section2.getBlockDataPtr());
}

TEST_F(SectionLODTest, SharedMemory_COW) {
    Section section1(1);
    Section section2(1);
    
    // 共享指针
    const uint16_t* sharedPtr = section1.getBlockDataPtr();
    
    // 修改 section1 触发 CoW
    section1.setBlock(0, 0, 0, 2);
    
    // section1 应该有新的指针
    EXPECT_NE(section1.getBlockDataPtr(), sharedPtr);
    
    // section2 应该还是共享指针
    EXPECT_EQ(section2.getBlockDataPtr(), sharedPtr);
}

// ============================================================================
// 性能测试
// ============================================================================

TEST_F(SectionLODTest, Performance_GetBlock) {
    Section section(1);
    
    // 测试读取性能 (UNIFORM 状态)
    auto start = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < 1000000; ++i) {
        volatile uint16_t block = section.getBlock(i % 16, (i / 16) % 16, (i / 256) % 16);
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "UNIFORM getBlock() 1M calls: " << duration.count() << " us" << std::endl;
}

TEST_F(SectionLODTest, Performance_SetBlock_COW) {
    Section section(1);
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // 第一次写入触发 inflate
    section.setBlock(0, 0, 0, 2);
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "First setBlock() (inflate): " << duration.count() << " us" << std::endl;
}

// ============================================================================
// FLAG_UNSAVED 标志测试
// ============================================================================

TEST_F(SectionLODTest, UnsavedFlag) {
    Section section;
    
    // 新创建的 Section 默认不需要保存
    EXPECT_FALSE(section.isUnsaved());
    
    // 手动设置脏标记（Section::setBlock 不再自动设置，由 World 层负责）
    section.setFlag(Section::FLAG_UNSAVED);
    EXPECT_TRUE(section.isUnsaved());
    
    // 清除未保存标记
    section.clearFlag(Section::FLAG_UNSAVED);
    EXPECT_FALSE(section.isUnsaved());
    
    // 再次标记
    section.setFlag(Section::FLAG_UNSAVED);
    EXPECT_TRUE(section.isUnsaved());
}
