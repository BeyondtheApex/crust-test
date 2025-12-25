/**
 * SectionData 测试
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "memory/ComplexDataConstants.h"  // INVALID_COMPLEX_ID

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

TEST(SectionDataPoolLegacyAPITest, AllocateAndFree) {
    SectionData* section = SectionDataPool::getInstance().allocate();
    ASSERT_NE(section, nullptr);
    
    // 检查对齐
    EXPECT_EQ(reinterpret_cast<uintptr_t>(section) % 128, 0);
    
    SectionDataPool::getInstance().deallocate(section);
}

TEST(SectionDataPoolLegacyAPITest, AllocateEmpty) {
    SectionData* section = SectionDataPool::getInstance().allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 检查初始化
    EXPECT_EQ(section->header.state, static_cast<uint8_t>(SectionState::EMPTY));
    // reserved_04 是保留字段（原 complex_id），初始化为 0
    EXPECT_EQ(section->header.reserved_04, 0);
    
    // allocateEmpty() 保证初始化 light（即使从池中重用 section）
    // 参见 SectionDataPool::allocateEmpty() 的实现
    EXPECT_EQ(section->block_light[0], 0);
    EXPECT_EQ(section->sky_light[0], 0xFF);
    
    SectionDataPool::getInstance().deallocate(section);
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
    
    // allocateEmpty() 保证初始化 light
    uint8_t* skyLight = crust_getSectionSkyLight(section);
    ASSERT_NE(skyLight, nullptr);
    EXPECT_EQ(skyLight[0], 0xFF);
    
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
// UnifiedComplexDataStore 测试 (替代废弃的 GlobalComplexDataStore)
// ============================================================================

#include "memory/UnifiedComplexDataStore.h"

TEST(UnifiedComplexDataStoreBasicTest, AllocateRelease) {
    uint32_t id = UnifiedComplexDataStore::instance().allocate();
    EXPECT_NE(id, INVALID_COMPLEX_ID);
    
    UnifiedComplexDataStore::instance().release(id);
}

TEST(UnifiedComplexDataStoreBasicTest, SectionComplexId) {
    // 测试 Section 的 unified_complex_id_ (不是 SectionData.header.complex_id，后者已废弃)
    uint32_t id = UnifiedComplexDataStore::instance().allocate();
    EXPECT_NE(id, INVALID_COMPLEX_ID);
    
    // 清理
    UnifiedComplexDataStore::instance().release(id);
}

TEST(UnifiedComplexDataStoreBasicTest, MultipleAllocations) {
    std::vector<uint32_t> ids;
    for (int i = 0; i < 100; ++i) {
        uint32_t id = UnifiedComplexDataStore::instance().allocate();
        EXPECT_NE(id, INVALID_COMPLEX_ID);
        ids.push_back(id);
    }
    
    for (uint32_t id : ids) {
        UnifiedComplexDataStore::instance().release(id);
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
    SectionData* section = SectionDataPool::getInstance().allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 测试 header 方法
    EXPECT_TRUE(SectionHeader::isStable(section->header.getVersion()));
    
    section->header.beginWrite();
    EXPECT_FALSE(SectionHeader::isStable(section->header.getVersion()));
    
    section->header.endWrite();
    EXPECT_TRUE(SectionHeader::isStable(section->header.getVersion()));
    EXPECT_EQ(section->header.getVersion(), 2);
    
    SectionDataPool::getInstance().deallocate(section);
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
    SectionData* section = SectionDataPool::getInstance().allocateEmpty();
    ASSERT_NE(section, nullptr);
    
    // 默认调色板大小为1（单一biome）
    EXPECT_EQ(section->header.biome_palette_size, 1);
    EXPECT_TRUE(section->header.hasSingleBiome());
    
    // 设置调色板大小 > 1
    crust_setSectionBiomePaletteSize(section, 4);
    EXPECT_EQ(section->header.biome_palette_size, 4);
    EXPECT_FALSE(section->header.hasSingleBiome());
    
    SectionDataPool::getInstance().deallocate(section);
}

TEST(SectionBiomeTest, BiomeOffset) {
    int offset = crust_getSectionDominantBiomeOffset();
    EXPECT_EQ(offset, 0x1C);  // 28 (新布局)
}

TEST(SectionBiomeTest, SingleBiomeOptimization) {
    SectionData* section = SectionDataPool::getInstance().allocateEmpty();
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
    
    SectionDataPool::getInstance().deallocate(section);
}
