/**
 * Section LOD 增强测试
 * 
 * 测试更复杂的LOD场景和边界情况
 */

#include <gtest/gtest.h>
#include "section/Section.h"
#include "memory/GlobalPools.h"
#include "BlockStateRegistry.h"
#include <chrono>

using namespace crust;

class SectionLODEnhancedTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 确保 BlockStateRegistry 初始化
        auto& registry = BlockStateRegistry::instance();
        registry.initialize(10);
        registry.setBlockFlags(0, BlockFlags::IsEmpty);  // Air
        registry.setBlockFlags(1, BlockFlags::None);     // Stone
        registry.setBlockFlags(2, BlockFlags::IsRandomlyTicking);  // Water (ticking)
        registry.setBlockFlags(3, BlockFlags::IsRandomlyTicking | BlockFlags::HasFluid);  // Lava (ticking + fluid)
    }
};

// ============================================================================
// 状态转换边界测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, MultipleInflateDeflate) {
    Section section;
    
    // EMPTY -> INFLATED -> EMPTY
    EXPECT_EQ(section.getState(), SectionState::EMPTY);
    section.setBlock(0, 0, 0, 1);
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    
    section.fill(0);
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::EMPTY);
    
    // EMPTY -> INFLATED -> UNIFORM
    section.setBlock(0, 0, 0, 1);
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    
    section.fill(1);
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::UNIFORM);
    EXPECT_EQ(section.getBlock(0, 0, 0), 1);
    
    // UNIFORM -> INFLATED -> LOD_ONLY
    section.setBlock(0, 0, 0, 2);
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    
    section.setBlock(1, 1, 1, 3);  // 混合方块
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::LOD_ONLY);
}

TEST_F(SectionLODEnhancedTest, InflateFromDifferentStates) {
    // EMPTY -> INFLATED
    Section section1;
    section1.inflate();
    EXPECT_EQ(section1.getState(), SectionState::INFLATED);
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                EXPECT_EQ(section1.getBlock(i, j, k), 0);
            }
        }
    }
    
    // UNIFORM -> INFLATED
    Section section2(1);  // Uniform stone
    section2.inflate();
    EXPECT_EQ(section2.getState(), SectionState::INFLATED);
    EXPECT_EQ(section2.getBlock(0, 0, 0), 1);
    EXPECT_EQ(section2.getBlock(15, 15, 15), 1);
    
    // LOD_ONLY -> INFLATED
    Section section3;
    section3.setBlock(0, 0, 0, 1);
    section3.setBlock(1, 1, 1, 2);
    section3.deflate();  // 转为 LOD_ONLY
    EXPECT_EQ(section3.getState(), SectionState::LOD_ONLY);
    
    section3.inflate();
    EXPECT_EQ(section3.getState(), SectionState::INFLATED);
    // LOD_ONLY inflate 后全为 dominant block
    EXPECT_EQ(section3.getBlock(0, 0, 0), 0);  // Air is dominant
}

// ============================================================================
// Counter 边界测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, CounterAccuracy_EdgeCases) {
    Section section;
    
    // 单个 non-air 块
    section.setBlock(0, 0, 0, 1);
    EXPECT_EQ(section.getNonEmptyCount(), 1);
    
    // 移除该块
    section.setBlock(0, 0, 0, 0);
    EXPECT_EQ(section.getNonEmptyCount(), 0);
    
    // 填满 Section
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                section.setBlock(i, j, k, 1);
            }
        }
    }
    EXPECT_EQ(section.getNonEmptyCount(), 4096);
    
    // 清空一个角
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 8; ++j) {
            for (int k = 0; k < 8; ++k) {
                section.setBlock(i, j, k, 0);
            }
        }
    }
    EXPECT_EQ(section.getNonEmptyCount(), 4096 - 512);
}

