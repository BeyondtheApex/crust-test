/**
 * @file test_lighting_multi_removal.cpp
 * @brief 多光源移除场景测试 - 模拟光照密集区域的光源移除问题
 * 
 * 测试范围：
 * - 单个火把放置和移除
 * - 多个火把同时移除
 * - 光照密集处移除光源
 * - 随机移除多光源后的一致性验证
 */

#include <gtest/gtest.h>
#include <unordered_map>
#include <vector>
#include <cstdlib>
#include <ctime>

#include "world/World.h"
#include "lighting/LightEngine.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "BlockStateRegistry.h"

using namespace crust;

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 初始化测试用方块的光照属性
 */
void initMultiRemovalTestBlockProperties() {
    auto& registry = BlockStateRegistry::instance();
    
    // 空气 (blockId=0): 发光=0, 不透明度=0 (默认已设置)
    
    // 火把 (blockId=50): 发光=14, 不透明度=0 (透明)
    registry.setLightProperties(50, 14, 0);
    
    // 萤石 (blockId=89): 发光=15, 不透明度=15 (完全不透明)
    registry.setLightProperties(89, 15, 15);
    
    // 石头 (blockId=1): 发光=0, 不透明度=15 (完全不透明)
    registry.setLightProperties(1, 0, 15);
}

// 全局初始化器 - 在任何测试运行前初始化方块属性
struct MultiRemovalBlockPropertiesInitializer {
    MultiRemovalBlockPropertiesInitializer() {
        initMultiRemovalTestBlockProperties();
    }
};
static MultiRemovalBlockPropertiesInitializer g_multiRemovalBlockPropertiesInitializer;

/**
 * @brief 预膨胀测试区域的所有 Section
 * 
 * 确保光照传播不会因为 UNIFORM Section 而中断
 * 范围应该覆盖火把传播的最大距离(14步) + 额外缓冲
 */
void preInflateSections(World* world, int minSx, int maxSx, int minSy, int maxSy, int minSz, int maxSz) {
    int count = 0;
    for (int sx = minSx; sx <= maxSx; ++sx) {
        for (int sy = minSy; sy <= maxSy; ++sy) {
            for (int sz = minSz; sz <= maxSz; ++sz) {
                Section* section = world->getOrCreateSection(sx, sy, sz);
                if (section && !section->getSectionData()) {
                    section->inflate();
                    count++;
                }
            }
        }
    }
    // printf("[预膨胀] 膨胀了 %d 个 Section\n", count);
}

/**
 * @brief 获取 Section 中的方块光照等级
 */
uint8_t getBlockLightLevel(World* world, int x, int y, int z) {
    int sx, sy, sz, lx, ly, lz;
    World::worldToSection(x, y, z, sx, sy, sz);
    lx = x & 15;
    ly = y & 15;
    lz = z & 15;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) {
        return 0;
    }
    
    SectionData* data = section->getSectionData();
    if (!data) {
        // Uniform Section
        return section->getLOD().getUniformBlockLight();
    }
    
    int index = (ly << 8) | (lz << 4) | lx;
    uint8_t* blockLight = data->block_light;
    
    if (index % 2 == 0) {
        return blockLight[index / 2] & 0x0F;
    } else {
        return (blockLight[index / 2] >> 4) & 0x0F;
    }
}

/**
 * @brief 设置方块并执行光照更新（模拟游戏流程）
 * 
 * 游戏流程分析（关键！）：
 * 1. LevelChunk.setBlockState(pos, state) 被调用
 * 2. → LevelChunkSection.setBlockState() → LevelChunkSectionMixin 拦截，直接写C++内存
 * 3. → 返回 LevelChunk.setBlockState()，继续执行后续代码
 * 4. → 调用 getLightEngine().checkBlock(pos) ← 这一步会正常执行！
 * 5. → LevelLightEngineMixin 拦截 checkBlock，调用 CrustNative.checkBlockLight(0,0)
 * 
 * C++测试中：
 * - World::setBlock() 已经包含了 checkBlock 调用（第98行）
 * - 不需要手动再调用
 * 
 * @param maxUpdates 最大更新数量 (0=无限制)
 */
