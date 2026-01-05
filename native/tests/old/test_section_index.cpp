/**
 * SectionIndex 单元测试
 */

#include <gtest/gtest.h>
#include "spatial/SectionIndex.h"

using namespace crust;

class SectionIndexTest : public ::testing::Test {
protected:
    SectionIndex* index;
    
    void SetUp() override {
        index = new SectionIndex();
    }
    
    void TearDown() override {
        delete index;
    }
};

// 测试初始状态
TEST_F(SectionIndexTest, InitialState) {
    EXPECT_TRUE(index->empty());
    EXPECT_EQ(index->size(), 0);
    EXPECT_EQ(index->get(0, 0, 0), nullptr);
}

// 测试获取或创建
TEST_F(SectionIndexTest, GetOrCreate) {
    Section* s1 = index->getOrCreate(0, 0, 0);
    EXPECT_NE(s1, nullptr);
    EXPECT_EQ(index->size(), 1);
    
    // 再次获取应该是同一个
    Section* s2 = index->getOrCreate(0, 0, 0);
    EXPECT_EQ(s1, s2);
    EXPECT_EQ(index->size(), 1);
}

// 测试负坐标
TEST_F(SectionIndexTest, NegativeCoords) {
    Section* s1 = index->getOrCreate(-1, -5, -10);
    EXPECT_NE(s1, nullptr);
    
    Section* s2 = index->get(-1, -5, -10);
    EXPECT_EQ(s1, s2);
}

// 测试方块操作
TEST_F(SectionIndexTest, BlockOperations) {
    index->setBlock(100, 200, 300, 42);
    EXPECT_EQ(index->getBlock(100, 200, 300), 42);
    
    // 不存在的位置返回空气
    EXPECT_EQ(index->getBlock(1000, 1000, 1000), AIR_BLOCK_ID);
}

// 测试负坐标方块
TEST_F(SectionIndexTest, NegativeCoordBlocks) {
    index->setBlock(-100, -200, -300, 123);
    EXPECT_EQ(index->getBlock(-100, -200, -300), 123);
}

// 测试移除
TEST_F(SectionIndexTest, Remove) {
    index->getOrCreate(0, 0, 0);
    EXPECT_EQ(index->size(), 1);
    
    index->remove(0, 0, 0);
    EXPECT_EQ(index->size(), 0);
    EXPECT_FALSE(index->contains(0, 0, 0));
}

// 测试遍历
TEST_F(SectionIndexTest, ForEach) {
    index->getOrCreate(0, 0, 0);
    index->getOrCreate(1, 2, 3);
    index->getOrCreate(-1, -1, -1);
    
    int count = 0;
    index->forEach([&count](int64_t pos, Section* s) {
        count++;
    });
    
    EXPECT_EQ(count, 3);
}

// 测试坐标转换
TEST(CoordConversionTest, WorldToSection) {
    int sx, sy, sz;
    
    SectionIndex::worldToSection(0, 0, 0, sx, sy, sz);
    EXPECT_EQ(sx, 0);
    EXPECT_EQ(sy, 0);
    EXPECT_EQ(sz, 0);
    
    SectionIndex::worldToSection(16, 32, 48, sx, sy, sz);
    EXPECT_EQ(sx, 1);
    EXPECT_EQ(sy, 2);
    EXPECT_EQ(sz, 3);
    
    SectionIndex::worldToSection(-1, -1, -1, sx, sy, sz);
    EXPECT_EQ(sx, -1);
    EXPECT_EQ(sy, -1);
    EXPECT_EQ(sz, -1);
    
    SectionIndex::worldToSection(-16, -32, -48, sx, sy, sz);
    EXPECT_EQ(sx, -1);
    EXPECT_EQ(sy, -2);
    EXPECT_EQ(sz, -3);
}

TEST(CoordConversionTest, WorldToLocal) {
    int lx, ly, lz;
    
    SectionIndex::worldToLocal(0, 0, 0, lx, ly, lz);
    EXPECT_EQ(lx, 0);
    EXPECT_EQ(ly, 0);
    EXPECT_EQ(lz, 0);
    
    SectionIndex::worldToLocal(17, 33, 49, lx, ly, lz);
    EXPECT_EQ(lx, 1);
    EXPECT_EQ(ly, 1);
    EXPECT_EQ(lz, 1);
    
    SectionIndex::worldToLocal(-1, -1, -1, lx, ly, lz);
    EXPECT_EQ(lx, 15);
    EXPECT_EQ(ly, 15);
    EXPECT_EQ(lz, 15);
}