TEST_F(SectionLODEnhancedTest, CounterAccuracy_MixedTypes) {
    Section section;
    
    // 设置不同类型的方块
    section.setBlock(0, 0, 0, 1);  // Stone (non-ticking)
    section.setBlock(0, 0, 1, 2);  // Water (ticking, non-fluid in BlockStateRegistry setup)
    section.setBlock(0, 0, 2, 3);  // Lava (ticking + fluid)
    
    EXPECT_EQ(section.getNonEmptyCount(), 3);
    EXPECT_EQ(section.getTickingCount(), 2);  // Water + Lava
    EXPECT_EQ(section.getFluidCount(), 1);    // Lava
    
    // 替换 Lava 为 Stone
    section.setBlock(0, 0, 2, 1);
    EXPECT_EQ(section.getNonEmptyCount(), 3);
    EXPECT_EQ(section.getTickingCount(), 1);  // 只有 Water
    EXPECT_EQ(section.getFluidCount(), 0);
}

TEST_F(SectionLODEnhancedTest, CounterPersistence_AfterDeflate) {
    Section section;
    
    // 设置混合方块
    section.setBlock(0, 0, 0, 1);
    section.setBlock(1, 1, 1, 2);  // Ticking
    section.setBlock(2, 2, 2, 3);  // Ticking + Fluid
    
    uint16_t nonEmpty = section.getNonEmptyCount();
    uint16_t ticking = section.getTickingCount();
    uint16_t fluid = section.getFluidCount();
    
    // Deflate 到 LOD_ONLY
    section.deflate();
    EXPECT_EQ(section.getState(), SectionState::LOD_ONLY);
    
    // Counter 应该保持
    EXPECT_EQ(section.getNonEmptyCount(), nonEmpty);
    EXPECT_EQ(section.getTickingCount(), ticking);
    EXPECT_EQ(section.getFluidCount(), fluid);
}

// ============================================================================
// Dominant Block 测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, DominantBlock_Calculation) {
    Section section;
    
    // 50% Stone, 50% Air
    for (int i = 0; i < 8; ++i) {
        for (int j = 0; j < 16; ++j) {
            for (int k = 0; k < 16; ++k) {
                section.setBlock(i, j, k, 1);  // Stone
            }
        }
    }
    
    section.deflate();
    const LODHeader& lod = section.getLOD();
    EXPECT_TRUE(lod.dominant_block_id == 0 || lod.dominant_block_id == 1);  // 50/50, 可能是任一
}

TEST_F(SectionLODEnhancedTest, DominantBlock_Clear) {
    Section section;
    
    // 全填充 Stone
    section.fill(1);
    const LODHeader& lod1 = section.getLOD();
    EXPECT_EQ(lod1.dominant_block_id, 1);
    
    // 全填充 Air
    section.fill(0);
    const LODHeader& lod2 = section.getLOD();
    EXPECT_EQ(lod2.dominant_block_id, 0);
}

// ============================================================================
// 共享内存测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, SharedMemory_UniquePointers) {
    Section section1(1);  // Uniform Stone
    Section section2(1);  // Uniform Stone
    Section section3(2);  // Uniform Water
    
    // UNIFORM 状态下 getBlockDataPtr() 返回 nullptr (32 位句柄优化)
    // 需要通过 getBlock() 访问方块
    EXPECT_EQ(section1.getBlockDataPtr(), nullptr);
    EXPECT_EQ(section2.getBlockDataPtr(), nullptr);
    EXPECT_EQ(section3.getBlockDataPtr(), nullptr);
    
    // 但 getBlock() 应该正确返回 dominant_block_id
    EXPECT_EQ(section1.getBlock(0, 0, 0), 1);
    EXPECT_EQ(section2.getBlock(0, 0, 0), 1);
    EXPECT_EQ(section3.getBlock(0, 0, 0), 2);
}