void setBlockWithLight(World* world, int x, int y, int z, uint16_t blockId, int maxUpdates = 0) {
    // World::setBlock() 会：
    // 1. 获取 oldBlockId
    // 2. 写入新方块
    // 3. 调用 lightEngine_->checkBlock(world, x, y, z, oldBlockId, blockId)
    world->setBlock(x, y, z, blockId);
    
    // 执行光照传播（可能需要多次调用以完全传播）
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        // 多次调用确保完全传播（loopCount限制为1000，可能不够）
        int attempts = 0;
        while (lightEngine->hasWork() && attempts < 100) {
            attempts++;
            lightEngine->runLightUpdates(world, maxUpdates);
        }
        if (attempts > 0) {
            std::cout << "    [DEBUG] setBlockWithLight(" << x << "," << y << "," << z << ") runLightUpdates调用次数: " << attempts << std::endl;
        }
    }
}

/**
 * @brief 缓存区域内的光照数据
 * @return 坐标到光照等级的映射
 */
std::unordered_map<int64_t, uint8_t> cacheAreaLighting(World* world, int minX, int minY, int minZ, 
                                                       int maxX, int maxY, int maxZ) {
    std::unordered_map<int64_t, uint8_t> cache;
    for (int x = minX; x <= maxX; ++x) {
        for (int y = minY; y <= maxY; ++y) {
            for (int z = minZ; z <= maxZ; ++z) {
                int64_t key;
                World::packBlockPos(x, y, z, key);  // 使用World的打包函数，正确处理负数
                cache[key] = getBlockLightLevel(world, x, y, z);
            }
        }
    }
    return cache;
}

/**
 * @brief 比较两个光照缓存
 * @return {相同数量, 不同数量, 详细差异信息}
 */
std::tuple<int, int, std::string> compareLightingCache(
    const std::unordered_map<int64_t, uint8_t>& cache1,
    const std::unordered_map<int64_t, uint8_t>& cache2) {
    
    int same = 0;
    int different = 0;
    std::string details;
    
    for (const auto& [key, level1] : cache1) {
        auto it = cache2.find(key);
        if (it != cache2.end()) {
            if (level1 == it->second) {
                same++;
            } else {
                different++;
                // 使用 World::unpackBlockPos 正确解包坐标
                int x, y, z;
                World::unpackBlockPos(key, x, y, z);
                
                char buf[128];
                snprintf(buf, sizeof(buf), "  (%d,%d,%d): 期望=%d 实际=%d\n", 
                        x, y, z, level1, it->second);
                details += buf;
            }
        }
    }
    
    return {same, different, details};
}

// ============================================================================
// 测试套件: 诊断测试 - 精确定位问题
// ============================================================================

TEST(MultiLightRemovalTest, DISABLED_Diagnostic_TwoTorchesClose) {
    World world(0, true);
    
    // 最简单的场景：两个近距离火把
    printf("[诊断] 放置火把1在 (0,0,0)\n");
    setBlockWithLight(&world, 0, 0, 0, 50);
    
    printf("[诊断] 放置火把2在 (5,0,0)\n");
    setBlockWithLight(&world, 5, 0, 0, 50);
    
    // 缓存两个火把的光照状态
    printf("[诊断] 缓存两个火把的光照...\n");
    auto lightingBoth = cacheAreaLighting(&world, -15, -5, -15, 20, 5, 15);
    
    // 移除火把1
    printf("[诊断] 移除火把1 (0,0,0)...\n");
    setBlockWithLight(&world, 0, 0, 0, 0);
    
    // 检查火把1位置附近的光照
    printf("[诊断] 移除火把1后的周围光照:\n");
    for (int dx = -3; dx <= 3; ++dx) {
        uint8_t light = getBlockLightLevel(&world, dx, 0, 0);
        printf("  (%d,0,0): %d\n", dx, light);
    }
    
    // 创建对照组 - 只放置火把2
    printf("[诊断] 创建对照组 - 只放置火把2...\n");
    World worldExpected(1, true);
    setBlockWithLight(&worldExpected, 5, 0, 0, 50);
    
    printf("[诊断] 对照组的光照:\n");
    for (int dx = -3; dx <= 3; ++dx) {
        uint8_t light = getBlockLightLevel(&worldExpected, dx, 0, 0);
        printf("  (%d,0,0): %d (期望)\n", dx, light);
    }
    
    // 比较整个区域
    auto lightingActual = cacheAreaLighting(&world, -15, -5, -15, 20, 5, 15);
    auto lightingExpected = cacheAreaLighting(&worldExpected, -15, -5, -15, 20, 5, 15);
    auto [same, different, details] = compareLightingCache(lightingExpected, lightingActual);
    
    printf("[诊断] 比较结果:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情:\n%s", details.c_str());
    }
    
    EXPECT_EQ(0, different) << "诊断测试失败：简单的两火把场景就有问题";
}

