/**
 * 游戏完整流程模拟测试
 * 
 * 模拟 Minecraft 游戏的完整生命周期：
 * 1. Mod 加载 - 初始化原生库、BlockStateRegistry
 * 2. 服务端启动 - 创建主世界、下界、末地
 * 3. 世界生成 - 超平坦生成器生成区块
 * 4. 玩家行为 - 读写方块、放置/移除 BlockEntity
 * 5. 区块卸载 - Section 卸载和重新加载
 * 6. 世界卸载 - 完整清理
 * 
 * 这是对整个 C++ 核心的端到端集成测试
 */

#include <gtest/gtest.h>
#include <vector>
#include <cstring>
#include <thread>
#include <chrono>
#include "crust_api.h"
#include "memory/GlobalStats.h"

// ============================================================================
// 模拟的 BlockState ID（与 Minecraft 类似的约定）
// ============================================================================

namespace SimBlockStates {
    constexpr uint16_t AIR = 0;
    constexpr uint16_t STONE = 1;
    constexpr uint16_t GRASS_BLOCK = 2;
    constexpr uint16_t DIRT = 3;
    constexpr uint16_t COBBLESTONE = 4;
    constexpr uint16_t BEDROCK = 33;
    constexpr uint16_t WATER = 80;
    constexpr uint16_t LAVA = 90;
    constexpr uint16_t OAK_LOG = 100;
    constexpr uint16_t OAK_LEAVES = 110;
    constexpr uint16_t CHEST = 200;      // 有 BlockEntity
    constexpr uint16_t FURNACE = 201;    // 有 BlockEntity
    constexpr uint16_t SIGN = 202;       // 有 BlockEntity
    
    // BlockState flags
    constexpr uint8_t FLAG_NONE = 0x00;
    constexpr uint8_t FLAG_IS_EMPTY = 0x01;
    constexpr uint8_t FLAG_IS_RANDOMLY_TICKING = 0x02;
    constexpr uint8_t FLAG_HAS_FLUID = 0x04;
}

// ============================================================================
// 游戏流程模拟测试夹具
// ============================================================================

class GameFlowSimulationTest : public ::testing::Test {
protected:
    // 模拟的世界 ID
    static constexpr int OVERWORLD_ID = 0;
    static constexpr int NETHER_ID = 1;
    static constexpr int END_ID = 2;
    
    void SetUp() override {
        // 清理之前的状态
        crust_destroyAllWorlds();
        crust_resetStats();
    }
    
    void TearDown() override {
        crust_destroyAllWorlds();
    }
    
    // 模拟 BlockStateRegistry 初始化（类似 Java 侧）
    void simulateBlockStateRegistryInit() {
        // 假设有 300 种 BlockState
        crust_initBlockStateRegistry(300);
        
        // 设置关键 BlockState 的属性
        crust_setBlockFlags(SimBlockStates::AIR, SimBlockStates::FLAG_IS_EMPTY);
        crust_setBlockFlags(SimBlockStates::GRASS_BLOCK, SimBlockStates::FLAG_IS_RANDOMLY_TICKING);
        crust_setBlockFlags(SimBlockStates::OAK_LEAVES, SimBlockStates::FLAG_IS_RANDOMLY_TICKING);
        crust_setBlockFlags(SimBlockStates::WATER, SimBlockStates::FLAG_HAS_FLUID);
        crust_setBlockFlags(SimBlockStates::LAVA, SimBlockStates::FLAG_HAS_FLUID);
    }
    
    // 模拟超平坦世界配置
    bool simulateFlatGeneratorSetup(int worldId) {
        // 模拟超平坦层配置: bedrock(1) + dirt(2) + grass_block(1)
        uint16_t layerBlockIds[] = {
            SimBlockStates::BEDROCK,
            SimBlockStates::DIRT,
            SimBlockStates::GRASS_BLOCK
        };
        int layerHeights[] = {1, 2, 1};  // 总共 4 层高度
        
        return crust_setFlatGenerator(worldId, layerBlockIds, layerHeights, 3, -64) != 0;
    }
    
