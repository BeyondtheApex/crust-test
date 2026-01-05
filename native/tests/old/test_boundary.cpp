/**
 * 边界条件测试 - 极端情况和边界值
 */

#include <gtest/gtest.h>
#include "world/World.h"
#include "section/Palette.h"
#include "spatial/SectionIndex.h"

using namespace crust;

class BoundaryTest : public ::testing::Test {
protected:
    World* world;
    
    void SetUp() override {
        WorldManager::getInstance().destroyAll();
        world = WorldManager::getInstance().createWorld(0, false);
    }
    
    void TearDown() override {
        WorldManager::getInstance().destroyAll();
    }
};

// 极端坐标测试
TEST_F(BoundaryTest, ExtremeCoordinates) {
    // 非常大的正坐标
    world->setBlock(1000000, 1000000, 1000000, 100);
    EXPECT_EQ(world->getBlock(1000000, 1000000, 1000000), 100);
    
    // 非常大的负坐标
    world->setBlock(-1000000, -1000000, -1000000, 200);
    EXPECT_EQ(world->getBlock(-1000000, -1000000, -1000000), 200);
}

// Section 边界测试
TEST_F(BoundaryTest, SectionBoundaries) {
    // 测试 Section 边界处的方块
    // Section 0 的边界
    world->setBlock(15, 15, 15, 1);  // Section (0,0,0) 的最后一个方块
    world->setBlock(16, 16, 16, 2);  // Section (1,1,1) 的第一个方块
    
    EXPECT_EQ(world->getBlock(15, 15, 15), 1);
    EXPECT_EQ(world->getBlock(16, 16, 16), 2);
    
    // 负边界
    world->setBlock(-1, -1, -1, 3);   // Section (-1,-1,-1)
    world->setBlock(-16, -16, -16, 4); // Section (-1,-1,-1) 的第一个方块
    world->setBlock(-17, -17, -17, 5); // Section (-2,-2,-2)
    
    EXPECT_EQ(world->getBlock(-1, -1, -1), 3);
    EXPECT_EQ(world->getBlock(-16, -16, -16), 4);
    EXPECT_EQ(world->getBlock(-17, -17, -17), 5);
}

// 调色板溢出测试
TEST_F(BoundaryTest, PaletteOverflow) {
    Section section;
    
    // 填充 257 种不同的方块，超过 8 位调色板
    for (int i = 0; i < 257 && i < SECTION_VOLUME; ++i) {
        int x = i % 16;
        int y = (i / 16) % 16;
        int z = i / 256;
        section.setBlock(x, y, z, static_cast<uint16_t>(i));
    }
    
    // 验证所有值正确
    for (int i = 0; i < 257 && i < SECTION_VOLUME; ++i) {
        int x = i % 16;
        int y = (i / 16) % 16;
        int z = i / 256;
        EXPECT_EQ(section.getBlock(x, y, z), static_cast<uint16_t>(i));
    }
}

// 压缩存储边界测试
TEST_F(BoundaryTest, CompressedStorageBoundary) {
    CompressedBlockStorage storage;
    uint16_t blocks[SECTION_VOLUME];
    
    // 恰好 256 种方块 (8位边界)
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        blocks[i] = static_cast<uint16_t>(i % 256);
    }
    
    storage.compress(blocks);
    EXPECT_EQ(storage.getBitsPerEntry(), 8);
    
    // 验证
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        EXPECT_EQ(storage.get(i), blocks[i]);
    }
}

// 坐标打包边界测试
TEST(CoordPackingTest, PackUnpackBoundary) {
    // 测试打包/解包的边界值
    struct TestCase {
        int sx, sy, sz;
    };
    
    std::vector<TestCase> cases = {
        {0, 0, 0},
        {1, 1, 1},
        {-1, -1, -1},
        {1000000, 2000000, 1000000},
        {-1000000, -2000000, -1000000},
    };
    
    for (const auto& tc : cases) {
        int64_t packed = packSectionPos(tc.sx, tc.sy, tc.sz);
        
        int rx, ry, rz;
        unpackSectionPos(packed, rx, ry, rz);
        
        EXPECT_EQ(rx, tc.sx) << "X mismatch for (" << tc.sx << "," << tc.sy << "," << tc.sz << ")";
        EXPECT_EQ(ry, tc.sy) << "Y mismatch for (" << tc.sx << "," << tc.sy << "," << tc.sz << ")";
        EXPECT_EQ(rz, tc.sz) << "Z mismatch for (" << tc.sx << "," << tc.sy << "," << tc.sz << ")";
    }
}

// 空 Section 边界测试
TEST_F(BoundaryTest, EmptySectionBehavior) {
    // 未加载的 Section 应返回空气
    EXPECT_EQ(world->getBlock(99999, 99999, 99999), AIR_BLOCK_ID);
    EXPECT_FALSE(world->hasSection(99999 >> 4, 99999 >> 4, 99999 >> 4));
}

// 光照边界值测试
TEST(SectionBoundaryTest, LightBoundary) {
    Section section;
    section.allocateLightData();
    
    // 测试光照值边界 (0-15)
    section.setBlockLight(0, 0, 0, 0);
    EXPECT_EQ(section.getBlockLight(0, 0, 0), 0);
    
    section.setBlockLight(0, 0, 0, 15);
    EXPECT_EQ(section.getBlockLight(0, 0, 0), 15);
    
    // 超过 15 应该被截断到 4 位
    section.setBlockLight(0, 0, 0, 255);
    EXPECT_EQ(section.getBlockLight(0, 0, 0), 15); // 255 & 0x0F = 15
}

// 生物群系边界测试
TEST(SectionBoundaryTest, BiomeBoundary) {
    Section section;
    
    // 生物群系是 4x4x4 分辨率
    section.setBiome(0, 0, 0, 100);
    EXPECT_EQ(section.getBiome(0, 0, 0), 100);
    
    section.setBiome(3, 3, 3, 200);
    EXPECT_EQ(section.getBiome(3, 3, 3), 200);
    
    // 越界应该返回 0
    EXPECT_EQ(section.getBiome(4, 0, 0), 0);
    EXPECT_EQ(section.getBiome(-1, 0, 0), 0);
}