TEST(MultiLightRemovalTest, Diagnostic_ThreeTorchesLine) {
    World world(0, true);
    
    // 三个火把排成一线
    printf("[诊断] 排成一线的三个火把: (0,0,0), (5,0,0), (10,0,0)\n");
    setBlockWithLight(&world, 0, 0, 0, 50);
    setBlockWithLight(&world, 5, 0, 0, 50);
    setBlockWithLight(&world, 10, 0, 0, 50);
    
    // 移除中间的火把
    printf("[诊断] 移除中间火把 (5,0,0)...\n");
    setBlockWithLight(&world, 5, 0, 0, 0);
    
    // 对照组
    World worldExpected(1, true);
    setBlockWithLight(&worldExpected, 0, 0, 0, 50);
    setBlockWithLight(&worldExpected, 10, 0, 0, 50);
    
    // 比较
    auto lightingActual = cacheAreaLighting(&world, -15, -5, -15, 25, 5, 15);
    auto lightingExpected = cacheAreaLighting(&worldExpected, -15, -5, -15, 25, 5, 15);
    auto [same, different, details] = compareLightingCache(lightingExpected, lightingActual);
    
    printf("[诊断] 移除中间火把后:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情 (前20个):\n");
        int lineCount = 0;
        size_t pos = 0;
        while (lineCount < 20 && pos < details.size()) {
            size_t nextPos = details.find('\n', pos);
            if (nextPos == std::string::npos) break;
            printf("%s", details.substr(pos, nextPos - pos + 1).c_str());
            pos = nextPos + 1;
            lineCount++;
        }
    }
    
    EXPECT_EQ(0, different) << "诊断测试：三火把一线场景失败";
}

// ============================================================================
// 测试套件: 单光源基础测试
// ============================================================================

TEST(MultiLightRemovalTest, SingleTorch_PlaceAndRemove) {
    World world(0, true);
    
    // 步骤1: 放置一个火把在原点
    setBlockWithLight(&world, 0, 0, 0, 50);
    
    // 步骤2: 计算周围光照并缓存 (火把光照范围约 14 格)
    auto lightingAfterPlace = cacheAreaLighting(&world, -15, -15, -15, 15, 15, 15);
    
    // 验证火把本身发光
    uint8_t torchLight = getBlockLightLevel(&world, 0, 0, 0);
    EXPECT_EQ(14, torchLight) << "火把应该发出 14 级光照";
    
    // 验证邻居有光照
    uint8_t neighborLight = getBlockLightLevel(&world, 1, 0, 0);
    EXPECT_GT(neighborLight, 0) << "邻居应该有光照";
    
    // 步骤3: 拆掉火把
    setBlockWithLight(&world, 0, 0, 0, 0);
    
    // 步骤4: 再计算缓存，看看是不是全部为 0
    auto lightingAfterRemove = cacheAreaLighting(&world, -15, -15, -15, 15, 15, 15);
    
    // 验证所有位置光照都恢复为 0
    for (const auto& [key, level] : lightingAfterRemove) {
        EXPECT_EQ(0, level) << "移除火把后，所有位置光照应该为 0";
        if (level != 0) {
            // 打印第一个不为0的位置就停止
            int x = (key >> 40) & 0xFFFFFF;
            int y = (key >> 20) & 0xFFFFF;
            int z = key & 0xFFFFF;
            printf("[ERROR] 位置 (%d,%d,%d) 光照应为 0，实际为 %d\n", x, y, z, level);
            break;
        }
    }
}

// ============================================================================
// 测试套件: 双光源交互测试
// ============================================================================

