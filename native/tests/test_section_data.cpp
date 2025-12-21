/**
 * SectionData 和 GlobalComplexDataStore 测试
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include "memory/SectionData.h"
#include "memory/SectionAllocator.h"
#include "memory/GlobalComplexDataStore.h"

using namespace crust;

// ============================================================================
// SectionData 布局测试
// ============================================================================

TEST(SectionDataLayoutTest, HeaderSize) {
    EXPECT_EQ(sizeof(SectionHeader), 128);
    EXPECT_EQ(alignof(SectionHeader), 128);
}

TEST(SectionDataLayoutTest, TotalSize) {
    // Header(128) + Blocks(8192) + BlockLight(2048) + SkyLight(2048) = 12416
    // Biome 已合并到 Header
    size_t expected = 128 + 8192 + 2048 + 2048;
    EXPECT_GE(sizeof(SectionData), expected);
    EXPECT_EQ(alignof(SectionData), 128);
}

TEST(SectionDataLayoutTest, Offsets) {
    // Header 现在 128 字节，不再有 LOD_HEADER
    EXPECT_EQ(SectionOffsets::STATE, 0x00);
    EXPECT_EQ(SectionOffsets::FLAGS, 0x01);
    EXPECT_EQ(SectionOffsets::COMPLEX_ID, 0x04);
    EXPECT_EQ(SectionOffsets::BLOCK_DATA, 0x80);  // 128
    EXPECT_EQ(SectionOffsets::BLOCK_LIGHT, 0x2080);  // 128 + 8192
    EXPECT_EQ(SectionOffsets::SKY_LIGHT, 0x2880);  // 128 + 8192 + 2048
}

// ============================================================================
// SectionAllocator 测试
// ============================================================================

TEST(SectionAllocatorTest, AllocateAndFree) {
    SectionData* section = SectionAllocator::allocate();
    ASSERT_NE(section, nullptr);
    
    // 检查对齐
    EXPECT_EQ(reinterpret_cast<uintptr_t>(section) % 128, 0);
    
    SectionAllocator::deallocate(section);
}

TEST(SectionAllocatorTest, AllocateEmpty) {
    SectionData* section = SectionAllocator::allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 检查初始化
    EXPECT_EQ(section->header.state, static_cast<uint8_t>(SectionState::EMPTY));
    EXPECT_EQ(section->header.complex_id, INVALID_COMPLEX_ID);
    // SectionData 不再有 LOD 字段
    
    // 所有方块应该是空气 (0)
    for (int i = 0; i < 100; ++i) {
        EXPECT_EQ(section->blocks[i], 0);
    }
    
    SectionAllocator::deallocate(section);
}

// ============================================================================
// SectionData API 测试
// ============================================================================

TEST(SectionDataApiTest, AllocateFree) {
    void* section = crust_allocSection();
    ASSERT_NE(section, nullptr);
    
    crust_freeSection(section);
}

TEST(SectionDataApiTest, AllocateEmpty) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    // 检查可以获取数据指针
    uint16_t* blocks = crust_getSectionBlocks(section);
    ASSERT_NE(blocks, nullptr);
    
    // 检查初始化为空气
    EXPECT_EQ(blocks[0], 0);
    EXPECT_EQ(blocks[4095], 0);
    
    crust_freeSection(section);
}

TEST(SectionDataApiTest, Offsets) {
    EXPECT_EQ(crust_getSectionHeaderSize(), 128);
    EXPECT_EQ(crust_getSectionBlockDataOffset(), 0x80);
    EXPECT_EQ(crust_getSectionBlockLightOffset(), 0x2080);
    EXPECT_EQ(crust_getSectionSkyLightOffset(), 0x2880);
}

TEST(SectionDataApiTest, LightAccess) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    uint8_t* blockLight = crust_getSectionBlockLight(section);
    uint8_t* skyLight = crust_getSectionSkyLight(section);
    
    ASSERT_NE(blockLight, nullptr);
    ASSERT_NE(skyLight, nullptr);
    
    // 天空光默认为最大 (0xFF)
    EXPECT_EQ(skyLight[0], 0xFF);
    
    crust_freeSection(section);
}

// ============================================================================
// GlobalComplexDataStore 测试
// ============================================================================

TEST(GlobalComplexDataStoreTest, AllocateRelease) {
    uint32_t id = crust_allocComplexData(1);  // BLOCK_ENTITY
    EXPECT_NE(id, INVALID_COMPLEX_ID);
    
    crust_freeComplexData(id);
}

TEST(GlobalComplexDataStoreTest, SectionComplexId) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    // 初始无复杂数据
    EXPECT_EQ(crust_getSectionComplexId(section), INVALID_COMPLEX_ID);
    
    // 分配复杂数据
    uint32_t id = crust_allocComplexData(1);
    crust_setSectionComplexId(section, id);
    EXPECT_EQ(crust_getSectionComplexId(section), id);
    
    // 清理
    crust_freeComplexData(id);
    crust_freeSection(section);
}

TEST(GlobalComplexDataStoreTest, MultipleAllocations) {
    std::vector<uint32_t> ids;
    for (int i = 0; i < 100; ++i) {
        uint32_t id = crust_allocComplexData(static_cast<uint8_t>((i % 3) + 1));
        EXPECT_NE(id, INVALID_COMPLEX_ID);
        ids.push_back(id);
    }
    
    for (uint32_t id : ids) {
        crust_freeComplexData(id);
    }
}

// ============================================================================
// 乐观并发控制测试
// ============================================================================

TEST(SectionConcurrencyTest, VersionInitialization) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    // 初始版本号应该是0（偶数=稳定）
    uint32_t version = crust_getSectionVersion(section);
    EXPECT_EQ(version, 0);
    EXPECT_EQ(version % 2, 0);  // 偶数
    
    crust_freeSection(section);
}

TEST(SectionConcurrencyTest, BeginEndWrite) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    uint32_t v0 = crust_getSectionVersion(section);
    EXPECT_EQ(v0 % 2, 0);  // 稳定
    
    // 开始写入
    crust_sectionBeginWrite(section);
    uint32_t v1 = crust_getSectionVersion(section);
    EXPECT_EQ(v1, v0 + 1);
    EXPECT_EQ(v1 % 2, 1);  // 奇数=正在写入
    
    // 结束写入
    crust_sectionEndWrite(section);
    uint32_t v2 = crust_getSectionVersion(section);
    EXPECT_EQ(v2, v1 + 1);
    EXPECT_EQ(v2 % 2, 0);  // 偶数=稳定
    
    crust_freeSection(section);
}

TEST(SectionConcurrencyTest, VersionOffset) {
    int offset = crust_getSectionVersionOffset();
    EXPECT_EQ(offset, 0x18);  // 24 (新布局)
}

TEST(SectionConcurrencyTest, DirectHeaderAccess) {
    SectionData* section = SectionAllocator::allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 测试 header 方法
    EXPECT_TRUE(SectionHeader::isStable(section->header.getVersion()));
    
    section->header.beginWrite();
    EXPECT_FALSE(SectionHeader::isStable(section->header.getVersion()));
    
    section->header.endWrite();
    EXPECT_TRUE(SectionHeader::isStable(section->header.getVersion()));
    EXPECT_EQ(section->header.getVersion(), 2);
    
    SectionAllocator::deallocate(section);
}

// ============================================================================
// Biome 测试
// ============================================================================

TEST(SectionBiomeTest, DominantBiome) {
    void* section = crust_allocSectionEmpty();
    ASSERT_NE(section, nullptr);
    
    // 设置主导 biome
    crust_setSectionDominantBiome(section, 123);
    EXPECT_EQ(crust_getSectionDominantBiome(section), 123);
    
    // 更改
    crust_setSectionDominantBiome(section, 456);
    EXPECT_EQ(crust_getSectionDominantBiome(section), 456);
    
    crust_freeSection(section);
}

TEST(SectionBiomeTest, BiomePaletteSize) {
    SectionData* section = SectionAllocator::allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 默认调色板大小为1（单一biome）
    EXPECT_EQ(section->header.biome_palette_size, 1);
    EXPECT_TRUE(section->header.hasSingleBiome());
    
    // 设置调色板大小 > 1
    crust_setSectionBiomePaletteSize(section, 4);
    EXPECT_EQ(section->header.biome_palette_size, 4);
    EXPECT_FALSE(section->header.hasSingleBiome());
    
    SectionAllocator::deallocate(section);
}

TEST(SectionBiomeTest, BiomeOffset) {
    int offset = crust_getSectionDominantBiomeOffset();
    EXPECT_EQ(offset, 0x1C);  // 28 (新布局)
}

TEST(SectionBiomeTest, SingleBiomeOptimization) {
    SectionData* section = SectionAllocator::allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 设置单一 biome
    section->header.dominant_biome_id = 42;
    section->header.biome_palette_size = 1;
    
    // 单一 biome 时应返回 dominant biome
    EXPECT_EQ(section->header.getBiome(), 42);
    EXPECT_TRUE(section->header.hasSingleBiome());
    
    // 如果调色板大小 > 1，需要复杂查找
    section->header.biome_palette_size = 4;
    EXPECT_FALSE(section->header.hasSingleBiome());
    // getBiome() 仍然返回 dominant，但调用者应该检查 hasSingleBiome()
    EXPECT_EQ(section->header.getBiome(), 42);
    
    SectionAllocator::deallocate(section);
}
