/**
 * API 集成测试 - 模拟 Java FFM 调用
 */

#include <gtest/gtest.h>
#include "crust_api.h"

class ApiTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 清理所有世界
        crust_destroyAllWorlds();
    }
    
    void TearDown() override {
        crust_destroyAllWorlds();
    }
};

// 版本信息测试
TEST(ApiVersionTest, GetVersion) {
    int version = crust_getVersion();
    EXPECT_GE(version, 1);
    
    const char* versionStr = crust_getVersionString();
    EXPECT_NE(versionStr, nullptr);
    EXPECT_GT(strlen(versionStr), 0);
}

// 世界管理 API 测试
TEST_F(ApiTest, WorldManagement) {
    // 创建世界
    void* world = crust_createWorld(0, 0);  // 服务端
    EXPECT_NE(world, nullptr);
    EXPECT_EQ(crust_getWorldCount(), 1);
    
    // 获取世界
    void* world2 = crust_getWorld(0);
    EXPECT_EQ(world, world2);
    
    // 创建客户端世界
    void* clientWorld = crust_createWorld(1, 1);
    EXPECT_NE(clientWorld, nullptr);
    EXPECT_EQ(crust_getWorldCount(), 2);
    
    // 销毁世界
    crust_destroyWorld(0);
    EXPECT_EQ(crust_getWorldCount(), 1);
    EXPECT_EQ(crust_getWorld(0), nullptr);
}

// 方块操作 API 测试
TEST_F(ApiTest, BlockOperations) {
    crust_createWorld(0, 0);
    
    // 单点设置/获取
    crust_setBlock(0, 100, 64, 200, 42);
    uint16_t block = crust_getBlock(0, 100, 64, 200);
    EXPECT_EQ(block, 42);
    
    // 不存在的世界
    uint16_t invalid = crust_getBlock(999, 0, 0, 0);
    EXPECT_EQ(invalid, 0);  // 返回空气
}

// Section 管理 API 测试
TEST_F(ApiTest, SectionManagement) {
    crust_createWorld(0, 0);
    
    // 初始状态
    EXPECT_EQ(crust_hasSection(0, 0, 0, 0), 0);
    EXPECT_EQ(crust_getSectionCount(0), 0);
    
    // 加载 Section
    crust_loadSection(0, 0, 0, 0);
    EXPECT_EQ(crust_hasSection(0, 0, 0, 0), 1);
    EXPECT_EQ(crust_getSectionCount(0), 1);
    
    // 获取 Section 指针
    void* ptr = crust_getSectionPtr(0, 0, 0, 0);
    EXPECT_NE(ptr, nullptr);
    
    // 卸载 Section
    crust_unloadSection(0, 0, 0, 0);
    EXPECT_EQ(crust_hasSection(0, 0, 0, 0), 0);
}

// 同步 API 测试
TEST_F(ApiTest, SyncOperations) {
    crust_createWorld(0, 0);  // 服务端
    
    // 设置方块会标记脏
    crust_setBlock(0, 0, 0, 0, 1);
    
    // 获取脏 Section
    int64_t dirtyPos[10];
    int count = crust_getDirtySections(0, dirtyPos, 10);
    EXPECT_EQ(count, 1);
    
    // 再次获取应该为空
    count = crust_getDirtySections(0, dirtyPos, 10);
    EXPECT_EQ(count, 0);
    
    // 手动标记脏
    crust_markSectionDirty(0, 1, 1, 1);
    count = crust_getDirtySections(0, dirtyPos, 10);
    EXPECT_EQ(count, 1);
}

// 客户端世界无脏追踪
TEST_F(ApiTest, ClientNoDirtyTracking) {
    crust_createWorld(0, 1);  // 客户端
    
    crust_setBlock(0, 0, 0, 0, 1);
    
    int64_t dirtyPos[10];
    int count = crust_getDirtySections(0, dirtyPos, 10);
    EXPECT_EQ(count, 0);  // 客户端没有脏追踪
}

// 内存统计 API 测试
TEST_F(ApiTest, MemoryStats) {
    crust_createWorld(0, 0);
    
    // 初始内存使用
    int64_t memBefore = crust_getMemoryUsage(0);
    
    // 加载多个 Section
    for (int i = 0; i < 10; ++i) {
        crust_loadSection(0, i, 0, 0);
    }
    
    int64_t memAfter = crust_getMemoryUsage(0);
    EXPECT_GT(memAfter, memBefore);
    
    // 全局统计
    int64_t totalAlloc = crust_getTotalSectionsAllocated();
    EXPECT_GT(totalAlloc, 0);  // 应该有已分配的Section
}

// 高度图 API 测试
TEST_F(ApiTest, HeightmapQuery) {
    crust_createWorld(0, 0);
    
    // 设置一些方块
    crust_setBlock(0, 100, 64, 200, 1);
    crust_setBlock(0, 100, 100, 200, 2);
    
    // 查询高度
    int height = crust_getHeight(0, 100, 200, 0);
    EXPECT_GE(height, 64);
}