TEST(MultiLightRemovalTest, TwoTorches_PlaceNearby_RemoveOne_PlaceAgain) {
    World world(0, true);
    
    // 预膨胀测试区域的所有 Section
    preInflateSections(&world, -2, 2, -1, 1, -2, 2);
    
    // 步骤1: 在原位置附近放置第二个火把
    setBlockWithLight(&world, 5, 0, 0, 50);  // 第二个火把
    auto lightingOnlySecond = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 步骤2: 再放置第一个火把 (原点)
    setBlockWithLight(&world, 0, 0, 0, 50);  // 第一个火把
    auto lightingBothTorches = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 步骤3: 随机拆掉一个 (这里拆掉第一个)
    setBlockWithLight(&world, 0, 0, 0, 0);
    
    // 步骤4: 比较和之前只有一个的时候的缓存对比
    auto lightingAfterRemoveFirst = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 比较留下的那个 (第二个火把) 的光照是否一致
    auto [same, different, details] = compareLightingCache(lightingOnlySecond, lightingAfterRemoveFirst);
    
    printf("[双火把测试] 移除第一个火把后:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情:\n%s", details.c_str());
    }
    
    // 验证: 移除第一个火把后，光照应该和只有第二个火把时完全一致
    EXPECT_EQ(0, different) << "移除第一个火把后，光照应该和只有第二个火把时一致";
}

TEST(MultiLightRemovalTest, TwoTorches_RemoveOther) {
    World world(0, true);
    
    // 预膨胀测试区域的所有 Section
    // 光照传播范围14步，所以需要覆盖 (-14,0,-14) 到 (19,0,14) 的 Section
    // Section 坐标：sx = (-14)/16 = -1 到 (19)/16 = 1
    preInflateSections(&world, -2, 2, -1, 1, -2, 2);
    
    // 步骤1: 在原位置附近放置第一个火把
    setBlockWithLight(&world, 0, 0, 0, 50);  // 第一个火把
    auto lightingOnlyFirst = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 步骤2: 再放置第二个火把
    setBlockWithLight(&world, 5, 0, 0, 50);  // 第二个火把
    
    // 步骤3: 拆掉第二个火把
    setBlockWithLight(&world, 5, 0, 0, 0);
    
    // 步骤4: 比较和之前只有第一个的时候的缓存对比
    auto lightingAfterRemoveSecond = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 比较留下的那个 (第一个火把) 的光照是否一致
    auto [same, different, details] = compareLightingCache(lightingOnlyFirst, lightingAfterRemoveSecond);
    
    printf("[双火把测试-反向] 移除第二个火把后:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情:\n%s", details.c_str());
    }
    
    // 验证: 移除第二个火把后，光照应该和只有第一个火把时完全一致
    EXPECT_EQ(0, different) << "移除第二个火把后，光照应该和只有第一个火把时一致";
}

// ============================================================================
// 测试套件: 多光源瞬间移除
// ============================================================================

TEST(MultiLightRemovalTest, MultipleTorches_SimultaneousRemoval) {
    World world(0, true);
    
    // 步骤1: 放置多个火把形成密集光照区域
    std::vector<std::tuple<int, int, int>> torchPositions = {
        {0, 0, 0},
        {5, 0, 0},
        {0, 0, 5},
        {5, 0, 5},
        {2, 0, 2}  // 中心位置
    };
    
    for (const auto& [x, y, z] : torchPositions) {
        setBlockWithLight(&world, x, y, z, 50);
    }
    
    // 步骤2: 缓存所有火把存在时的光照
    auto lightingAllTorches = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 20);
    
    // 步骤3: 瞬间移除所有火把
    for (const auto& [x, y, z] : torchPositions) {
        setBlockWithLight(&world, x, y, z, 0);
    }
    
    // 步骤4: 验证所有位置光照都恢复为 0
    auto lightingAfterRemovalAll = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 20);
    
    int nonZeroCount = 0;
    for (const auto& [key, level] : lightingAfterRemovalAll) {
        if (level != 0) {
            nonZeroCount++;
            if (nonZeroCount <= 10) {  // 只打印前10个错误
                // 解包坐标 (需要处理符号扩展)
                int x = (int)((key >> 40) & 0xFFFFFF);
                int y = (int)((key >> 20) & 0xFFFFF);
                int z = (int)(key & 0xFFFFF);
                // 转换为有符号数
                if (x & 0x800000) x |= 0xFF000000;
                if (y & 0x80000) y |= 0xFFF00000;
                if (z & 0x80000) z |= 0xFFF00000;
                printf("[多光源移除错误] 位置 (%d,%d,%d) 光照应为 0，实际为 %d\n", x, y, z, level);
            }
        }
    }
    
    EXPECT_EQ(0, nonZeroCount) << "移除所有火把后，仍有 " << nonZeroCount << " 个位置光照不为 0";
}

