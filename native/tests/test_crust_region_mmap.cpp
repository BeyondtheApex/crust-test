/**
 * test_crust_region_mmap.cpp - Crust Region mmap Format v2 测试
 * 
 * 测试 mmap 友好格式的序列化和反序列化
 */

#include <gtest/gtest.h>
#include <io/CrustRegionMmapIO.h>
#include <io/CrustRegionMmap.h>
#include <world/World.h>
#include <section/Section.h>
#include <memory/SectionData.h>
#include <cstdio>
#include <filesystem>
#include <random>

using namespace crust;
using namespace crust::io;

namespace fs = std::filesystem;

class CrustRegionMmapTest : public ::testing::Test {
protected:
    std::string testFilePath;
    
    void SetUp() override {
        fs::create_directories("test_output");
        testFilePath = "test_output/test_region_mmap.crust2";
    }
    
    void TearDown() override {
        fs::remove(testFilePath);
    }
};

// ============================================================================
// 格式结构大小测试
// ============================================================================

TEST_F(CrustRegionMmapTest, RegionFileHeaderSize) {
    EXPECT_EQ(sizeof(RegionFileHeader), 256);
}

TEST_F(CrustRegionMmapTest, ChunkDirEntrySize) {
    EXPECT_EQ(sizeof(ChunkDirEntry), 64);
}

TEST_F(CrustRegionMmapTest, FileSectionDataSize) {
    EXPECT_EQ(sizeof(FileSectionData), 12544);
}

TEST_F(CrustRegionMmapTest, ComplexDataIndexSize) {
    EXPECT_EQ(sizeof(ComplexDataIndex), 32);
}

TEST_F(CrustRegionMmapTest, HeaderMagicValidation) {
    RegionFileHeader header;
    EXPECT_TRUE(header.isValid());
    EXPECT_EQ(header.magic, CRUST2_MAGIC);
    EXPECT_EQ(header.version, CRUST2_VERSION);
}

// ============================================================================
// Writer 测试
// ============================================================================

TEST_F(CrustRegionMmapTest, WriterCreateFile) {
    CrustRegionMmapWriter::Options opts;
    opts.minSectionY = -4;
    opts.maxSectionY = 19;
    
    CrustRegionMmapWriter writer(testFilePath, opts);
    writer.finish();
    
    EXPECT_TRUE(fs::exists(testFilePath));
    EXPECT_GT(fs::file_size(testFilePath), 0);
}

TEST_F(CrustRegionMmapTest, WriteAndReadEmptyRegion) {
    // 写入空区域
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.finish();
    }
    
    // 读取
    CrustRegionMmapReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    const RegionFileHeader* header = reader.getHeader();
    ASSERT_NE(header, nullptr);
    EXPECT_EQ(header->chunk_count, 0);
    EXPECT_EQ(header->total_sections, 0);
}

// ============================================================================
// World 写入/读取测试
// ============================================================================

TEST_F(CrustRegionMmapTest, WriteAndReadSingleChunk) {
    World world(0, true);
    
    // 创建一个区块，设置一些方块
    world.loadSection(0, 0, 0);
    Section* section = world.getSection(0, 0, 0);
    ASSERT_NE(section, nullptr);
    
    section->inflate();
    section->setBlock(0, 0, 0, 1);   // Stone
    section->setBlock(8, 8, 8, 4);   // Cobblestone
    section->setBlock(15, 15, 15, 17); // Oak Log
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        opts.minSectionY = -4;
        opts.maxSectionY = 19;
        CrustRegionMmapWriter writer(testFilePath, opts);
        int count = writer.writeFromWorld(&world, 0, 0, 0, 0);
        EXPECT_EQ(count, 1);
        writer.finish();
    }
    
    // 读取
    CrustRegionMmapReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    const RegionFileHeader* header = reader.getHeader();
    ASSERT_NE(header, nullptr);
    EXPECT_EQ(header->chunk_count, 1);
    EXPECT_GE(header->total_sections, 1);
    
    // 检查区块目录
    const ChunkDirEntry* entry = reader.getChunkEntry(0, 0);
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->chunk_x, 0);
    EXPECT_EQ(entry->chunk_z, 0);
    
    // 获取 Section 数据
    const FileSectionData* fileSection = reader.getFileSectionData(0, 0, 0);
    ASSERT_NE(fileSection, nullptr);
    
    // 验证方块数据 (blocks 是 uint8_t[8192]，需要按 uint16_t 读取)
    const uint16_t* blocks = reinterpret_cast<const uint16_t*>(fileSection->blocks);
    EXPECT_EQ(blocks[0], 1);                    // (0,0,0) = Stone
    EXPECT_EQ(blocks[(8 << 8) | (8 << 4) | 8], 4);  // (8,8,8) = Cobblestone
    EXPECT_EQ(blocks[(15 << 8) | (15 << 4) | 15], 17); // (15,15,15) = Oak Log
}

