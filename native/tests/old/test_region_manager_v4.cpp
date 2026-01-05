/**
 * test_region_manager_v4.cpp - V4 区域管理器测试
 * 
 * 测试 LMDB 存储功能
 */

#include <gtest/gtest.h>
#include <filesystem>
#include <cstring>

#include "io/CrustRegionManagerV4.h"
#include "io/CrustLMDB.h"
#include "io/CrustRegionV4.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "crust_api.h"  // C API 测试

using namespace crust;
using namespace crust::io;

class RegionManagerV4Test : public ::testing::Test {
protected:
    void SetUp() override {
        // 清理测试目录
        testDir_ = "test_output/v4_test";
        std::filesystem::remove_all(testDir_);
    }
    
    void TearDown() override {
        // 清理测试目录
        std::filesystem::remove_all(testDir_);
    }
    
    std::string testDir_;
};

// ============================================================================
// LMDB 基础测试
// ============================================================================

TEST_F(RegionManagerV4Test, LMDBBasicOpenClose) {
    CrustDatabase db;
    LMDBOptions opts;
    
    EXPECT_TRUE(db.open(testDir_ + "/test.lmdb", opts));
    EXPECT_TRUE(db.isOpen());
    
    db.close();
    EXPECT_FALSE(db.isOpen());
}

TEST_F(RegionManagerV4Test, LMDBPutGet) {
    CrustDatabase db;
    LMDBOptions opts;
    ASSERT_TRUE(db.open(testDir_ + "/test.lmdb", opts));
    
    // 写入数据
    const uint8_t data[] = { 0x01, 0x02, 0x03, 0x04, 0x05 };
    int cx = 5, cz = 10;
    
    EXPECT_TRUE(db.put(cx, cz, data, sizeof(data)));
    
    // 读取数据
    const uint8_t* outData = nullptr;
    size_t outSize = 0;
    EXPECT_TRUE(db.getPtr(cx, cz, &outData, &outSize));
    
    EXPECT_EQ(outSize, sizeof(data));
    EXPECT_EQ(memcmp(outData, data, sizeof(data)), 0);
    
    db.close();
}

TEST_F(RegionManagerV4Test, LMDBExists) {
    CrustDatabase db;
    LMDBOptions opts;
    ASSERT_TRUE(db.open(testDir_ + "/test.lmdb", opts));
    
    // 不存在
    EXPECT_FALSE(db.exists(1, 1));
    
    // 写入
    const uint8_t data[] = { 0xAB };
    EXPECT_TRUE(db.put(1, 1, data, 1));
    
    // 存在
    EXPECT_TRUE(db.exists(1, 1));
    
    db.close();
}

TEST_F(RegionManagerV4Test, LMDBDelete) {
    CrustDatabase db;
    LMDBOptions opts;
    ASSERT_TRUE(db.open(testDir_ + "/test.lmdb", opts));
    
    const uint8_t data[] = { 0xFF };
    EXPECT_TRUE(db.put(2, 3, data, 1));
    EXPECT_TRUE(db.exists(2, 3));
    
    EXPECT_TRUE(db.del(2, 3));
    EXPECT_FALSE(db.exists(2, 3));
    
    db.close();
}

// ============================================================================
// RegionManagerV4 测试
// ============================================================================

TEST_F(RegionManagerV4Test, CreateManager) {
    RegionManagerV4::Options opts;
    opts.basePath = testDir_;
    opts.minSectionY = -4;
    opts.maxSectionY = 19;
    
    RegionManagerV4 manager(opts);
    
    // 检查目录已创建
    EXPECT_TRUE(std::filesystem::exists(testDir_));
}

TEST_F(RegionManagerV4Test, SaveChunkWithWorld) {
    // 创建一个 World
    World world(0, false);
    
    // 使用 World API 设置方块
    world.setBlock(0, 64, 0, 1);  // 方块 ID 1
    world.setBlock(8, 64, 8, 2);  // 方块 ID 2
    world.setBlock(15, 70, 15, 3); // 方块 ID 3
    
    // 验证 chunk 已创建
    ChunkColumn* chunk = world.getColumn(0, 0);
    ASSERT_NE(chunk, nullptr);
    
    // 创建 RegionManager
    RegionManagerV4::Options opts;
    opts.basePath = testDir_;
    opts.minSectionY = -4;
    opts.maxSectionY = 19;
    
    RegionManagerV4 manager(opts);
    
    // 保存 chunk
    bool saved = manager.saveChunkFromWorld(&world, 0, 0);
    EXPECT_TRUE(saved) << "saveChunkFromWorld should succeed";
    
    // 检查文件存在
    std::string regionPath = testDir_ + "/r.0.0.crustdb";
    EXPECT_TRUE(std::filesystem::exists(regionPath)) 
        << "Region database should exist at " << regionPath;
}

