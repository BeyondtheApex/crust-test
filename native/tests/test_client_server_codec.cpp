/**
 * 客户端-服务端网络编解码测试
 * 
 * 模拟实际游戏中的网络通信流程：
 * 1. 服务端使用平坦生成器生成世界
 * 2. 服务端编码 Section 数据
 * 3. 客户端创建世界并解码 Section 数据
 * 4. 验证解码后的数据与原始数据一致
 * 
 * 特别关注：Section Y 坐标是否正确保持
 */

#include <gtest/gtest.h>
#include "crust_api.h"
#include "memory/GlobalStats.h"
#include <vector>
#include <cstring>

using namespace crust;

// 模拟的 BlockState ID
namespace SimBlockStates {
    constexpr uint16_t AIR = 0;
    constexpr uint16_t STONE = 1;
    constexpr uint16_t GRASS_BLOCK = 2;
    constexpr uint16_t DIRT = 3;
    constexpr uint16_t BEDROCK = 33;
}

class ClientServerCodecTest : public ::testing::Test {
protected:
    static constexpr int SERVER_WORLD_ID = 0;
    static constexpr int CLIENT_WORLD_ID = 3;  // 模拟客户端独立的世界ID
    
    void SetUp() override {
        crust_destroyAllWorlds();
        crust_resetStats();
        
        // 初始化 BlockStateRegistry
        crust_initBlockStateRegistry(300);
        crust_setBlockFlags(SimBlockStates::AIR, 0x01);  // IS_EMPTY
    }
    
    void TearDown() override {
        crust_destroyAllWorlds();
    }
    
    // 设置超平坦生成器
    bool setupFlatGenerator(int worldId) {
        uint16_t layerBlockIds[] = {
            SimBlockStates::BEDROCK,      // 1 层基岩
            SimBlockStates::DIRT,         // 2 层泥土
            SimBlockStates::GRASS_BLOCK   // 1 层草方块
        };
        int layerHeights[] = {1, 2, 1};  // 总共 4 层，Y=-64 到 Y=-61
        return crust_setFlatGenerator(worldId, layerBlockIds, layerHeights, 3, -64) != 0;
    }
};

/**
 * 测试超平坦世界的编解码
 */