TEST_F(CrustRegionMmapTest, LoadSectionDataSafe) {
    World world(1, true);
    
    // 创建测试数据
    world.loadSection(0, 0, 0);
    Section* section = world.getSection(0, 0, 0);
    ASSERT_NE(section, nullptr);
    
    section->inflate();
    SectionData* data = section->getSectionData();
    ASSERT_NE(data, nullptr);
    
    // 设置一些测试值
    data->setBlock(0, 0, 0, 100);
    data->setBlock(15, 15, 15, 200);
    data->setBlockLight(0, 0, 0, 15);
    data->setSkyLight(8, 8, 8, 10);
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&world, 0, 0, 0, 0);
        writer.finish();
    }
    
    // 读取并验证安全加载
    CrustRegionMmapReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    // 使用 loadSectionData 安全加载
    SectionData loadedData;
    loadedData.initEmpty();
    
    bool loaded = reader.loadSectionData(&loadedData, 0, 0, 0);
    EXPECT_TRUE(loaded);
    
    // 验证数据
    EXPECT_EQ(loadedData.getBlock(0, 0, 0), 100);
    EXPECT_EQ(loadedData.getBlock(15, 15, 15), 200);
    EXPECT_EQ(loadedData.getBlockLight(0, 0, 0), 15);
    EXPECT_EQ(loadedData.getSkyLight(8, 8, 8), 10);
}

TEST_F(CrustRegionMmapTest, WriteAndReadMultipleChunks) {
    World world(2, true);
    std::mt19937 rng(42);  // 固定种子保证可重复
    
    // 创建 4 个区块，每个有多个 section
    const int chunkCoords[][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
    
    for (const auto& coord : chunkCoords) {
        int cx = coord[0], cz = coord[1];
        
        // 每个区块加载 3 个 section
        for (int sy = -1; sy <= 1; sy++) {
            world.loadSection(cx, sy, cz);
            Section* section = world.getSection(cx, sy, cz);
            ASSERT_NE(section, nullptr);
            
            section->inflate();
            
            // 设置随机方块
            for (int i = 0; i < 10; i++) {
                int x = rng() % 16, y = rng() % 16, z = rng() % 16;
                uint16_t blockId = static_cast<uint16_t>(rng() % 1000);
                section->setBlock(x, y, z, blockId);
            }
        }
    }
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        int count = writer.writeFromWorld(&world, 0, 0, 1, 1);
        EXPECT_EQ(count, 4);  // 4 个区块
        writer.finish();
    }
    
    // 读取验证
    CrustRegionMmapReader reader(testFilePath);
    EXPECT_TRUE(reader.isValid());
    
    const RegionFileHeader* header = reader.getHeader();
    EXPECT_EQ(header->chunk_count, 4);
    EXPECT_EQ(header->total_sections, 12);  // 4 chunks × 3 sections
    
    // 验证每个区块
    for (const auto& coord : chunkCoords) {
        const ChunkDirEntry* entry = reader.getChunkEntry(coord[0], coord[1]);
        ASSERT_NE(entry, nullptr) << "Chunk " << coord[0] << "," << coord[1] << " not found";
        EXPECT_EQ(entry->section_count, 3);
    }
}

TEST_F(CrustRegionMmapTest, LoadToWorld) {
    World srcWorld(3, true);
    
    // 设置源数据
    srcWorld.loadSection(0, 0, 0);
    Section* srcSection = srcWorld.getSection(0, 0, 0);
    srcSection->inflate();
    srcSection->setBlock(5, 5, 5, 999);
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&srcWorld, 0, 0, 0, 0);
        writer.finish();
    }
    
    // 读取到新 World
    World dstWorld(4, true);
    CrustRegionMmapReader reader(testFilePath);
    
    int loaded = reader.loadToWorld(&dstWorld, 0, 0);
    EXPECT_GT(loaded, 0);
    
    // 验证
    Section* dstSection = dstWorld.getSection(0, 0, 0);
    ASSERT_NE(dstSection, nullptr);
    EXPECT_EQ(dstSection->getBlock(5, 5, 5), 999);
}