    // 生成模拟 NBT 数据
    static std::vector<uint8_t> generateChestNbt() {
        // 模拟箱子 NBT: {Items: [...], Lock: "", LootTable: ""}
        std::vector<uint8_t> nbt(256);
        nbt[0] = 0x0A;  // TAG_COMPOUND
        nbt[1] = 0x00;  // name length high
        nbt[2] = 0x00;  // name length low
        // 填充模拟物品数据
        for (size_t i = 3; i < nbt.size() - 1; ++i) {
            nbt[i] = static_cast<uint8_t>((i * 7) & 0xFF);
        }
        nbt[nbt.size() - 1] = 0x00;  // TAG_END
        return nbt;
    }
    
    static std::vector<uint8_t> generateFurnaceNbt() {
        // 模拟熔炉 NBT: {BurnTime: 100, CookTime: 50, Items: [...]}
        std::vector<uint8_t> nbt(512);
        nbt[0] = 0x0A;
        nbt[1] = 0x00;
        nbt[2] = 0x00;
        for (size_t i = 3; i < nbt.size() - 1; ++i) {
            nbt[i] = static_cast<uint8_t>((i * 13) & 0xFF);
        }
        nbt[nbt.size() - 1] = 0x00;
        return nbt;
    }
};

// ============================================================================
// 阶段 1: Mod 加载 - 原生库初始化
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase1_ModLoading) {
    // 1. 模拟 FMLCommonSetupEvent - 初始化 BlockStateRegistry
    simulateBlockStateRegistryInit();
    
    // 验证版本信息（模拟 CrustNative.getVersionString()）
    const char* version = crust_getVersionString();
    ASSERT_NE(version, nullptr);
    EXPECT_GT(strlen(version), 0);
    
    int versionInt = crust_getVersion();
    EXPECT_GE(versionInt, 1);
    
    // 初始状态：没有世界
    EXPECT_EQ(crust_getWorldCount(), 0);
}

// ============================================================================
// 阶段 2: 服务端启动 - 创建世界
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase2_ServerStartup) {
    simulateBlockStateRegistryInit();
    
    // 模拟 ServerLevelMixin - 注册世界
    // 主世界 (服务端)
    void* overworld = crust_createWorld(OVERWORLD_ID, 0);
    ASSERT_NE(overworld, nullptr);
    EXPECT_EQ(crust_getWorldCount(), 1);
    
    // 下界 (服务端)
    void* nether = crust_createWorld(NETHER_ID, 0);
    ASSERT_NE(nether, nullptr);
    EXPECT_EQ(crust_getWorldCount(), 2);
    
    // 末地 (服务端)
    void* end = crust_createWorld(END_ID, 0);
    ASSERT_NE(end, nullptr);
    EXPECT_EQ(crust_getWorldCount(), 3);
    
    // 验证可以获取世界
    EXPECT_EQ(crust_getWorld(OVERWORLD_ID), overworld);
    EXPECT_EQ(crust_getWorld(NETHER_ID), nether);
    EXPECT_EQ(crust_getWorld(END_ID), end);
    
    // 无效世界返回 nullptr
    EXPECT_EQ(crust_getWorld(999), nullptr);
}

