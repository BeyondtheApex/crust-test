/**
 * test_crust_region_compressed.cpp - v3 压缩格式单元测试
 */

#include <gtest/gtest.h>
#include <io/CrustRegionCompressed.h>
#include <io/CrustRegionCompressedIO.h>
#include <io/CompressorHelper.h>
#include <world/World.h>
#include <world/ChunkColumn.h>
#include <section/Section.h>
#include <memory/SectionData.h>
#include <memory/GlobalPools.h>

#include <filesystem>
#include <fstream>
#include <cstdio>
#include <random>

using namespace crust;
using namespace crust::io;

class CrustRegionCompressedTest : public ::testing::Test {
protected:
    std::string testFilePath;
    
    void SetUp() override {
        testFilePath = "test_compressed_region.crust3";
        // 删除可能存在的旧文件
        std::remove(testFilePath.c_str());
    }
    
    void TearDown() override {
        std::remove(testFilePath.c_str());
    }
    
    // 创建测试 World 并填充数据
    std::unique_ptr<World> createTestWorld(int numChunks = 4) {
        auto world = std::make_unique<World>(1, true);
        
        for (int i = 0; i < numChunks; i++) {
            int cx = i % 2;
            int cz = i / 2;
            
            world->loadSection(cx, 0, cz);
            Section* section = world->getSection(cx, 0, cz);
            if (section) {
                section->inflate();
                SectionData* data = section->getSectionData();
                if (data) {
                    // 填充一些测试数据
                    for (int j = 0; j < 4096; j++) {
                        data->blocks[j] = static_cast<uint16_t>((i + 1) * 100 + (j % 256));
                    }
                }
            }
        }
        
        return world;
    }
};

// ============================================================================
// 格式结构测试
// ============================================================================

TEST_F(CrustRegionCompressedTest, RegionHeaderV3Size) {
    // RegionHeaderV3 应该是 4096 字节
    EXPECT_EQ(sizeof(RegionHeaderV3), 4096);
}

TEST_F(CrustRegionCompressedTest, ChunkIndexEntrySize) {
    // ChunkIndexEntry 应该是 32 字节
    EXPECT_EQ(sizeof(ChunkIndexEntry), 32);
}

TEST_F(CrustRegionCompressedTest, HeaderMagicValidation) {
    RegionHeaderV3 header;
    
    // 默认构造的 header 应该有效 (构造函数已设置 magic 和 version)
    EXPECT_TRUE(header.isValid());
    EXPECT_EQ(header.version, CRUST3_VERSION);
    
    // 损坏 magic 后应该无效
    header.magic = 0;
    EXPECT_FALSE(header.isValid());
}

// ============================================================================
// 压缩工具测试
// ============================================================================

TEST_F(CrustRegionCompressedTest, LZ4CompressionRoundTrip) {
    // 创建测试数据 - 有重复模式，便于压缩
    std::vector<uint8_t> original(8192);
    for (size_t i = 0; i < original.size(); i++) {
        original[i] = static_cast<uint8_t>(i % 64);  // 重复模式
    }
    
    // 压缩
    CompressionConfig config{CompressionType::LZ4, CompressionLevel::DEFAULT};
    std::vector<uint8_t> compressed = CompressorHelper::compress(original, config);
    
    // 压缩后应该更小
    EXPECT_LT(compressed.size(), original.size());
    
    // 解压
    std::vector<uint8_t> decompressed = CompressorHelper::decompressToVector(
        compressed.data(), compressed.size(),
        original.size(), CompressionType::LZ4
    );
    
    // 验证数据完整性
    EXPECT_EQ(decompressed.size(), original.size());
    EXPECT_EQ(decompressed, original);
}

TEST_F(CrustRegionCompressedTest, NoCompressionPassthrough) {
    std::vector<uint8_t> original = {1, 2, 3, 4, 5, 6, 7, 8};
    
    CompressionConfig config{CompressionType::NONE, CompressionLevel::DEFAULT};
    std::vector<uint8_t> result = CompressorHelper::compress(original, config);
    
    // 无压缩应该返回原始数据
    EXPECT_EQ(result, original);
}

// ============================================================================
// Writer 测试
// ============================================================================

TEST_F(CrustRegionCompressedTest, WriterCreateFile) {
    CrustRegionCompressedWriter::Options opts;
    opts.minSectionY = -4;
    opts.maxSectionY = 19;
    
    {
        CrustRegionCompressedWriter writer(testFilePath, opts);
    }
    
    // 文件应该存在
    std::ifstream f(testFilePath);
    EXPECT_TRUE(f.good());
}

TEST_F(CrustRegionCompressedTest, WriteEmptyRegion) {
    CrustRegionCompressedWriter::Options opts;
    
    {
        CrustRegionCompressedWriter writer(testFilePath, opts);
        // 不写入任何数据，直接关闭
    }
    
    // 文件应该至少有 header 大小
    std::ifstream f(testFilePath, std::ios::binary | std::ios::ate);
    EXPECT_GE(f.tellg(), sizeof(RegionHeaderV3));
}

TEST_F(CrustRegionCompressedTest, WriteFromWorld) {
    auto world = createTestWorld(4);
    
    CrustRegionCompressedWriter::Options opts;
    opts.compression = {CompressionType::LZ4, CompressionLevel::DEFAULT};
    
    int written = 0;
    {
        CrustRegionCompressedWriter writer(testFilePath, opts);
        written = writer.writeFromWorld(world.get(), 0, 0, 1, 1);
    }
    
    EXPECT_EQ(written, 4);  // 4 个区块
}