TEST_F(CrustRegionMmapTest, LoadToWorldWithOffset) {
    World srcWorld(5, true);
    
    // 设置源数据
    srcWorld.loadSection(0, 0, 0);
    Section* srcSection = srcWorld.getSection(0, 0, 0);
    srcSection->inflate();
    srcSection->setBlock(0, 0, 0, 123);
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&srcWorld, 0, 0, 0, 0);
        writer.finish();
    }
    
    // 读取到新 World，偏移 (10, 20)
    World dstWorld(6, true);
    CrustRegionMmapReader reader(testFilePath);
    
    int loaded = reader.loadToWorld(&dstWorld, 10, 20);
    EXPECT_GT(loaded, 0);
    
    // 原位置应该没有
    EXPECT_EQ(dstWorld.getSection(0, 0, 0), nullptr);
    
    // 偏移后的位置应该有数据
    Section* dstSection = dstWorld.getSection(10, 0, 20);
    ASSERT_NE(dstSection, nullptr);
    EXPECT_EQ(dstSection->getBlock(0, 0, 0), 123);
}

TEST_F(CrustRegionMmapTest, ForEachChunk) {
    World world(7, true);
    
    // 创建 3 个区块
    world.loadSection(0, 0, 0);
    world.loadSection(5, 0, 3);
    world.loadSection(-2, 0, -2);
    
    // 每个都 inflate
    world.getSection(0, 0, 0)->inflate();
    world.getSection(5, 0, 3)->inflate();
    world.getSection(-2, 0, -2)->inflate();
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&world, -2, -2, 5, 3);
        writer.finish();
    }
    
    // 验证 forEachChunk
    CrustRegionMmapReader reader(testFilePath);
    
    int chunkCount = 0;
    reader.forEachChunk([&](const ChunkDirEntry& entry) {
        chunkCount++;
        EXPECT_TRUE(entry.isValid());
    });
    
    EXPECT_EQ(chunkCount, 3);
}

TEST_F(CrustRegionMmapTest, ForEachSection) {
    World world(8, true);
    
    // 创建 1 个区块，多个 section
    for (int sy = -2; sy <= 2; sy++) {
        world.loadSection(0, sy, 0);
        world.getSection(0, sy, 0)->inflate();
    }
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&world, 0, 0, 0, 0);
        writer.finish();
    }
    
    // 验证 forEachSection
    CrustRegionMmapReader reader(testFilePath);
    
    int sectionCount = 0;
    reader.forEachSection([&](int32_t cx, int32_t cz, int8_t sy, const FileSectionData* data) {
        EXPECT_EQ(cx, 0);
        EXPECT_EQ(cz, 0);
        EXPECT_GE(sy, -2);
        EXPECT_LE(sy, 2);
        EXPECT_NE(data, nullptr);
        sectionCount++;
    });
    
    EXPECT_EQ(sectionCount, 5);
}

TEST_F(CrustRegionMmapTest, GetLODHeader) {
    World world(9, true);
    
    world.loadSection(0, 0, 0);
    Section* section = world.getSection(0, 0, 0);
    section->inflate();
    
    // 设置一些方块来影响 LOD
    for (int i = 0; i < 100; i++) {
        section->setBlock(i % 16, (i / 16) % 16, (i / 256) % 16, 1);
    }
    // LOD 会在 writer 中自动读取
    
    // 写入
    {
        CrustRegionMmapWriter::Options opts;
        CrustRegionMmapWriter writer(testFilePath, opts);
        writer.writeFromWorld(&world, 0, 0, 0, 0);
        writer.finish();
    }
    
    // 读取 LOD
    CrustRegionMmapReader reader(testFilePath);
    const LODHeader* lod = reader.getLODHeader(0, 0, 0);
    ASSERT_NE(lod, nullptr);
    
    // LOD 应该显示非空
    EXPECT_GT(lod->nonEmptyCount, 0);
}
