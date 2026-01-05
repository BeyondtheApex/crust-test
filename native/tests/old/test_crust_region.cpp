/**
 * test_crust_region.cpp - Crust Region Format 测试
 * 
 * 测试区域文件的序列化和反序列化功能
 */

#include <gtest/gtest.h>
#include <io/CrustRegionFile.h>
#include <cstdio>
#include <filesystem>

using namespace crust::io;

namespace fs = std::filesystem;

class CrustRegionTest : public ::testing::Test {
protected:
    std::string testFilePath;
    
    void SetUp() override {
        // 创建测试目录
        fs::create_directories("test_output");
        testFilePath = "test_output/test_region.crust";
    }
    
    void TearDown() override {
        // 清理测试文件
        fs::remove(testFilePath);
    }
    
    // 创建测试用的 Section 数据
    SerializedChunk::SectionData createTestSection(int8_t sectionY, bool withBlocks, bool withLight) {
        SerializedChunk::SectionData sec;
        sec.sectionY = sectionY;
        sec.flags = 0;
        
        if (withBlocks) {
            sec.flags |= SECTION_FLAG_HAS_BLOCKS;
            sec.blockData.resize(SERIALIZED_BLOCK_DATA_SIZE);
            // 填充一些测试数据
            for (size_t i = 0; i < sec.blockData.size(); i += 2) {
                uint16_t blockId = static_cast<uint16_t>(i % 256);
                sec.blockData[i] = blockId & 0xFF;
                sec.blockData[i + 1] = (blockId >> 8) & 0xFF;
            }
        }
        
        if (withLight) {
            sec.flags |= SECTION_FLAG_HAS_LIGHT;
            sec.lightData.resize(SERIALIZED_LIGHT_DATA_SIZE);
            // 填充一些光照数据
            for (size_t i = 0; i < sec.lightData.size(); i++) {
                sec.lightData[i] = static_cast<uint8_t>(i % 256);
            }
        }
        
        // LOD Header - 与 LODHeader.h 格式一致
        sec.dominantBlockId = 1;  // Stone
        sec.nonEmptyCount = 128;
        sec.tickingCount = 0;
        sec.fluidCount = 0;
        sec.averageLight = 8;
        sec.physicsMask = 0x3F;
        sec.roughness = 64;
        sec.uniformLight = 0;
        
        return sec;
    }
    
    // 创建测试用的 Chunk
    SerializedChunk createTestChunk(int32_t chunkX, int32_t chunkZ, int numSections) {
        SerializedChunk chunk;
        chunk.chunkX = chunkX;
        chunk.chunkZ = chunkZ;
        
        // 添加 sections (从 -4 开始，模拟原版高度)
        for (int i = 0; i < numSections; i++) {
            int8_t sectionY = static_cast<int8_t>(i - 4);
            chunk.sections.push_back(createTestSection(sectionY, true, true));
        }
        
        // 添加高度图
        chunk.heightmapFlags = REGION_HM_MOTION_BLOCKING | REGION_HM_WORLD_SURFACE;
        chunk.motionBlocking.resize(256);
        chunk.worldSurface.resize(256);
        for (int i = 0; i < 256; i++) {
            chunk.motionBlocking[i] = static_cast<int16_t>(64 + (i % 16));
            chunk.worldSurface[i] = static_cast<int16_t>(63 + (i % 16));
        }
        
        return chunk;
    }
};

// 测试 FileHeader 结构
TEST_F(CrustRegionTest, FileHeaderSize) {
    EXPECT_EQ(sizeof(FileHeader), 64);
}

TEST_F(CrustRegionTest, ChunkEntrySize) {
    EXPECT_EQ(sizeof(ChunkEntry), 24);
}

TEST_F(CrustRegionTest, ChunkDataHeaderSize) {
    EXPECT_EQ(sizeof(ChunkDataHeader), 16);
}