TEST(MultiLightRemovalTest, MultipleTorches_PartialRemoval) {
    World world(0, true);
    
    // 预膨胀测试区域的所有 Section
    preInflateSections(&world, -2, 2, -1, 1, -2, 2);
    
    // 步骤1: 放置多个火把
    std::vector<std::tuple<int, int, int>> torchPositions = {
        {0, 0, 0},
        {5, 0, 0},
        {0, 0, 5}
    };
    
    for (const auto& [x, y, z] : torchPositions) {
        setBlockWithLight(&world, x, y, z, 50);
    }
    
    // 步骤2: 只移除中间的火把
    setBlockWithLight(&world, 5, 0, 0, 0);
    auto lightingAfterPartialRemoval = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 20);
    
    // 步骤3: 重新创建相同场景但只放置剩余的火把
    World worldExpected(1, true);
    preInflateSections(&worldExpected, -2, 2, -1, 1, -2, 2);  // 预膨胀期望世界
    setBlockWithLight(&worldExpected, 0, 0, 0, 50);
    setBlockWithLight(&worldExpected, 0, 0, 5, 50);
    auto lightingExpected = cacheAreaLighting(&worldExpected, -15, -15, -15, 20, 15, 20);
    
    // 步骤4: 比较两个场景的光照
    auto [same, different, details] = compareLightingCache(lightingExpected, lightingAfterPartialRemoval);
    
    printf("[部分移除测试] 移除中间火把后:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情 (前20个):\n");
        // 只打印前20行
        int lineCount = 0;
        size_t pos = 0;
        while (lineCount < 20 && pos < details.size()) {
            size_t nextPos = details.find('\n', pos);
            if (nextPos == std::string::npos) break;
            printf("%s", details.substr(pos, nextPos - pos + 1).c_str());
            pos = nextPos + 1;
            lineCount++;
        }
    }
    
    EXPECT_EQ(0, different) << "部分移除后，光照应该和只放置剩余火把时一致";
}

// ============================================================================
// 测试套件: 光照密集区域测试
// ============================================================================

TEST(MultiLightRemovalTest, DenseArea_GridPattern) {
    World world(0, true);
    
    // 步骤1: 创建 3x3 网格的火把阵列 (光照极度密集)
    std::vector<std::tuple<int, int, int>> gridTorches;
    for (int x = 0; x <= 8; x += 4) {
        for (int z = 0; z <= 8; z += 4) {
            gridTorches.push_back({x, 0, z});
            setBlockWithLight(&world, x, 0, z, 50);
        }
    }
    
    printf("[密集网格测试] 放置了 %zu 个火把\n", gridTorches.size());
    
    // 步骤2: 缓存网格状态
    auto lightingGrid = cacheAreaLighting(&world, -5, -5, -5, 15, 5, 15);
    
    // 步骤3: 移除中心火把
    setBlockWithLight(&world, 4, 0, 4, 0);
    
    // 步骤4: 创建对照组 - 从头开始放置除中心外的所有火把
    World worldExpected(1, true);
    for (const auto& [x, y, z] : gridTorches) {
        if (x != 4 || z != 4) {  // 跳过中心
            setBlockWithLight(&worldExpected, x, y, z, 50);
        }
    }
    auto lightingExpected = cacheAreaLighting(&worldExpected, -5, -5, -5, 15, 5, 15);
    
    // 步骤5: 比较
    auto [same, different, details] = compareLightingCache(lightingExpected, 
        cacheAreaLighting(&world, -5, -5, -5, 15, 5, 15));
    
    printf("[密集网格测试] 移除中心火把后:\n");
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0 && different <= 50) {
        printf("  差异详情:\n%s", details.c_str());
    } else if (different > 50) {
        printf("  差异过多 (%d 处)，不显示详情\n", different);
    }
    
    EXPECT_EQ(0, different) << "密集区域移除光源后，光照应该一致";
}

