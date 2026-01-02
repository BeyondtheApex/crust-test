/**
 * Section 单元测试
 */

#include <gtest/gtest.h>
#include "section/Section.h"

using namespace crust;

class SectionTest : public ::testing::Test {
protected:
    Section* section;
    
    void SetUp() override {
        section = new Section();
    }
    
    void TearDown() override {
        delete section;
    }
};

// 测试初始状态
TEST_F(SectionTest, InitialState) {
    // 新 Section 应该全是空气
    EXPECT_EQ(section->getBlock(0, 0, 0), AIR_BLOCK_ID);
    EXPECT_EQ(section->getBlock(15, 15, 15), AIR_BLOCK_ID);
    EXPECT_TRUE(section->isEmpty());
    EXPECT_EQ(section->getTransparency(), Transparency::FULL_AIR);
}

// 测试方块设置和获取
TEST_F(SectionTest, SetGetBlock) {
    section->setBlock(5, 10, 3, 100);
    EXPECT_EQ(section->getBlock(5, 10, 3), 100);
    
    section->setBlock(0, 0, 0, 1);
    EXPECT_EQ(section->getBlock(0, 0, 0), 1);
    
    section->setBlock(15, 15, 15, 65535);
    EXPECT_EQ(section->getBlock(15, 15, 15), 65535);
}

// 测试边界检查
TEST_F(SectionTest, BoundaryCheck) {
    // 越界应该返回空气
    EXPECT_EQ(section->getBlock(-1, 0, 0), AIR_BLOCK_ID);
    EXPECT_EQ(section->getBlock(16, 0, 0), AIR_BLOCK_ID);
    EXPECT_EQ(section->getBlock(0, -1, 0), AIR_BLOCK_ID);
    EXPECT_EQ(section->getBlock(0, 16, 0), AIR_BLOCK_ID);
}

// 测试填充
TEST_F(SectionTest, Fill) {
    section->fill(42);
    
    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                EXPECT_EQ(section->getBlock(x, y, z), 42);
            }
        }
    }
    
    EXPECT_FALSE(section->isEmpty());
    EXPECT_EQ(section->getTransparency(), Transparency::FULL_SOLID);
}

// 测试未保存标记
TEST_F(SectionTest, UnsavedFlag) {
    EXPECT_FALSE(section->isUnsaved());
    
    // 手动设置脏标记（因为 Section::setBlock 不再自动设置）
    section->setFlag(Section::FLAG_UNSAVED);
    EXPECT_TRUE(section->isUnsaved());
    
    section->clearFlag(Section::FLAG_UNSAVED);
    EXPECT_FALSE(section->isUnsaved());
}

// 测试光照
TEST_F(SectionTest, Light) {
    // 默认没有光照数据
    EXPECT_EQ(section->getBlockLight(0, 0, 0), 0);
    EXPECT_EQ(section->getSkyLight(0, 0, 0), 15); // 默认最大天空光
    
    // 设置光照会分配数据
    section->setBlockLight(5, 5, 5, 10);
    EXPECT_EQ(section->getBlockLight(5, 5, 5), 10);
    
    section->setSkyLight(5, 5, 5, 8);
    EXPECT_EQ(section->getSkyLight(5, 5, 5), 8);
}

// 测试克隆
TEST_F(SectionTest, Clone) {
    section->setBlock(5, 5, 5, 123);
    section->setBlockLight(5, 5, 5, 10);
    
    Section* clone = section->clone();
    
    EXPECT_EQ(clone->getBlock(5, 5, 5), 123);
    EXPECT_EQ(clone->getBlockLight(5, 5, 5), 10);
    
    // 修改原始不影响克隆
    section->setBlock(5, 5, 5, 456);
    EXPECT_EQ(clone->getBlock(5, 5, 5), 123);
    
    delete clone;
}

// 测试内容哈希
TEST_F(SectionTest, ContentHash) {
    section->fill(0);
    section->updateContentHash();
    uint64_t hash1 = section->getContentHash();
    
    section->setBlock(0, 0, 0, 1);
    section->updateContentHash();
    uint64_t hash2 = section->getContentHash();
    
    EXPECT_NE(hash1, hash2);
    
    // 相同内容应该有相同哈希
    section->setBlock(0, 0, 0, 0);
    section->updateContentHash();
    uint64_t hash3 = section->getContentHash();
    
    EXPECT_EQ(hash1, hash3);
}
