/**
 * Biome 数据存储测试
 * 
 * 测试 SectionData 中的 biome 数据区域：
 * - 64 个 biome indices (4x4x4 网格)
 * - 16 个 biome palette slots
 * - 快速路径：单一 biome 检测
 * - inflate/deflate 时的 biome 同步
 */

#include <gtest/gtest.h>
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "section/Section.h"
#include "BlockStateRegistry.h"
#include "crust_api.h"
#include <cstring>

using namespace crust;

// ============================================================================
// SectionData Biome 基础测试
// ============================================================================

TEST(BiomeTest, SizeConstants) {
    EXPECT_EQ(BIOME_SAMPLE_COUNT, 64);        // 4x4x4
    EXPECT_EQ(BIOME_PALETTE_MAX_SIZE, 16);
    // SECTION_BIOME_DATA_SIZE 已删除，Biome 数据合并到 Header
}

TEST(BiomeTest, OffsetConstants) {
    // Biome 数据现在在 Header 内（0x20, 0x60）
    EXPECT_EQ(SectionOffsets::BIOME_INDICES, 0x20);
    EXPECT_EQ(SectionOffsets::BIOME_PALETTE, 0x60);
}

TEST(BiomeTest, InitEmpty) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    ASSERT_NE(data, nullptr);
    
    // 默认 biome 应该是 0 (plains)
    EXPECT_EQ(data->header.biome_palette_size, 1);
    EXPECT_EQ(data->header.biome_palette[0], 0);
    
    // 所有 indices 应该指向 palette[0]
    for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
        EXPECT_EQ(data->header.biome_indices[i], 0);
    }
    
    // biome_flags 应该是 0
    EXPECT_EQ(data->header.biome_flags, 0);
    
    SectionDataPool::getInstance().deallocate(data);
}

TEST(BiomeTest, Fill) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    
    uint16_t testBiome = 42;  // 某个 biome ID
    data->fillBiome(testBiome);
    
    // 检查填充结果
    EXPECT_EQ(data->header.biome_palette_size, 1);
    EXPECT_EQ(data->header.biome_palette[0], testBiome);
    
    for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
        EXPECT_EQ(data->header.biome_indices[i], 0);  // 全部指向 palette[0]
    }
    
    EXPECT_TRUE(data->isSingleBiome());
    
    SectionDataPool::getInstance().deallocate(data);
}

TEST(BiomeTest, GetSet) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    
    // 初始填充为 biome 10
    data->fillBiome(10);
    
    // 设置不同位置的 biome
    data->setBiome(0, 0, 0, 20);  // 位置 (0,0,0) 设为 biome 20
    data->setBiome(3, 3, 3, 30);  // 位置 (3,3,3) 设为 biome 30
    
    // 验证读取
    EXPECT_EQ(data->getBiome(0, 0, 0), 20);
    EXPECT_EQ(data->getBiome(3, 3, 3), 30);
    
    // 其他位置应该仍然是 10
    EXPECT_EQ(data->getBiome(1, 1, 1), 10);
    EXPECT_EQ(data->getBiome(2, 2, 2), 10);
    
    // 现在有多个 biome，不应该是单一的了
    EXPECT_FALSE(data->isSingleBiome());
    EXPECT_EQ(data->header.biome_palette_size, 3);  // 10, 20, 30
    
    SectionDataPool::getInstance().deallocate(data);
}

TEST(BiomeTest, PaletteManagement) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    
    // fillBiome 先设置为第一个 biome，这样 palette_size = 1
    data->fillBiome(100);
    EXPECT_EQ(data->header.biome_palette_size, 1);
    
    // 然后添加 15 个不同的 biome（位置 1-15）
    // 加上初始的 100，总共 16 种
    for (int i = 1; i < BIOME_PALETTE_MAX_SIZE; ++i) {
        int x = i % 4;
        int y = (i / 4) % 4;
        int z = 0;
        data->setBiome(x, y, z, static_cast<uint16_t>(100 + i));
    }
    
    // palette 应该有 16 种 biome
    EXPECT_EQ(data->header.biome_palette_size, BIOME_PALETTE_MAX_SIZE);
    
    // 验证读回正确
    // 位置 (0,0,0) 应该是 100
    EXPECT_EQ(data->getBiome(0, 0, 0), 100);
    
    // 其他位置
    for (int i = 1; i < BIOME_PALETTE_MAX_SIZE; ++i) {
        uint16_t expected = static_cast<uint16_t>(100 + i);
        int x = i % 4;
        int y = (i / 4) % 4;
        int z = 0;
        uint16_t actual = data->getBiome(x, y, z);
        EXPECT_EQ(actual, expected) << "Failed at index " << i << " (x=" << x << ", y=" << y << ", z=0)";
    }
    
    SectionDataPool::getInstance().deallocate(data);
}