// ============================================================================
// 阶段 3: 世界生成 - 超平坦生成器
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase3_WorldGeneration) {
    simulateBlockStateRegistryInit();
    crust_createWorld(OVERWORLD_ID, 0);
    
    // 设置超平坦生成器
    ASSERT_TRUE(simulateFlatGeneratorSetup(OVERWORLD_ID));
    
    // 模拟区块生成 - 生成 3x3 区块区域
    const int64_t seed = 12345;
    const int minSectionY = -4;  // Y=-64
    const int maxSectionY = 3;   // Y=63
    
    int totalBlocksGenerated = 0;
    for (int cx = -1; cx <= 1; ++cx) {
        for (int cz = -1; cz <= 1; ++cz) {
            int blocks = crust_generateChunk(OVERWORLD_ID, cx, cz, seed, minSectionY, maxSectionY);
            EXPECT_GE(blocks, 0) << "Failed to generate chunk (" << cx << ", " << cz << ")";
            totalBlocksGenerated += blocks;
        }
    }
    
    // 验证生成了方块
    EXPECT_GT(totalBlocksGenerated, 0);    
    // 验证地形正确 - 检查原点附近的方块
    // Y=-64 应该是基岩
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -64, 0), SimBlockStates::BEDROCK);
    
    // Y=-63, -62 应该是泥土
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -63, 0), SimBlockStates::DIRT);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -62, 0), SimBlockStates::DIRT);
    
    // Y=-61 应该是草方块
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -61, 0), SimBlockStates::GRASS_BLOCK);
    
    // Y=-60 及以上应该是空气
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -60, 0), SimBlockStates::AIR);
}

// ============================================================================
// 阶段 4: 玩家行为 - 方块交互
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase4_PlayerBlockInteraction) {
    simulateBlockStateRegistryInit();
    crust_createWorld(OVERWORLD_ID, 0);
    simulateFlatGeneratorSetup(OVERWORLD_ID);
    crust_generateChunk(OVERWORLD_ID, 0, 0, 12345, -4, 3);
    
    // 4.1 放置方块
    crust_setBlock(OVERWORLD_ID, 0, -60, 0, SimBlockStates::COBBLESTONE);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -60, 0), SimBlockStates::COBBLESTONE);
    
    // 4.2 破坏方块（替换为空气）
    crust_setBlock(OVERWORLD_ID, 0, -60, 0, SimBlockStates::AIR);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -60, 0), SimBlockStates::AIR);
    
    // 4.3 建造一个小房子（3x3x3）
    for (int x = 0; x < 3; ++x) {
        for (int z = 0; z < 3; ++z) {
            // 地板
            crust_setBlock(OVERWORLD_ID, x, -60, z, SimBlockStates::COBBLESTONE);
            // 墙壁
            if (x == 0 || x == 2 || z == 0 || z == 2) {
                crust_setBlock(OVERWORLD_ID, x, -59, z, SimBlockStates::COBBLESTONE);
                crust_setBlock(OVERWORLD_ID, x, -58, z, SimBlockStates::COBBLESTONE);
            }
            // 屋顶
            crust_setBlock(OVERWORLD_ID, x, -57, z, SimBlockStates::COBBLESTONE);
        }
    }
    
    // 验证房子
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -60, 0), SimBlockStates::COBBLESTONE);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 1, -59, 1), SimBlockStates::AIR);  // 内部空气
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 1, -57, 1), SimBlockStates::COBBLESTONE);  // 屋顶
}

// ============================================================================
// 阶段 5: BlockEntity 操作
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase5_BlockEntityOperations) {
    simulateBlockStateRegistryInit();
    crust_createWorld(OVERWORLD_ID, 0);
    crust_loadSection(OVERWORLD_ID, 0, -4, 0);  // 加载 Y=-64 的 Section
    
    // 5.1 放置箱子并设置 NBT
    crust_setBlock(OVERWORLD_ID, 5, -60, 5, SimBlockStates::CHEST);
    
    // 计算 Section 坐标
    int sx = 5 >> 4;   // 0
    int sy = -60 >> 4; // -4
    int sz = 5 >> 4;   // 0
    int localX = 5 & 15;
    int localY = (-60) & 15;  // 4
    int localZ = 5 & 15;
    
    auto chestNbt = generateChestNbt();
    int result = crust_setBlockEntityNbt(OVERWORLD_ID, sx, sy, sz, localX, localY, localZ,
                                          chestNbt.data(), static_cast<int>(chestNbt.size()));
    EXPECT_EQ(result, 1);
    
    // 5.2 放置熔炉
    crust_setBlock(OVERWORLD_ID, 6, -60, 5, SimBlockStates::FURNACE);
    auto furnaceNbt = generateFurnaceNbt();
    result = crust_setBlockEntityNbt(OVERWORLD_ID, sx, sy, sz, 6, localY, localZ,
                                      furnaceNbt.data(), static_cast<int>(furnaceNbt.size()));
    EXPECT_EQ(result, 1);
    
    // 5.3 验证 BlockEntity 数量
    EXPECT_EQ(crust_getBlockEntityCount(OVERWORLD_ID, sx, sy, sz), 2);
    
    // 5.4 读取箱子 NBT
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(OVERWORLD_ID, sx, sy, sz, localX, localY, localZ, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, static_cast<int>(chestNbt.size()));
    
    // 5.5 移除熔炉
    crust_setBlock(OVERWORLD_ID, 6, -60, 5, SimBlockStates::AIR);
    result = crust_removeBlockEntity(OVERWORLD_ID, sx, sy, sz, 6, localY, localZ);
    EXPECT_EQ(result, 1);
    EXPECT_EQ(crust_getBlockEntityCount(OVERWORLD_ID, sx, sy, sz), 1);
}