TEST_F(CrustRegionTest, SectionHeaderSize) {
    EXPECT_EQ(sizeof(SectionHeader), 2);
}

// 测试 FileHeader 验证
TEST_F(CrustRegionTest, FileHeaderValidation) {
    FileHeader header;
    EXPECT_TRUE(header.isValid());
    
    header.magic = 0x12345678;
    EXPECT_FALSE(header.isValid());
}

// 测试 ChunkDataHeader 的 section mask 操作
TEST_F(CrustRegionTest, ChunkDataHeaderSectionMask) {
    ChunkDataHeader header;
    int8_t minY = -4;
    
    EXPECT_FALSE(header.hasSection(0, minY));
    
    header.setSection(0, minY);
    EXPECT_TRUE(header.hasSection(0, minY));
    
    header.setSection(10, minY);
    EXPECT_TRUE(header.hasSection(10, minY));
    
    EXPECT_EQ(header.countSections(), 2);
}

// 测试单个区块的写入和读取
TEST_F(CrustRegionTest, WriteAndReadSingleChunk) {
    // 写入
    {
        CrustRegionWriter writer(testFilePath, 0, 0, 0, 0);
        
        SerializedChunk chunk = createTestChunk(0, 0, 24);
        EXPECT_TRUE(writer.writeChunk(chunk));
        
        writer.finish();
    }
    
    // 读取
    {
        CrustRegionReader reader(testFilePath);
        ASSERT_TRUE(reader.isValid());
        
        EXPECT_EQ(reader.getHeader().chunk_count, 1);
        EXPECT_EQ(reader.getHeader().min_x, 0);
        EXPECT_EQ(reader.getHeader().max_x, 0);
        
        EXPECT_TRUE(reader.hasChunk(0, 0));
        EXPECT_FALSE(reader.hasChunk(1, 0));
        
        auto chunk = reader.readChunk(0, 0);
        ASSERT_NE(chunk, nullptr);
        
        EXPECT_EQ(chunk->chunkX, 0);
        EXPECT_EQ(chunk->chunkZ, 0);
        EXPECT_EQ(chunk->sections.size(), 24);
        
        // 验证高度图
        EXPECT_EQ(chunk->heightmapFlags, REGION_HM_MOTION_BLOCKING | REGION_HM_WORLD_SURFACE);
        EXPECT_EQ(chunk->motionBlocking.size(), 256);
        EXPECT_EQ(chunk->worldSurface.size(), 256);
    }
}

// 测试多个区块的写入和读取
TEST_F(CrustRegionTest, WriteAndReadMultipleChunks) {
    const int32_t minX = -2, maxX = 2;
    const int32_t minZ = -2, maxZ = 2;
    
    // 写入
    {
        CrustRegionWriter writer(testFilePath, minX, minZ, maxX, maxZ);
        
        for (int32_t z = minZ; z <= maxZ; z++) {
            for (int32_t x = minX; x <= maxX; x++) {
                SerializedChunk chunk = createTestChunk(x, z, 24);
                EXPECT_TRUE(writer.writeChunk(chunk));
            }
        }
        
        writer.finish();
    }
    
    // 读取
    {
        CrustRegionReader reader(testFilePath);
        ASSERT_TRUE(reader.isValid());
        
        int expectedCount = (maxX - minX + 1) * (maxZ - minZ + 1);
        EXPECT_EQ(reader.getHeader().chunk_count, static_cast<uint32_t>(expectedCount));
        
        // 遍历所有区块
        int count = 0;
        reader.forEachChunk([&count](const SerializedChunk& chunk) {
            count++;
            EXPECT_EQ(chunk.sections.size(), 24);
        });
        EXPECT_EQ(count, expectedCount);
        
        // 随机访问
        auto chunk = reader.readChunk(0, 0);
        ASSERT_NE(chunk, nullptr);
        EXPECT_EQ(chunk->chunkX, 0);
        EXPECT_EQ(chunk->chunkZ, 0);
    }
}