TEST(MultiLightRemovalTest, DenseArea_RemoveMultiple) {
    World world(0, true);
    
    // 步骤1: 创建 4x4 网格
    std::vector<std::tuple<int, int, int>> allTorches;
    for (int x = 0; x <= 12; x += 4) {
        for (int z = 0; z <= 12; z += 4) {
            allTorches.push_back({x, 0, z});
            setBlockWithLight(&world, x, 0, z, 50);
        }
    }
    
    printf("[密集多移除测试] 放置了 %zu 个火把\n", allTorches.size());
    
    // 步骤2: 移除对角线上的火把
    std::vector<std::tuple<int, int, int>> toRemove = {
        {0, 0, 0},
        {4, 0, 4},
        {8, 0, 8},
        {12, 0, 12}
    };
    
    for (const auto& [x, y, z] : toRemove) {
        setBlockWithLight(&world, x, y, z, 0);
    }
    
    // 步骤3: 创建对照组
    World worldExpected(1, true);
    for (const auto& [x, y, z] : allTorches) {
        bool shouldPlace = true;
        for (const auto& [rx, ry, rz] : toRemove) {
            if (x == rx && y == ry && z == rz) {
                shouldPlace = false;
                break;
            }
        }
        if (shouldPlace) {
            setBlockWithLight(&worldExpected, x, y, z, 50);
        }
    }
    
    // 步骤4: 比较
    auto lightingActual = cacheAreaLighting(&world, -5, -5, -5, 20, 5, 20);
    auto lightingExpected = cacheAreaLighting(&worldExpected, -5, -5, -5, 20, 5, 20);
    auto [same, different, details] = compareLightingCache(lightingExpected, lightingActual);
    
    printf("[密集多移除测试] 移除 %zu 个火把后:\n", toRemove.size());
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    
    EXPECT_EQ(0, different) << "密集区域移除多个光源后，光照应该一致";
}

// ============================================================================
// 测试套件: 随机场景测试
// ============================================================================