// ============================================================================
// Reader 测试
// ============================================================================

TEST_F(CrustRegionCompressedTest, ReadEmptyRegion) {
    // 先写入空区域
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
    }
    
    // 读取
    CrustRegionCompressedReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    auto stats = reader.getStats();
    EXPECT_EQ(stats.chunkCount, 0);
}

TEST_F(CrustRegionCompressedTest, WriteAndReadSingleChunk) {
    auto world = createTestWorld(1);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 0, 0);
    }
    
    // 读取
    CrustRegionCompressedReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    auto stats = reader.getStats();
    EXPECT_EQ(stats.chunkCount, 1);
    EXPECT_GT(stats.compressionRatio, 0.0);  // 应该有压缩效果
}

TEST_F(CrustRegionCompressedTest, WriteAndReadMultipleChunks) {
    auto world = createTestWorld(4);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 1, 1);
    }
    
    // 读取
    CrustRegionCompressedReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    auto stats = reader.getStats();
    EXPECT_EQ(stats.chunkCount, 4);
}

TEST_F(CrustRegionCompressedTest, DecompressChunk) {
    auto world = createTestWorld(1);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 0, 0);
    }
    
    // 读取并解压
    CrustRegionCompressedReader reader(testFilePath);
    std::vector<uint8_t> data = reader.decompressChunk(0, 0);
    
    // 解压后数据应该非空
    EXPECT_FALSE(data.empty());
    EXPECT_GE(data.size(), 16);  // 至少有区块头部
}

TEST_F(CrustRegionCompressedTest, LoadToWorld) {
    auto sourceWorld = createTestWorld(4);
    
    // 保存原始数据用于比较
    Section* origSection = sourceWorld->getSection(0, 0, 0);
    uint16_t originalBlock = 0;
    if (origSection && origSection->getSectionData()) {
        originalBlock = origSection->getSectionData()->blocks[0];
    }
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(sourceWorld.get(), 0, 0, 1, 1);
    }
    
    // 创建新 World 并加载
    auto targetWorld = std::make_unique<World>(2, true);
    CrustRegionCompressedReader reader(testFilePath);
    int loaded = reader.loadToWorld(targetWorld.get(), 0, 0);
    
    EXPECT_EQ(loaded, 4);
    
    // 验证数据
    Section* loadedSection = targetWorld->getSection(0, 0, 0);
    ASSERT_NE(loadedSection, nullptr);
    ASSERT_NE(loadedSection->getSectionData(), nullptr);
    EXPECT_EQ(loadedSection->getSectionData()->blocks[0], originalBlock);
}

TEST_F(CrustRegionCompressedTest, LoadToWorldWithOffset) {
    auto sourceWorld = createTestWorld(1);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(sourceWorld.get(), 0, 0, 0, 0);
    }
    
    // 加载到偏移位置
    auto targetWorld = std::make_unique<World>(2, true);
    CrustRegionCompressedReader reader(testFilePath);
    int loaded = reader.loadToWorld(targetWorld.get(), 10, 20);  // 偏移 (10, 20)
    
    EXPECT_EQ(loaded, 1);
    
    // 原始位置应该为空
    EXPECT_EQ(targetWorld->getSection(0, 0, 0), nullptr);
    
    // 偏移位置应该有数据
    Section* section = targetWorld->getSection(10, 0, 20);
    EXPECT_NE(section, nullptr);
}

TEST_F(CrustRegionCompressedTest, ForEachChunk) {
    auto world = createTestWorld(4);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 1, 1);
    }
    
    // 遍历
    CrustRegionCompressedReader reader(testFilePath);
    int count = 0;
    reader.forEachChunk([&](const ChunkIndexEntry& entry) {
        EXPECT_TRUE(entry.isValid());
        count++;
    });
    
    EXPECT_EQ(count, 4);
}

TEST_F(CrustRegionCompressedTest, CompressionStats) {
    auto world = createTestWorld(4);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        opts.compression = {CompressionType::LZ4, CompressionLevel::DEFAULT};
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 1, 1);
    }
    
    // 获取统计
    CrustRegionCompressedReader reader(testFilePath);
    auto stats = reader.getStats();
    
    EXPECT_EQ(stats.chunkCount, 4);
    EXPECT_GT(stats.compressedSize, 0);
    EXPECT_GT(stats.uncompressedSize, 0);
    EXPECT_LT(stats.compressedSize, stats.uncompressedSize);  // 压缩后更小
    EXPECT_GT(stats.compressionRatio, 0.0);
    EXPECT_LT(stats.compressionRatio, 1.0);
}

// ============================================================================
// 边界条件测试
// ============================================================================

TEST_F(CrustRegionCompressedTest, NonExistentChunk) {
    auto world = createTestWorld(1);
    
    // 写入
    {
        CrustRegionCompressedWriter::Options opts;
        CrustRegionCompressedWriter writer(testFilePath, opts);
        writer.writeFromWorld(world.get(), 0, 0, 0, 0);
    }
    
    // 尝试读取不存在的区块
    CrustRegionCompressedReader reader(testFilePath);
    std::vector<uint8_t> data = reader.decompressChunk(100, 100);
    
    EXPECT_TRUE(data.empty());
}

TEST_F(CrustRegionCompressedTest, InvalidFile) {
    // 创建一个太小的文件 (小于 header 大小)
    {
        std::ofstream f(testFilePath, std::ios::binary);
        f << "x";  // 只写 1 字节
    }
    
    CrustRegionCompressedReader reader(testFilePath);
    EXPECT_FALSE(reader.isValid());
}