// ============================================================================
// 阶段 6: 区块卸载与重新加载
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase6_ChunkUnloadReload) {
    simulateBlockStateRegistryInit();
    crust_createWorld(OVERWORLD_ID, 0);
    
    // 6.1 加载区块并写入数据
    crust_loadSection(OVERWORLD_ID, 10, 0, 10);
    crust_setBlock(OVERWORLD_ID, 160, 0, 160, SimBlockStates::STONE);
    
    // 验证
    EXPECT_TRUE(crust_hasSection(OVERWORLD_ID, 10, 0, 10) != 0);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 160, 0, 160), SimBlockStates::STONE);
    
    // 添加 BlockEntity
    auto nbt = generateChestNbt();
    crust_setBlockEntityNbt(OVERWORLD_ID, 10, 0, 10, 0, 0, 0, nbt.data(), static_cast<int>(nbt.size()));
    EXPECT_EQ(crust_getBlockEntityCount(OVERWORLD_ID, 10, 0, 10), 1);
    
    // 6.2 使用 unloadChunk 卸载整个 Chunk（删除 Section 句柄和 BlockEntity）
    crust_unloadChunk(OVERWORLD_ID, 10, 10);
    
    // 验证区块已卸载（Section 句柄已删除）
    EXPECT_FALSE(crust_hasSection(OVERWORLD_ID, 10, 0, 10) != 0);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 160, 0, 160), SimBlockStates::AIR);  // 未加载返回空气
    EXPECT_EQ(crust_getBlockEntityCount(OVERWORLD_ID, 10, 0, 10), 0);
    
    // 6.3 重新加载区块（数据丢失，因为没有持久化）
    crust_loadSection(OVERWORLD_ID, 10, 0, 10);
    EXPECT_TRUE(crust_hasSection(OVERWORLD_ID, 10, 0, 10) != 0);
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 160, 0, 160), SimBlockStates::AIR);  // 新 Section 是空的
}

// ============================================================================
// 阶段 7: 多世界操作
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase7_MultiWorldOperations) {
    simulateBlockStateRegistryInit();
    
    // 创建三个世界
    crust_createWorld(OVERWORLD_ID, 0);
    crust_createWorld(NETHER_ID, 0);
    crust_createWorld(END_ID, 0);
    
    // 在每个世界设置不同的方块
    crust_setBlock(OVERWORLD_ID, 0, 0, 0, SimBlockStates::GRASS_BLOCK);
    crust_setBlock(NETHER_ID, 0, 0, 0, SimBlockStates::LAVA);
    crust_setBlock(END_ID, 0, 0, 0, SimBlockStates::STONE);
    
    // 验证数据隔离
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, 0, 0), SimBlockStates::GRASS_BLOCK);
    EXPECT_EQ(crust_getBlock(NETHER_ID, 0, 0, 0), SimBlockStates::LAVA);
    EXPECT_EQ(crust_getBlock(END_ID, 0, 0, 0), SimBlockStates::STONE);
    
    // 销毁下界
    crust_destroyWorld(NETHER_ID);
    EXPECT_EQ(crust_getWorldCount(), 2);
    EXPECT_EQ(crust_getWorld(NETHER_ID), nullptr);
    
    // 其他世界不受影响
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, 0, 0), SimBlockStates::GRASS_BLOCK);
    EXPECT_EQ(crust_getBlock(END_ID, 0, 0, 0), SimBlockStates::STONE);
}