TEST(MultiLightRemovalTest, Random_PlaceAndRemove) {
    World world(0, true);
    
    // 预先创建所有测试范围的Section（-15到25, y=-5到5 → Section -1到1, -1到0）
    printf("[随机测试] 预创建Section...\n");
    int sectionCount = 0;
    for (int sx = -1; sx <= 1; ++sx) {
        for (int sy = -1; sy <= 0; ++sy) {
            for (int sz = -1; sz <= 1; ++sz) {
                Section* section = world.getOrCreateSection(sx, sy, sz);
                // 确保Section有数据，避免UNIFORM传播问题
                if (section && !section->getSectionData()) {
                    section->inflate();
                }
                sectionCount++;
            }
        }
    }
    printf("[随机测试] world预创建了%d个Section\n", sectionCount);
    
    // 使用固定种子以便重现问题
    std::srand(12345);
    
    // 步骤1: 随机放置 10 个火把
    std::vector<std::tuple<int, int, int>> torches;
    printf("[随机测试] 火把位置:\n");
    for (int i = 0; i < 10; ++i) {
        int x = std::rand() % 20 - 10;  // -10 到 9
        int y = 0;
        int z = std::rand() % 20 - 10;
        torches.push_back({x, y, z});
        setBlockWithLight(&world, x, y, z, 50);
        printf("  火把%d: (%d, %d, %d)\n", i, x, y, z);
    }
    
    printf("[随机测试] 放置了 %zu 个随机位置的火把\n", torches.size());
    
    // 步骤2: 随机移除 5 个
    std::vector<int> indicesToRemove;
    for (int i = 0; i < 5; ++i) {
        int idx = std::rand() % torches.size();
        // 避免重复移除
        if (std::find(indicesToRemove.begin(), indicesToRemove.end(), idx) == indicesToRemove.end()) {
            indicesToRemove.push_back(idx);
        }
    }
    
    printf("[随机测试] 移除的火把索引: ");
    for (int idx : indicesToRemove) {
        printf("%d ", idx);
        auto [x, y, z] = torches[idx];
        printf("(%d,%d,%d) ", x, y, z);
        setBlockWithLight(&world, x, y, z, 0);
    }
    printf("\n");
    
    // 步骤3: 创建对照组
    World worldExpected(1, true);
    
    // 预先创建所有可能影响的Section（-15到25的范围）
    for (int sx = -1; sx <= 1; ++sx) {
        for (int sy = -1; sy <= 0; ++sy) {
            for (int sz = -1; sz <= 1; ++sz) {
                Section* section = worldExpected.getOrCreateSection(sx, sy, sz);
                // 确保Section有数据，避免UNIFORM传播问题
                if (section && !section->getSectionData()) {
                    section->inflate();
                }
            }
        }
    }
    printf("[随机测试] 对照组预创建了%d个Section\n", 3*2*3);
    
    printf("[随机测试] 剩余的火把:\n");
    
    // 先放置所有剩余火把（setBlock会调用checkBlock，将节点加入队列）
    for (size_t i = 0; i < torches.size(); ++i) {
        if (std::find(indicesToRemove.begin(), indicesToRemove.end(), (int)i) == indicesToRemove.end()) {
            auto [x, y, z] = torches[i];
            worldExpected.setBlock(x, y, z, 50);  // 只setBlock，不手动runLightUpdates
        }
    }
    
    // 检查队列状态
    LightEngine* lightEngine = worldExpected.getLightEngine();
    if (lightEngine) {
        bool hasWorkBefore = lightEngine->hasWork();
        printf("[随机测试] 放置火把后 hasWork() = %s\n", hasWorkBefore ? "true" : "false");
    }
    
    // 统一执行光照传播（循环调用直到完成）
    if (lightEngine) {
        int totalAttempts = 0;
        while (lightEngine->hasWork() && totalAttempts < 100) {
            totalAttempts++;
            int updates = lightEngine->runLightUpdates(&worldExpected, 0);
            printf("[随机测试]   传播轮次%d: 处理了%d个节点, hasWork()=%s\n", 
                   totalAttempts, updates, lightEngine->hasWork() ? "true" : "false");
        }
        printf("[随机测试] 对照组光照传播次数: %d\n", totalAttempts);
    }
    
    // 验证火把光照
    for (size_t i = 0; i < torches.size(); ++i) {
        if (std::find(indicesToRemove.begin(), indicesToRemove.end(), (int)i) == indicesToRemove.end()) {
            auto [x, y, z] = torches[i];
            uint8_t torchLight = getBlockLightLevel(&worldExpected, x, y, z);
            uint16_t blockId = worldExpected.getBlock(x, y, z);
            printf("  火把%zu: (%d, %d, %d) 光照=%d 方块ID=%d\n", i, x, y, z, torchLight, blockId);
        }
    }
    
    // 验证被移除的火把位置
    printf("[随机测试] 验证移除的火把位置:\n");
    for (int idx : indicesToRemove) {
        auto [x, y, z] = torches[idx];
        uint8_t light = getBlockLightLevel(&worldExpected, x, y, z);
        uint16_t blockId = worldExpected.getBlock(x, y, z);
        printf("  火把%d: (%d, %d, %d) 光照=%d 方块ID=%d (应该是0和空气0)\n", idx, x, y, z, light, blockId);
    }
    
    // 步骤4: 比较
    auto lightingActual = cacheAreaLighting(&world, -15, -5, -15, 25, 5, 25);
    auto lightingExpected = cacheAreaLighting(&worldExpected, -15, -5, -15, 25, 5, 25);
    
    // 调试：直接读取几个关键位置的光照
    printf("\n[DEBUG] 关键位置光照对比:\n");
    struct TestPos { int x, y, z; };
    TestPos positions[] = {
        {-7, 0, 0},  // 差异位置1
        {-6, 0, 3},  // 差异位置2
        {-4, 0, 8},  // 差异位置3
    };
    for (auto [x, y, z] : positions) {
        uint8_t actualDirect = getBlockLightLevel(&world, x, y, z);
        uint8_t expectedDirect = getBlockLightLevel(&worldExpected, x, y, z);
        
        int64_t key;
        World::packBlockPos(x, y, z, key);
        uint8_t actualCached = lightingActual[key];
        uint8_t expectedCached = lightingExpected[key];
        
        printf("  (%d,%d,%d): 实际直读=%d 实际缓存=%d | 期望直读=%d 期望缓存=%d\n",
               x, y, z, actualDirect, actualCached, expectedDirect, expectedCached);
    }
    
    // 调试：检查对照组某个火把周围的光照
    printf("[随机测试] 对照组光照检查:\n");
    for (int dx = -3; dx <= 3; ++dx) {
        uint8_t light = getBlockLightLevel(&worldExpected, -6 + dx, 0, -6);
        int64_t key;
        World::packBlockPos(-6 + dx, 0, -6, key);
        uint8_t cachedLight = lightingExpected[key];
        printf("  (%d,0,-6): 直读=%d 缓存=%d key=%lld\n", -6 + dx, light, cachedLight, (long long)key);
    }
    
    // 额外调试：检查 Z 方向传播
    printf("\n[DEBUG] Z方向光照传播检查 (从-6到2):\n");
    for (int dz = -6; dz <= 2; ++dz) {
        uint8_t light = getBlockLightLevel(&worldExpected, -7, 0, dz);
        uint16_t blockId = worldExpected.getBlock(-7, 0, dz);
        printf("  (-7,0,%d): 光照=%d 方块ID=%d\n", dz, light, blockId);
    }
    
    auto [same, different, details] = compareLightingCache(lightingExpected, lightingActual);
    
    printf("[随机测试] 缓存大小: 期望=%zu, 实际=%zu\n", 
           lightingExpected.size(), lightingActual.size());
    printf("[随机测试] 移除 %zu 个火把后:\n", indicesToRemove.size());
    printf("  相同位置数: %d\n", same);
    printf("  不同位置数: %d\n", different);
    if (different > 0) {
        printf("  差异详情 (前30个):\n");
        // 只打印前30行
        int lineCount = 0;
        size_t pos = 0;
        while (lineCount < 30 && pos < details.size()) {
            size_t nextPos = details.find('\n', pos);
            if (nextPos == std::string::npos) break;
            printf("%s", details.substr(pos, nextPos - pos + 1).c_str());
            pos = nextPos + 1;
            lineCount++;
        }
    }
    
    EXPECT_EQ(0, different) << "随机移除后，光照应该一致";
}