TEST_F(ClientServerCodecTest, SuperflatEncodeDecode) {
    // ========================================================================
    // 步骤 1: 创建服务端世界并使用平坦生成器
    // ========================================================================
    void* serverWorld = crust_createWorld(SERVER_WORLD_ID, 0);
    ASSERT_NE(serverWorld, nullptr) << "Failed to create server world";
    
    ASSERT_TRUE(setupFlatGenerator(SERVER_WORLD_ID)) << "Failed to setup flat generator";
    
    const int chunkX = 0;
    const int chunkZ = 0;
    const int64_t seed = 12345;
    const int minSectionY = -4;  // Y = -64
    const int maxSectionY = 19;  // Y = 319
    
    // 生成区块
    int generatedBlocks = crust_generateChunk(SERVER_WORLD_ID, chunkX, chunkZ, seed, minSectionY, maxSectionY);
    ASSERT_GE(generatedBlocks, 0) << "Failed to generate chunk";
    
    printf("[Test] Generated chunk with %d non-air blocks\n", generatedBlocks);
    
    // ========================================================================
    // 步骤 2: 验证服务端生成的数据
    // ========================================================================
    printf("[Test] Verifying server data...\n");
    
    // Section Y = -4 包含 Y = -64 到 -49
    // 超平坦: Y=-64 (基岩), Y=-63,-62 (泥土), Y=-61 (草)
    {
        int handle = crust_getSectionHandle(SERVER_WORLD_ID, chunkX, -4, chunkZ);
        ASSERT_GE(handle, 0) << "Failed to get server handle for Y=-4";
        
        // localY = 0 对应 worldY = -64 (基岩)
        EXPECT_EQ(SimBlockStates::BEDROCK, crust_getBlockByHandle(handle, 0, 0, 0)) 
            << "Server Y=-4: expected bedrock at localY=0 (worldY=-64)";
        
        // localY = 1,2 对应 worldY = -63,-62 (泥土)
        EXPECT_EQ(SimBlockStates::DIRT, crust_getBlockByHandle(handle, 0, 1, 0)) 
            << "Server Y=-4: expected dirt at localY=1 (worldY=-63)";
        EXPECT_EQ(SimBlockStates::DIRT, crust_getBlockByHandle(handle, 0, 2, 0)) 
            << "Server Y=-4: expected dirt at localY=2 (worldY=-62)";
        
        // localY = 3 对应 worldY = -61 (草方块)
        EXPECT_EQ(SimBlockStates::GRASS_BLOCK, crust_getBlockByHandle(handle, 0, 3, 0)) 
            << "Server Y=-4: expected grass at localY=3 (worldY=-61)";
        
        // localY = 4+ 对应 worldY = -60+ (空气)
        EXPECT_EQ(SimBlockStates::AIR, crust_getBlockByHandle(handle, 0, 4, 0)) 
            << "Server Y=-4: expected air at localY=4 (worldY=-60)";
    }
    
    // Section Y = -3 到 19 应该全是空气
    {
        int handle = crust_getSectionHandle(SERVER_WORLD_ID, chunkX, 0, chunkZ);
        ASSERT_GE(handle, 0);
        EXPECT_EQ(SimBlockStates::AIR, crust_getBlockByHandle(handle, 0, 0, 0)) 
            << "Server Y=0: expected air";
    }
    
    // ========================================================================
    // 步骤 3: 服务端编码所有 Section
    // ========================================================================
    printf("[Test] Encoding sections on server...\n");
    
    const int sectionCount = maxSectionY - minSectionY + 1;  // 24 sections
    std::vector<std::vector<uint8_t>> encodedSections(sectionCount);
    std::vector<int> encodedSizes(sectionCount);
    std::vector<int> serverHandles(sectionCount);
    
    for (int i = 0; i < sectionCount; ++i) {
        int sy = minSectionY + i;
        int handle = crust_getSectionHandle(SERVER_WORLD_ID, chunkX, sy, chunkZ);
        ASSERT_GE(handle, 0) << "Failed to get server handle for Y=" << sy;
        serverHandles[i] = handle;
        
        encodedSections[i].resize(16384);
        int size = crust_encodeSectionDirect(
            encodedSections[i].data(),
            16384,
            static_cast<uint32_t>(handle));
        
        ASSERT_GT(size, 0) << "Failed to encode section Y=" << sy;
        encodedSizes[i] = size;
        
        printf("[Test] Encoded section Y=%d: %d bytes\n", sy, size);
    }
    
    // ========================================================================
    // 步骤 4: 创建客户端世界
    // ========================================================================
    printf("[Test] Creating client world...\n");
    
    void* clientWorld = crust_createWorld(CLIENT_WORLD_ID, 0);
    ASSERT_NE(clientWorld, nullptr) << "Failed to create client world";
    ASSERT_NE(serverWorld, clientWorld) << "Server and client should be different worlds";
    
    // ========================================================================
    // 步骤 5: 客户端预分配并解码 Section
    // ========================================================================
    printf("[Test] Decoding sections on client...\n");
    
    std::vector<int> clientHandles(sectionCount);
    
    for (int i = 0; i < sectionCount; ++i) {
        int sy = minSectionY + i;
        
        // 加载 Section（类似 Java 端 bind）
        crust_loadSection(CLIENT_WORLD_ID, chunkX, sy, chunkZ);
        int handle = crust_getSectionHandle(CLIENT_WORLD_ID, chunkX, sy, chunkZ);
        ASSERT_GE(handle, 0) << "Failed to get client handle for Y=" << sy;
        clientHandles[i] = handle;
        
        printf("[Test] Client section Y=%d: handle=%d (server handle=%d)\n", 
               sy, handle, serverHandles[i]);
        
        // 解码（完整数据，包括 nonEmptyBlockCount）
        int result = crust_decodeSectionDirect(
            encodedSections[i].data(),
            encodedSizes[i],
            static_cast<uint32_t>(handle));
        
        ASSERT_GT(result, 0) << "Failed to decode section Y=" << sy << ", result=" << result;
    }
    
    // ========================================================================
    // 步骤 6: 验证客户端数据与服务端一致
    // ========================================================================
    printf("[Test] Verifying client data matches server...\n");
    
    // 检查 Section Y = -4
    {
        int handle = clientHandles[0];  // Y = -4 = index 0
        EXPECT_EQ(SimBlockStates::BEDROCK, crust_getBlockByHandle(handle, 0, 0, 0)) 
            << "Client Y=-4: expected bedrock at localY=0";
        EXPECT_EQ(SimBlockStates::DIRT, crust_getBlockByHandle(handle, 0, 1, 0)) 
            << "Client Y=-4: expected dirt at localY=1";
        EXPECT_EQ(SimBlockStates::DIRT, crust_getBlockByHandle(handle, 0, 2, 0)) 
            << "Client Y=-4: expected dirt at localY=2";
        EXPECT_EQ(SimBlockStates::GRASS_BLOCK, crust_getBlockByHandle(handle, 0, 3, 0)) 
            << "Client Y=-4: expected grass at localY=3";
        EXPECT_EQ(SimBlockStates::AIR, crust_getBlockByHandle(handle, 0, 4, 0)) 
            << "Client Y=-4: expected air at localY=4";
    }
    
    // 检查 Section Y = 0 (应该全是空气)
    {
        int handle = clientHandles[4];  // Y = 0 = index 4
        EXPECT_EQ(SimBlockStates::AIR, crust_getBlockByHandle(handle, 0, 0, 0)) 
            << "Client Y=0: expected air at localY=0";
        EXPECT_EQ(SimBlockStates::AIR, crust_getBlockByHandle(handle, 15, 15, 15)) 
            << "Client Y=0: expected air at localY=15";
    }
    
    // ========================================================================
    // 步骤 7: 找出地表最高非空方块的 Y 坐标
    // ========================================================================
    printf("[Test] Finding highest non-air block...\n");
    
    int serverHighestY = -65;
    int clientHighestY = -65;
    
    // 从上往下搜索
    for (int i = sectionCount - 1; i >= 0; --i) {
        int sy = minSectionY + i;
        int serverHandle = serverHandles[i];
        int clientHandle = clientHandles[i];
        
        for (int localY = 15; localY >= 0; --localY) {
            int worldY = (sy * 16) + localY;
            
            // 检查 (0, 0) 位置
            uint16_t serverBlock = crust_getBlockByHandle(serverHandle, 0, localY, 0);
            uint16_t clientBlock = crust_getBlockByHandle(clientHandle, 0, localY, 0);
            
            if (serverBlock != SimBlockStates::AIR && serverHighestY < worldY) {
                serverHighestY = worldY;
            }
            if (clientBlock != SimBlockStates::AIR && clientHighestY < worldY) {
                clientHighestY = worldY;
            }
        }
    }
    
    printf("[Test] Server highest non-air Y: %d\n", serverHighestY);
    printf("[Test] Client highest non-air Y: %d\n", clientHighestY);
    
    // 超平坦地表应该在 Y = -61 (草方块)
    EXPECT_EQ(-61, serverHighestY) << "Server surface should be at Y=-61";
    EXPECT_EQ(-61, clientHighestY) << "Client surface should be at Y=-61";
    EXPECT_EQ(serverHighestY, clientHighestY) << "Server and client should have same surface height";
    
    printf("[Test] Test completed successfully!\n");
}