// 批量操作 API 测试
TEST_F(ApiTest, BulkOperations) {
    crust_createWorld(0, 0);
    
    const int COUNT = 100;
    int64_t positions[COUNT];
    uint16_t blocks[COUNT];
    uint16_t results[COUNT];
    
    // 准备数据
    for (int i = 0; i < COUNT; ++i) {
        int x = i;
        int y = 64;
        int z = 0;
        // 打包坐标
        uint64_t ux = static_cast<uint64_t>(x + (1 << 20));
        uint64_t uy = static_cast<uint64_t>(y + (1 << 21));
        uint64_t uz = static_cast<uint64_t>(z + (1 << 20));
        positions[i] = static_cast<int64_t>((ux << 43) | (uy << 21) | uz);
        blocks[i] = static_cast<uint16_t>(i + 1);
    }
    
    // 批量设置
    crust_setBlocksBulk(0, positions, blocks, COUNT);
    
    // 批量获取
    crust_getBlocksBulk(0, positions, COUNT, results);
    
    // 验证
    for (int i = 0; i < COUNT; ++i) {
        EXPECT_EQ(results[i], blocks[i]);
    }
}

// ============================================================================
// Section Handle API 测试 - 安全指针替代
// ============================================================================

TEST_F(ApiTest, HandleBasic) {
    crust_createWorld(0, 0);
    
    // 获取句柄
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    EXPECT_GE(handle, 0);
    
    // 检查有效性
    EXPECT_EQ(crust_isHandleValid(handle), 1);
    
    // 无效句柄
    EXPECT_EQ(crust_isHandleValid(-1), 0);
    EXPECT_EQ(crust_isHandleValid(99999), 0);
}

TEST_F(ApiTest, HandleBlockOperations) {
    crust_createWorld(0, 0);
    
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle, 0);
    
    // 通过句柄设置方块
    crust_setBlockByHandle(handle, 5, 5, 5, 42);
    
    // 通过句柄读取方块
    uint16_t block = crust_getBlockByHandle(handle, 5, 5, 5);
    EXPECT_EQ(block, 42);
    
    // 验证与普通 API 一致
    uint16_t normalBlock = crust_getBlock(0, 5, 5, 5);
    EXPECT_EQ(normalBlock, 42);
}

TEST_F(ApiTest, HandleRelease) {
    crust_createWorld(0, 0);
    
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle, 0);
    EXPECT_EQ(crust_isHandleValid(handle), 1);
    
    // 释放句柄
    crust_releaseHandle(handle);
    
    // 句柄应该失效
    EXPECT_EQ(crust_isHandleValid(handle), 0);
    
    // 通过已释放句柄操作应该安全返回
    uint16_t block = crust_getBlockByHandle(handle, 0, 0, 0);
    EXPECT_EQ(block, 0);  // 返回空气
}

TEST_F(ApiTest, HandleGeneration) {
    crust_createWorld(0, 0);
    
    // 获取第一个句柄
    int handle1 = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle1, 0);
    
    // 释放
    crust_releaseHandle(handle1);
    
    // 重新获取（可能复用槽位，但 generation 不同）
    int handle2 = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle2, 0);
    
    // 即使槽位相同，旧句柄也应该失效
    EXPECT_EQ(crust_isHandleValid(handle1), 0);
    EXPECT_EQ(crust_isHandleValid(handle2), 1);
}

// ============================================================================
// Section 数据打包测试
// ============================================================================

TEST_F(ApiTest, PackSectionEmpty) {
    crust_createWorld(0, 0);
    
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle, 0);
    
    // 打包空 Section
    CrustPackedSection packed = {};
    int result = crust_packSection(handle, &packed);
    EXPECT_EQ(result, 1);
    
    // 空 Section 应该只有一种方块（空气）
    EXPECT_EQ(packed.paletteSize, 1);
    EXPECT_EQ(packed.bitsPerEntry, 0);
    EXPECT_EQ(packed.packedData, nullptr);  // 单一方块不需要数据
    
    crust_freePackedSection(&packed);
}

TEST_F(ApiTest, PackSectionMixed) {
    crust_createWorld(0, 0);
    
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle, 0);
    
    // 设置一些方块
    crust_setBlockByHandle(handle, 0, 0, 0, 1);  // 石头
    crust_setBlockByHandle(handle, 1, 0, 0, 2);  // 草方块
    crust_setBlockByHandle(handle, 2, 0, 0, 3);  // 泥土
    crust_setBlockByHandle(handle, 3, 0, 0, 1);  // 石头（重复）
    
    CrustPackedSection packed = {};
    int result = crust_packSection(handle, &packed);
    EXPECT_EQ(result, 1);
    
    // 应该有 4 种方块（空气 + 3 种）
    EXPECT_EQ(packed.paletteSize, 4);
    EXPECT_GE(packed.bitsPerEntry, 2);  // 4 种方块需要至少 2 位
    EXPECT_NE(packed.packedData, nullptr);
    
    crust_freePackedSection(&packed);
}

TEST_F(ApiTest, GetRawSectionData) {
    crust_createWorld(0, 0);
    
    int handle = crust_getSectionHandle(0, 0, 0, 0);
    ASSERT_GE(handle, 0);
    
    // 设置一些方块
    crust_setBlockByHandle(handle, 0, 0, 0, 100);
    crust_setBlockByHandle(handle, 15, 15, 15, 200);
    
    // 获取原始数据
    uint16_t rawData[4096];
    int result = crust_getRawSectionData(handle, rawData);
    EXPECT_EQ(result, 1);
    
    // 验证数据
    // 索引 0 = (0, 0, 0)
    EXPECT_EQ(rawData[0], 100);
    // 索引 4095 = (15, 15, 15) -> (15 << 8) | (15 << 4) | 15 = 4095
    EXPECT_EQ(rawData[4095], 200);
}