TEST(BiomeTest, RecomputeDominantBiome) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    
    // 设置一些 biome，让 biome 50 占多数
    // 64 个位置：48 个设为 50，16 个设为其他
    for (int y = 0; y < 4; ++y) {
        for (int z = 0; z < 4; ++z) {
            for (int x = 0; x < 4; ++x) {
                if (y < 3) {
                    data->setBiome(x, y, z, 50);  // 48 个
                } else {
                    data->setBiome(x, y, z, 99);  // 16 个
                }
            }
        }
    }
    
    uint16_t dominant = data->recomputeDominantBiome();
    EXPECT_EQ(dominant, 50);  // 50 占多数
    
    SectionDataPool::getInstance().deallocate(data);
}

// ============================================================================
// Section 层面的 Biome 测试
// ============================================================================

TEST(BiomeSectionTest, InflateInitializesBiomeFromDominant) {
    // 初始化 BlockStateRegistry
    BlockStateRegistry::instance().initialize(1000);
    BlockStateRegistry::instance().setBlockFlags(1, BlockFlags::None);  // 非空气
    
    // 创建 UNIFORM Section
    Section section(1);  // 用方块 ID 1 填充
    section.setDominantBiome(42);  // 设置主导 biome
    
    EXPECT_EQ(section.getState(), SectionState::UNIFORM);
    EXPECT_EQ(section.getDominantBiome(), 42);
    
    // inflate
    section.inflate();
    
    EXPECT_EQ(section.getState(), SectionState::INFLATED);
    
    // 获取 SectionData 检查 biome
    SectionData* data = section.getSectionData();
    ASSERT_NE(data, nullptr);
    EXPECT_EQ(data->header.biome_palette_size, 1);
    EXPECT_EQ(data->header.biome_palette[0], 42);
    
    // 所有位置都应该是 biome 42
    for (int y = 0; y < 4; ++y) {
        for (int z = 0; z < 4; ++z) {
            for (int x = 0; x < 4; ++x) {
                EXPECT_EQ(data->getBiome(x, y, z), 42);
            }
        }
    }
}

TEST(BiomeSectionTest, DeflatePreservesDominantBiome) {
    BlockStateRegistry::instance().initialize(1000);
    BlockStateRegistry::instance().setBlockFlags(0, BlockFlags::IsEmpty);  // 空气
    
    // 创建空的 Section
    Section section;
    section.setDominantBiome(55);
    section.inflate();
    
    SectionData* data = section.getSectionData();
    ASSERT_NE(data, nullptr);
    
    // 显式初始化为空（清除池中的脏数据）
    data->initEmpty();
    data->fillBiome(55);  // 填充 biome
    
    // deflate（因为全空气，应该变成 EMPTY）
    section.deflate();
    
    EXPECT_EQ(section.getState(), SectionState::EMPTY);
    
    // dominant biome 应该被保留
    EXPECT_EQ(section.getDominantBiome(), 55);
}

// ============================================================================
// C API 测试
// ============================================================================

TEST(BiomeApiTest, BasicOperations) {
    void* rawSection = crust_allocSection();
    ASSERT_NE(rawSection, nullptr);
    
    // 测试 fillBiome
    crust_fillSectionBiome(rawSection, 100);
    EXPECT_EQ(crust_isSectionSingleBiome(rawSection), 1);
    EXPECT_EQ(crust_getSectionBiomePaletteSize(rawSection), 1);
    
    // 测试 get/set
    crust_setSectionBiome(rawSection, 0, 0, 0, 200);
    EXPECT_EQ(crust_getSectionBiome(rawSection, 0, 0, 0), 200);
    EXPECT_EQ(crust_getSectionBiome(rawSection, 1, 1, 1), 100);
    
    // 不再是单一 biome
    EXPECT_EQ(crust_isSectionSingleBiome(rawSection), 0);
    EXPECT_EQ(crust_getSectionBiomePaletteSize(rawSection), 2);
    
    crust_freeSection(rawSection);
}

TEST(BiomeApiTest, OffsetConstants) {
    int biomeOffset = crust_getSectionBiomeDataOffset();  // 现在返回 biome_indices 偏移 (0x20)
    int dominantOffset = crust_getSectionDominantBiomeOffset();  // 0x1C
    
    // 验证偏移量合理
    EXPECT_EQ(biomeOffset, 0x20);  // biome_indices 在 Header 内
    EXPECT_EQ(dominantOffset, 0x1C);  // dominant_biome_id 在 Header 内
    
    // dominantBiome 在 biome_indices 之前
    EXPECT_LT(dominantOffset, biomeOffset);
}