// ============================================================================
// 测试套件: 边界情况
// ============================================================================

TEST(MultiLightRemovalTest, EdgeCase_OverlappingLightSources) {
    World world(0, true);
    
    // 步骤1: 放置两个非常接近的火把 (距离=1)
    setBlockWithLight(&world, 0, 0, 0, 50);
    setBlockWithLight(&world, 1, 0, 0, 50);
    
    // 步骤2: 缓存两个火把的光照
    auto lightingBoth = cacheAreaLighting(&world, -15, -15, -15, 20, 15, 15);
    
    // 步骤3: 移除第一个
    setBlockWithLight(&world, 0, 0, 0, 0);
    
    // 步骤4: 验证第二个火把位置的光照仍然是 14
    uint8_t secondTorchLight = getBlockLightLevel(&world, 1, 0, 0);
    EXPECT_EQ(14, secondTorchLight) << "移除第一个火把后，第二个火把应该仍发光 14";
    
    // 步骤5: 验证第一个火把位置的光照是 13 (来自第二个火把)
    uint8_t firstTorchPosLight = getBlockLightLevel(&world, 0, 0, 0);
    EXPECT_EQ(13, firstTorchPosLight) << "移除第一个火把后，该位置应该有来自第二个火把的光照 13";
}

TEST(MultiLightRemovalTest, EdgeCase_AllAtOnce) {
    World world(0, true);
    
    // 放置 5x5 平面的火把阵列
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 5; ++z) {
            setBlockWithLight(&world, x * 3, 0, z * 3, 50);
        }
    }
    
    printf("[边界测试] 放置了 25 个火把形成平面阵列\n");
    
    // 一次性全部移除
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 5; ++z) {
            setBlockWithLight(&world, x * 3, 0, z * 3, 0);
        }
    }
    
    // 验证大范围内所有光照都为 0
    auto lightingAfter = cacheAreaLighting(&world, -5, -5, -5, 20, 5, 20);
    int nonZero = 0;
    for (const auto& [key, level] : lightingAfter) {
        if (level != 0) {
            nonZero++;
        }
    }
    
    EXPECT_EQ(0, nonZero) << "一次性移除 25 个火把后，仍有 " << nonZero << " 个位置光照不为 0";
}