/**
 * 测试顺序解码不混淆
 * 
 * 验证当多个 Section 按顺序解码时，每个 Section 的数据不会混淆
 */
TEST_F(ClientServerCodecTest, SequentialDecodeOrder) {
    void* serverWorld = crust_createWorld(SERVER_WORLD_ID, 0);
    void* clientWorld = crust_createWorld(CLIENT_WORLD_ID, 0);
    ASSERT_NE(serverWorld, nullptr);
    ASSERT_NE(clientWorld, nullptr);
    
    const int chunkX = 5;
    const int chunkZ = 5;
    const int sectionCount = 24;
    
    // 为每个 Section 填充唯一标识数据
    // 在每个 Section 的 (0, 0, 0) 位置放置一个基于 sectionY 的唯一方块 ID
    std::vector<uint16_t> expectedBlocks(sectionCount);
    std::vector<int> serverHandles(sectionCount);
    
    for (int i = 0; i < sectionCount; ++i) {
        int sy = i - 4;  // -4 to 19
        expectedBlocks[i] = static_cast<uint16_t>(100 + i);  // 100 to 123
        
        crust_loadSection(SERVER_WORLD_ID, chunkX, sy, chunkZ);
        int handle = crust_getSectionHandle(SERVER_WORLD_ID, chunkX, sy, chunkZ);
        ASSERT_GE(handle, 0);
        serverHandles[i] = handle;
        
        crust_setBlockByHandle(handle, 0, 0, 0, expectedBlocks[i]);
        
        // 同时在 (15, 15, 15) 放置另一个标识
        crust_setBlockByHandle(handle, 15, 15, 15, static_cast<uint16_t>(200 + i));
    }
    
    // 编码
    std::vector<std::vector<uint8_t>> encoded(sectionCount);
    std::vector<int> sizes(sectionCount);
    for (int i = 0; i < sectionCount; ++i) {
        encoded[i].resize(16384);
        sizes[i] = crust_encodeSectionDirect(
            encoded[i].data(), 16384, static_cast<uint32_t>(serverHandles[i]));
        ASSERT_GT(sizes[i], 0) << "Failed to encode section i=" << i;
    }
    
    // 客户端预分配并解码
    std::vector<int> clientHandles(sectionCount);
    for (int i = 0; i < sectionCount; ++i) {
        int sy = i - 4;
        crust_loadSection(CLIENT_WORLD_ID, chunkX, sy, chunkZ);
        clientHandles[i] = crust_getSectionHandle(CLIENT_WORLD_ID, chunkX, sy, chunkZ);
        ASSERT_GE(clientHandles[i], 0);
        
        int result = crust_decodeSectionDirect(
            encoded[i].data(), sizes[i],
            static_cast<uint32_t>(clientHandles[i]));
        ASSERT_GT(result, 0) << "Failed to decode section i=" << i;
    }
    
    // 验证每个 Section 的数据
    printf("[Test] Verifying sequential decode order...\n");
    int errors = 0;
    
    for (int i = 0; i < sectionCount; ++i) {
        int sy = i - 4;
        
        uint16_t block1 = crust_getBlockByHandle(clientHandles[i], 0, 0, 0);
        uint16_t block2 = crust_getBlockByHandle(clientHandles[i], 15, 15, 15);
        
        if (block1 != expectedBlocks[i]) {
            printf("[ERROR] Section Y=%d (0,0,0): expected %d, got %d\n", 
                   sy, expectedBlocks[i], block1);
            errors++;
        }
        
        if (block2 != static_cast<uint16_t>(200 + i)) {
            printf("[ERROR] Section Y=%d (15,15,15): expected %d, got %d\n", 
                   sy, 200 + i, block2);
            errors++;
        }
    }
    
    EXPECT_EQ(0, errors) << "Found " << errors << " decode errors";
    printf("[Test] Sequential decode test completed with %d errors\n", errors);
}
