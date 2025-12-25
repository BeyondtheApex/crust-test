/**
 * API 集成测试 - 模拟 Java FFM 调用
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include "world/ChunkColumn.h"

using namespace crust;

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
    
    // unloadSection 只释放 SectionData，Section 句柄仍然存在
    crust_unloadSection(0, 0, 0, 0);
    EXPECT_EQ(crust_hasSection(0, 0, 0, 0), 1);  // 句柄仍然存在
    
    // 使用 unloadChunk 来删除整个 chunk（包括所有 Section）
    crust_unloadChunk(0, 0, 0);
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

// ============================================================================
// 光照 API 测试
// ============================================================================

TEST_F(ApiTest, LightingApiBasic) {
    crust_createWorld(0, 0);
    
    // 初始化方块光照属性 (光源方块)
    crust_setBlockLightProperties(89, 15, 15);  // 萤石: emission=15, opacity=15
    crust_setBlockLightProperties(0, 0, 0);     // 空气: emission=0, opacity=0
    
    // 设置光源方块
    crust_setBlock(0, 0, 0, 0, 89);  // 在原点放置萤石
    
    // 检查光照变化并执行更新
    crust_checkBlockLight(0, 0, 0, 0, 0, 89);
    int updated = crust_runLightUpdates(0, 0);
    
    // 验证光照传播
    uint8_t lightAtSource = crust_getBlockLight(0, 0, 0, 0);
    EXPECT_EQ(lightAtSource, 15);
    
    uint8_t lightNearby = crust_getBlockLight(0, 1, 0, 0);
    EXPECT_EQ(lightNearby, 14);
}

TEST_F(ApiTest, LightingApiHasWork) {
    crust_createWorld(0, 0);
    
    // 初始状态无任务
    EXPECT_EQ(crust_hasLightWork(0), 0);
    
    // 设置属性并添加光照任务
    crust_setBlockLightProperties(89, 15, 15);
    crust_setBlock(0, 5, 5, 5, 89);
    crust_checkBlockLight(0, 5, 5, 5, 0, 89);
    
    // 应该有待处理任务
    EXPECT_EQ(crust_hasLightWork(0), 1);
    
    // 执行更新后无任务
    crust_runLightUpdates(0, 0);
    EXPECT_EQ(crust_hasLightWork(0), 0);
}

TEST_F(ApiTest, LightingApiUpdateSectionStatus) {
    crust_createWorld(0, 0);
    
    // 确保 section 存在
    crust_setBlock(0, 0, 0, 0, 1);
    
    // 更新 section 状态 - 验证不崩溃
    crust_updateSectionStatus(0, 0, 0, 0, 1);  // isEmpty = true
    crust_updateSectionStatus(0, 0, 0, 0, 0);  // isEmpty = false
    
    SUCCEED();
}

TEST_F(ApiTest, LightingApiCheckChunkEdges) {
    crust_createWorld(0, 0);
    
    // 创建两个相邻区块
    crust_setBlock(0, 0, 0, 0, 0);   // 区块 (0,0)
    crust_setBlock(0, 16, 0, 0, 0);  // 区块 (1,0)
    
    // 检查区块边界 - 验证不崩溃
    crust_checkChunkEdges(0, 0, 0);
    crust_checkChunkEdges(0, 1, 0);
    
    SUCCEED();
}

TEST_F(ApiTest, LightingApiInitializeSkyLight) {
    crust_createWorld(0, 0);
    
    // 创建区块
    crust_setBlock(0, 0, 64, 0, 0);
    
    // 初始化天空光 - 验证不崩溃
    crust_initializeSkyLight(0, 0, 0);
    
    SUCCEED();
}

TEST_F(ApiTest, LightingApiZeroCopyAccess) {
    crust_createWorld(0, 0);
    
    // 设置光源并更新
    crust_setBlockLightProperties(89, 15, 15);
    crust_setBlock(0, 0, 0, 0, 89);
    crust_checkBlockLight(0, 0, 0, 0, 0, 89);
    crust_runLightUpdates(0, 0);
    
    // 获取 SectionData 指针
    void* sectionDataPtr = crust_getSectionDataPtr(0, 0, 0, 0);
    EXPECT_NE(sectionDataPtr, nullptr);
    
    // 获取方块光照指针
    void* blockLightPtr = crust_getSectionBlockLightPtr(0, 0, 0, 0);
    EXPECT_NE(blockLightPtr, nullptr);
    
    // 获取天空光照指针
    void* skyLightPtr = crust_getSectionSkyLightPtr(0, 0, 0, 0);
    EXPECT_NE(skyLightPtr, nullptr);
    
    // 验证非 Uniform
    int isUniform = crust_isSectionUniform(0, 0, 0, 0);
    EXPECT_EQ(isUniform, 0);  // 有 SectionData，非 Uniform
}

TEST_F(ApiTest, LightingApiUniformSection) {
    crust_createWorld(0, 0);
    
    // 不存在的 Section
    int isUniform = crust_isSectionUniform(0, 99, 99, 99);
    EXPECT_EQ(isUniform, -1);  // 不存在
    
    // 创建空 Section
    crust_loadSection(0, 10, 10, 10);
    
    // 空 Section 应该是 Uniform
    isUniform = crust_isSectionUniform(0, 10, 10, 10);
    EXPECT_EQ(isUniform, 1);  // Uniform
    
    // 获取 Uniform 光照
    uint8_t blockLight = 255, skyLight = 255;
    int result = crust_getUniformLight(0, 10, 10, 10, &blockLight, &skyLight);
    EXPECT_EQ(result, 1);
    // 空 section 默认光照
    EXPECT_LE(blockLight, 15);
    EXPECT_LE(skyLight, 15);
}
// ============================================================================
// 生成器 + 高度图 API 完整流程测试
// ============================================================================

TEST_F(ApiTest, GeneratorHeightmapFullFlow) {
    // 这个测试模拟 Java 端的完整调用流程
    
    // 1. 创建世界
    void* world = crust_createWorld(0, 0);
    ASSERT_NE(world, nullptr);
    
    // 2. 设置超平坦生成器
    // 模拟 Minecraft 默认超平坦：基岩(7) + 泥土(3) x 2 + 草方块(9) = 4层
    uint16_t blockIds[] = {7, 3, 9};  // 基岩, 泥土, 草方块
    int heights[] = {1, 2, 1};        // 1 + 2 + 1 = 4 层
    int baseY = -64;
    
    int setResult = crust_setFlatGenerator(0, blockIds, heights, 3, baseY);
    ASSERT_EQ(setResult, 1) << "Failed to set flat generator";
    
    // 3. 生成区块 (模拟 fillFromNoise)
    int minSection = -4, maxSection = 19;
    int blocksGenerated = crust_generateChunk(0, 0, 0, 12345, minSection, maxSection);
    EXPECT_GT(blocksGenerated, 0) << "generateChunk returned " << blocksGenerated;
    
    // 4. 验证高度图
    // 预期高度 = baseY + totalHeight = -64 + 4 = -60
    int expectedHeight = -60;
    
    // 测试多个位置
    for (int localX = 0; localX < 16; localX += 4) {
        for (int localZ = 0; localZ < 16; localZ += 4) {
            int worldX = localX;  // chunk(0,0) 所以 worldX = localX
            int worldZ = localZ;
            
            int height = crust_getHeight(0, worldX, worldZ, 0);  // WORLD_SURFACE
            EXPECT_EQ(height, expectedHeight)
                << "Height at world (" << worldX << ", " << worldZ << "): "
                << "expected " << expectedHeight << ", got " << height;
        }
    }
    
    // 5. 生成另一个区块并验证
    blocksGenerated = crust_generateChunk(0, 1, -1, 12345, minSection, maxSection);
    EXPECT_GT(blocksGenerated, 0);
    
    // 验证第二个区块的高度图
    int worldX = 16 + 8;   // chunk(1, -1), localX=8
    int worldZ = -16 + 8;  // chunk(1, -1), localZ=8
    int height = crust_getHeight(0, worldX, worldZ, 0);
    EXPECT_EQ(height, expectedHeight)
        << "Chunk (1,-1) height at world (" << worldX << ", " << worldZ << "): "
        << "expected " << expectedHeight << ", got " << height;
    
    // 6. 验证未生成的区块
    int ungenHeight = crust_getHeight(0, 1000, 1000, 0);
    EXPECT_EQ(ungenHeight, ChunkColumn::MIN_WORLD_Y)
        << "Ungenerated chunk should return MIN_WORLD_Y";
}

TEST_F(ApiTest, GeneratorHeightmapMultiWorld) {
    // 测试多世界场景
    
    // 创建两个世界
    void* world0 = crust_createWorld(0, 0);
    void* world1 = crust_createWorld(1, 0);
    ASSERT_NE(world0, nullptr);
    ASSERT_NE(world1, nullptr);
    
    // 世界0: 高度 4 (baseY=-64, total=4, topY=-60)
    uint16_t blockIds0[] = {1, 2, 3};
    int heights0[] = {1, 2, 1};
    crust_setFlatGenerator(0, blockIds0, heights0, 3, -64);
    
    // 世界1: 高度 10 (baseY=0, total=10, topY=10)
    uint16_t blockIds1[] = {10};
    int heights1[] = {10};
    crust_setFlatGenerator(1, blockIds1, heights1, 1, 0);
    
    // 生成两个世界的区块
    crust_generateChunk(0, 0, 0, 111, -4, 19);
    crust_generateChunk(1, 0, 0, 222, 0, 15);
    
    // 验证世界0的高度
    int height0 = crust_getHeight(0, 8, 8, 0);
    EXPECT_EQ(height0, -60) << "World 0 height should be -60";
    
    // 验证世界1的高度
    int height1 = crust_getHeight(1, 8, 8, 0);
    EXPECT_EQ(height1, 10) << "World 1 height should be 10";
}