TEST_F(SectionLODEnhancedTest, SharedMemory_COW_MultipleWrites) {
    Section section1(1);
    Section section2(1);
    
    // UNIFORM 状态下 getBlockDataPtr() 返回 nullptr (32 位句柄优化)
    EXPECT_EQ(section1.getBlockDataPtr(), nullptr);
    EXPECT_EQ(section2.getBlockDataPtr(), nullptr);
    
    // 写入 section1 - 触发 inflate
    section1.setBlock(0, 0, 0, 2);
    const uint16_t* ptr1_after = section1.getBlockDataPtr();
    const uint16_t* ptr2_after = section2.getBlockDataPtr();
    
    // section1 应该有新指针 (INFLATED), section2 仍为 nullptr (UNIFORM)
    EXPECT_NE(ptr1_after, nullptr);
    EXPECT_EQ(ptr2_after, nullptr);
    
    // 验证数据正确
    EXPECT_EQ(section1.getBlock(0, 0, 0), 2);
    EXPECT_EQ(section2.getBlock(0, 0, 0), 1);  // 未改变
    
    // 写入 section2 - 触发 inflate
    section2.setBlock(0, 0, 0, 3);
    const uint16_t* ptr2_final = section2.getBlockDataPtr();
    
    // section2 现在也应该有指针
    EXPECT_NE(ptr2_final, nullptr);
    EXPECT_NE(ptr2_final, ptr1_after);  // 不同的 SectionData
}

// ============================================================================
// LOD Header 完整性测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, LODHeader_AllFields) {
    Section section;
    
    // 设置不同类型的方块
    section.setBlock(0, 0, 0, 1);  // Stone
    section.setBlock(1, 1, 1, 2);  // Water (ticking)
    section.setBlock(2, 2, 2, 3);  // Lava (ticking + fluid)
    section.setBlock(3, 3, 3, 1);  // Stone
    
    const LODHeader& lod = section.getLOD();
    
    // 验证 counters
    EXPECT_EQ(lod.nonEmptyCount, 4);
    EXPECT_EQ(lod.tickingCount, 2);
    EXPECT_EQ(lod.fluidCount, 1);
    
    // 验证 dominant_block_id (应该是 0 - air, 因为大部分是空的)
    EXPECT_EQ(lod.dominant_block_id, 0);
}

TEST_F(SectionLODEnhancedTest, LODHeader_SizeValidation) {
    // 验证 LODHeader 是 12 字节
    static_assert(sizeof(LODHeader) == 12, "LODHeader must be 12 bytes");
    
    Section section;
    const LODHeader& lod = section.getLOD();
    
    // 验证内存布局 (用于 FFM 访问)
    const uint8_t* base = reinterpret_cast<const uint8_t*>(&lod);
    const uint16_t* dominant_ptr = reinterpret_cast<const uint16_t*>(base + 0);
    const uint16_t* nonEmpty_ptr = reinterpret_cast<const uint16_t*>(base + 2);
    const uint16_t* ticking_ptr = reinterpret_cast<const uint16_t*>(base + 4);
    const uint16_t* fluid_ptr = reinterpret_cast<const uint16_t*>(base + 6);
    
    EXPECT_EQ(*dominant_ptr, lod.dominant_block_id);
    EXPECT_EQ(*nonEmpty_ptr, lod.nonEmptyCount);
    EXPECT_EQ(*ticking_ptr, lod.tickingCount);
    EXPECT_EQ(*fluid_ptr, lod.fluidCount);
}

// ============================================================================
// 性能回归测试
// ============================================================================

TEST_F(SectionLODEnhancedTest, Performance_InflateSpeed) {
    Section section;
    
    auto start = std::chrono::high_resolution_clock::now();
    section.inflate();
    auto end = std::chrono::high_resolution_clock::now();
    
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    // Inflate 应该快于 10μs
    EXPECT_LT(duration.count(), 10);
}

TEST_F(SectionLODEnhancedTest, Performance_DeflateSpeed) {
    Section section;
    section.fill(1);
    
    auto start = std::chrono::high_resolution_clock::now();
    section.deflate();
    auto end = std::chrono::high_resolution_clock::now();
    
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    // Deflate 应该快于 10μs (uniform 情况)
    EXPECT_LT(duration.count(), 10);
}

TEST_F(SectionLODEnhancedTest, Performance_SetBlockBatch) {
    Section section;
    
    auto start = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < 100; ++i) {
        section.setBlock(i % 16, (i / 16) % 16, (i / 256) % 16, 1);
    }
    auto end = std::chrono::high_resolution_clock::now();
    
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    // 100 次 setBlock 应该快于 100μs (含第一次 inflate)
    EXPECT_LT(duration.count(), 100);
}
