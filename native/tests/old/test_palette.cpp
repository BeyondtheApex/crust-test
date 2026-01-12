/**
 * Palette 单元测试
 */

#include <gtest/gtest.h>
#include "section/Palette.h"

using namespace crust;

class PaletteTest : public ::testing::Test {
protected:
    Palette* palette;
    
    void SetUp() override {
        palette = new Palette();
    }
    
    void TearDown() override {
        delete palette;
    }
};

// 测试初始状态
TEST_F(PaletteTest, InitialState) {
    EXPECT_EQ(palette->size(), 0);
}

// 测试添加和获取
TEST_F(PaletteTest, AddAndGet) {
    int idx1 = palette->getOrAddIndex(100);
    EXPECT_EQ(idx1, 0);
    EXPECT_EQ(palette->getBlockId(0), 100);
    
    int idx2 = palette->getOrAddIndex(200);
    EXPECT_EQ(idx2, 1);
    EXPECT_EQ(palette->getBlockId(1), 200);
    
    // 重复添加应该返回相同索引
    int idx3 = palette->getOrAddIndex(100);
    EXPECT_EQ(idx3, 0);
    EXPECT_EQ(palette->size(), 2);
}

// 测试位宽计算
TEST_F(PaletteTest, BitsPerEntry) {
    EXPECT_EQ(Palette::calculateBits(1), 1);
    EXPECT_EQ(Palette::calculateBits(2), 1);
    EXPECT_EQ(Palette::calculateBits(3), 2);
    EXPECT_EQ(Palette::calculateBits(4), 2);
    EXPECT_EQ(Palette::calculateBits(5), 4);
    EXPECT_EQ(Palette::calculateBits(16), 4);
    EXPECT_EQ(Palette::calculateBits(17), 8);
    EXPECT_EQ(Palette::calculateBits(256), 8);
    EXPECT_EQ(Palette::calculateBits(257), 16);
}

// 测试压缩存储
class CompressedStorageTest : public ::testing::Test {
protected:
    CompressedBlockStorage* storage;
    
    void SetUp() override {
        storage = new CompressedBlockStorage();
    }
    
    void TearDown() override {
        delete storage;
    }
};

// 测试压缩和解压
TEST_F(CompressedStorageTest, CompressDecompress) {
    uint16_t original[SECTION_VOLUME];
    
    // 填充测试数据 (只有 2 种方块)
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        original[i] = (i % 2 == 0) ? 0 : 1;
    }
    
    storage->compress(original);
    
    // 应该使用 1 位压缩
    EXPECT_EQ(storage->getBitsPerEntry(), 1);
    EXPECT_TRUE(storage->isCompressed());
    
    // 解压验证
    uint16_t decompressed[SECTION_VOLUME];
    storage->decompress(decompressed);
    
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        EXPECT_EQ(decompressed[i], original[i]);
    }
}

// 测试单点读写
TEST_F(CompressedStorageTest, GetSet) {
    uint16_t original[SECTION_VOLUME] = {0};
    original[100] = 5;
    original[1000] = 10;
    
    storage->compress(original);
    
    EXPECT_EQ(storage->get(100), 5);
    EXPECT_EQ(storage->get(1000), 10);
    EXPECT_EQ(storage->get(0), 0);
}

// 测试内存使用
TEST_F(CompressedStorageTest, MemoryUsage) {
    uint16_t original[SECTION_VOLUME];
    
    // 只有 1 种方块
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        original[i] = 42;
    }
    
    storage->compress(original);
    
    // 1 位压缩: 4096 / 8 = 512 字节 + 调色板
    size_t memUsage = storage->getMemoryUsage();
    EXPECT_LT(memUsage, 1024); // 应该远小于 8KB (未压缩)
}