TEST_F(RegionManagerV4Test, SaveAndLoadChunk) {
    // 创建 World
    World world1(0, false);
    
    // 设置方块 (chunk 5, 7)
    world1.setBlock(5 * 16 + 1, 65, 7 * 16 + 2, 100);
    world1.setBlock(5 * 16 + 3, 66, 7 * 16 + 4, 200);
    
    // 验证 chunk 已创建
    ChunkColumn* chunk1 = world1.getColumn(5, 7);
    ASSERT_NE(chunk1, nullptr);
    
    // 保存
    RegionManagerV4::Options opts;
    opts.basePath = testDir_;
    opts.minSectionY = -4;
    opts.maxSectionY = 19;
    
    {
        RegionManagerV4 manager(opts);
        EXPECT_TRUE(manager.saveChunkFromWorld(&world1, 5, 7));
        manager.flush();
    }
    
    // 创建新 World 并加载
    World world2(1, false);
    {
        RegionManagerV4 manager(opts);
        EXPECT_TRUE(manager.loadChunk(&world2, 5, 7));
    }
    
    // 验证方块
    uint16_t block1 = world2.getBlock(5 * 16 + 1, 65, 7 * 16 + 2);
    uint16_t block2 = world2.getBlock(5 * 16 + 3, 66, 7 * 16 + 4);
    
    EXPECT_EQ(block1, 100);
    EXPECT_EQ(block2, 200);
}

// ============================================================================
// C API 测试
// ============================================================================

TEST_F(RegionManagerV4Test, CApiCreateDestroyManager) {
    // 创建 RegionManager (通过 C API)
    int managerId = crust_createRegionManager(testDir_.c_str(), -4, 19);
    EXPECT_GE(managerId, 0) << "crust_createRegionManager should return valid id";
    
    // 销毁
    crust_destroyRegionManager(managerId);
}

TEST_F(RegionManagerV4Test, CApiSaveChunk) {
    // 创建 World (通过 C API)
    void* worldPtr = crust_createWorld(0, false);
    ASSERT_NE(worldPtr, nullptr) << "crust_createWorld should succeed";
    
    // 设置方块
    crust_setBlock(0, 0, 64, 0, 1);
    crust_setBlock(0, 8, 64, 8, 2);
    
    // 创建 RegionManager
    int managerId = crust_createRegionManager(testDir_.c_str(), -4, 19);
    ASSERT_GE(managerId, 0);
    
    // 保存 chunk
    bool saved = crust_saveChunk(managerId, 0, 0, 0);
    EXPECT_TRUE(saved) << "crust_saveChunk should succeed";
    
    // 清理
    crust_destroyRegionManager(managerId);
    crust_destroyWorld(0);
}

TEST_F(RegionManagerV4Test, CApiSaveAndLoadChunk) {
    // 创建 World (通过 C API)
    void* worldPtr = crust_createWorld(0, false);
    ASSERT_NE(worldPtr, nullptr);
    
    // 在 chunk (3, 5) 中设置方块
    int cx = 3, cz = 5;
    crust_setBlock(0, cx * 16 + 1, 65, cz * 16 + 2, 111);
    crust_setBlock(0, cx * 16 + 3, 66, cz * 16 + 4, 222);
    
    // 验证 section 已创建
    void* section = crust_getSectionData(0, cx, 4, cz);  // y=65 -> section y = 4
    ASSERT_NE(section, nullptr) << "Section should exist after setBlock";
    
    // 创建 RegionManager
    int managerId = crust_createRegionManager(testDir_.c_str(), -4, 19);
    ASSERT_GE(managerId, 0);
    
    // 保存 chunk
    bool saved = crust_saveChunk(managerId, 0, cx, cz);
    EXPECT_TRUE(saved) << "crust_saveChunk should succeed";
    
    // flush
    crust_flushRegionManager(managerId);
    
    // 销毁 World
    crust_destroyWorld(0);
    crust_destroyRegionManager(managerId);
    
    // 创建新 World 并加载
    worldPtr = crust_createWorld(1, false);
    ASSERT_NE(worldPtr, nullptr);
    
    managerId = crust_createRegionManager(testDir_.c_str(), -4, 19);
    ASSERT_GE(managerId, 0);
    
    // 加载 chunk
    bool loaded = crust_loadChunk(managerId, 1, cx, cz);
    EXPECT_TRUE(loaded) << "crust_loadChunk should succeed";
    
    // 验证方块
    uint16_t block1 = crust_getBlock(1, cx * 16 + 1, 65, cz * 16 + 2);
    uint16_t block2 = crust_getBlock(1, cx * 16 + 3, 66, cz * 16 + 4);
    
    EXPECT_EQ(block1, 111) << "Block 1 should be preserved";
    EXPECT_EQ(block2, 222) << "Block 2 should be preserved";
    
    // 清理
    crust_destroyRegionManager(managerId);
    crust_destroyWorld(1);
}