// ============================================================================
// 阶段 8: 服务器关闭 - 完整清理
// ============================================================================

TEST_F(GameFlowSimulationTest, Phase8_ServerShutdown) {
    simulateBlockStateRegistryInit();
    
    // 创建多个世界和大量数据
    crust_createWorld(OVERWORLD_ID, 0);
    crust_createWorld(NETHER_ID, 0);
    
    // 生成一些区块
    simulateFlatGeneratorSetup(OVERWORLD_ID);
    for (int cx = 0; cx < 5; ++cx) {
        for (int cz = 0; cz < 5; ++cz) {
            crust_generateChunk(OVERWORLD_ID, cx, cz, 12345, -4, 3);
        }
    }
    
    // 添加一些 BlockEntity
    for (int i = 0; i < 10; ++i) {
        crust_loadSection(OVERWORLD_ID, i, 0, 0);
        auto nbt = generateChestNbt();
        crust_setBlockEntityNbt(OVERWORLD_ID, i, 0, 0, 0, 0, 0, nbt.data(), static_cast<int>(nbt.size()));
    }
    
    // 记录清理前的统计
    int worldCount = crust_getWorldCount();
    EXPECT_EQ(worldCount, 2);
    
    // 模拟服务器关闭 - 销毁所有世界
    crust_destroyAllWorlds();
    
    // 验证完全清理
    EXPECT_EQ(crust_getWorldCount(), 0);
    EXPECT_EQ(crust_getWorld(OVERWORLD_ID), nullptr);
    EXPECT_EQ(crust_getWorld(NETHER_ID), nullptr);
}

// ============================================================================
// 完整生命周期测试
// ============================================================================

TEST_F(GameFlowSimulationTest, FullGameLifecycle) {
    // 这是一个端到端测试，模拟完整的游戏会话
    
    // === 阶段 1: Mod 加载 ===
    simulateBlockStateRegistryInit();
    
    // === 阶段 2: 服务端启动 ===
    crust_createWorld(OVERWORLD_ID, 0);
    EXPECT_EQ(crust_getWorldCount(), 1);
    
    // === 阶段 3: 世界生成 ===
    simulateFlatGeneratorSetup(OVERWORLD_ID);
    int generated = crust_generateChunk(OVERWORLD_ID, 0, 0, 42, -4, 3);
    EXPECT_GT(generated, 0);
    
    // === 阶段 4: 玩家游玩 ===
    // 破坏草方块
    crust_setBlock(OVERWORLD_ID, 0, -61, 0, SimBlockStates::AIR);
    // 放置箱子
    crust_setBlock(OVERWORLD_ID, 0, -61, 0, SimBlockStates::CHEST);
    auto nbt = generateChestNbt();
    crust_setBlockEntityNbt(OVERWORLD_ID, 0, -4, 0, 0, 3, 0, nbt.data(), static_cast<int>(nbt.size()));
    
    // 验证
    EXPECT_EQ(crust_getBlock(OVERWORLD_ID, 0, -61, 0), SimBlockStates::CHEST);
    EXPECT_EQ(crust_getBlockEntityCount(OVERWORLD_ID, 0, -4, 0), 1);
    
    // === 阶段 5: 玩家离开区块 ===
    // 在真实游戏中会触发区块卸载，这里模拟
    
    // === 阶段 6: 服务器关闭 ===
    crust_destroyAllWorlds();
    EXPECT_EQ(crust_getWorldCount(), 0);
    
    // === 验证无内存泄漏 ===
    // ASan 会在测试结束后自动检测
}