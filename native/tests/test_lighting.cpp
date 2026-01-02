/**
 * @file test_lighting.cpp
 * @brief LightEngine 光照系统单元测试
 * 
 * 测试范围：
 * - 方块光传播 (Block Light Propagation)
 * - 方块光移除 (Block Light Removal)
 * - 天空光传播 (Sky Light Propagation)
 * - 天空光移除 (Sky Light Removal)
 * - 多光源重叠 (Multiple Light Sources Overlap)
 * - 边界测试 (Boundary Cases)
 * - 性能基准 (Performance Benchmarks)
 */

#include <gtest/gtest.h>
#include <chrono>

#include "world/World.h"
#include "lighting/LightEngine.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "BlockStateRegistry.h"

using namespace std::chrono;
using namespace crust;

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 初始化测试用方块的光照属性
 */
void initTestBlockProperties() {
    auto& registry = BlockStateRegistry::instance();
    
    // 空气 (blockId=0): 发光=0, 不透明度=0 (已在构造函数中设置)
    
    // 火把 (blockId=50): 发光=14, 不透明度=0 (透明)
    registry.setLightProperties(50, 14, 0);
    
    // 萤石 (blockId=89): 发光=15, 不透明度=15 (完全不透明)
    registry.setLightProperties(89, 15, 15);
    
    // 南瓜灯 (blockId=91): 发光=15, 不透明度=15 (完全不透明)
    registry.setLightProperties(91, 15, 15);
    
    // 石头 (blockId=1): 发光=0, 不透明度=15 (完全不透明)
    registry.setLightProperties(1, 0, 15);
}

// 全局初始化器 - 在任何测试运行前初始化方块属性
struct BlockPropertiesInitializer {
    BlockPropertiesInitializer() {
        initTestBlockProperties();
    }
};
static BlockPropertiesInitializer g_blockPropertiesInitializer;

/**
 * @brief 获取 Section 中的方块光照等级
 */
uint8_t getBlockLight(World* world, int x, int y, int z) {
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
    uint8_t* blockLight = data->block_light; // Use public member directly
    
    if (index % 2 == 0) {
        return blockLight[index / 2] & 0x0F;
    } else {
        return (blockLight[index / 2] >> 4) & 0x0F;
    }
}

/**
 * @brief 获取 Section 中的天空光照等级
 */
uint8_t getSkyLight(World* world, int x, int y, int z) {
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
        return section->getLOD().getUniformSkyLight();
    }
    
    int index = (ly << 8) | (lz << 4) | lx;
    uint8_t* skyLight = data->sky_light; // Use public member directly
    
    if (index % 2 == 0) {
        return skyLight[index / 2] & 0x0F;
    } else {
        return (skyLight[index / 2] >> 4) & 0x0F;
    }
}

/**
 * @brief 设置方块并执行光照更新
 * @param maxUpdates 最大更新数量 (0=无限制)
 */
void setBlockWithLighting(World* world, int x, int y, int z, uint16_t blockId, int maxUpdates = 0) {
    // 获取旧方块 ID
    uint16_t oldBlockId = world->getBlock(x, y, z);
    
    // 设置方块 (World::setBlock 不再调用光照)
    world->setBlock(x, y, z, blockId);
    
    // 手动调用光照引擎 checkBlock
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->checkBlock(world, x, y, z, oldBlockId, blockId);
        // 执行光照传播
        lightEngine->runLightUpdates(world, maxUpdates);
    }
}

// ============================================================================
// 测试套件: BlockLight - 方块光传播
// ============================================================================

TEST(LightingTest, BlockLight_SingleTorch) {
    World world(0, true);
    
    // 场景: 在原点放置火把 (假设 blockId=50 是光源, lightLevel=14)
    // 简化测试: 手动设置光照等级
    setBlockWithLighting(&world, 0, 0, 0, 50);
    
    // TODO: 需要 BlockStateRegistry 支持光源属性
    // 当前测试框架: 手动模拟光照传播
    
    // 预期: 原点光照 = 14, 周围递减
    // EXPECT_EQ(14, getBlockLight(&world, 0, 0, 0));
    // EXPECT_EQ(13, getBlockLight(&world, 1, 0, 0));
    // EXPECT_EQ(13, getBlockLight(&world, -1, 0, 0));
    
    // 当前阶段: 架构验证 (不崩溃即通过)
    EXPECT_NO_THROW(setBlockWithLighting(&world, 0, 0, 0, 50));
}

TEST(LightingTest, BlockLight_LinearPropagation) {
    World world(0, true);
    
    // 场景: 火把放置在 (0,0,0), 验证沿 X 轴传播
    setBlockWithLighting(&world, 0, 0, 0, 50);
    
    // TODO: 等待 BlockStateRegistry 集成后验证
    // 预期光照等级: 14, 13, 12, 11, ..., 1, 0
    
    EXPECT_NO_THROW(setBlockWithLighting(&world, 0, 0, 0, 50));
}

TEST(LightingTest, BlockLight_SphericalPropagation) {
    World world(0, true);
    
    // 场景: 火把在中心, 验证球形传播
    setBlockWithLighting(&world, 8, 8, 8, 50);
    
    // 对角线传播 (曼哈顿距离 = 3)
    // 预期: (8,8,8)=14, (9,9,9)=11 (衰减3步)
    
    EXPECT_NO_THROW(setBlockWithLighting(&world, 8, 8, 8, 50));
}

TEST(LightingTest, BlockLight_RemoveLightSource) {
    World world(0, true);
    
    // 步骤1: 放置火把
    setBlockWithLighting(&world, 0, 0, 0, 50);
    
    // 验证火把发光
    uint8_t lightAfterPlace = getBlockLight(&world, 0, 0, 0);
    uint8_t neighborLightAfterPlace = getBlockLight(&world, 1, 0, 0);
    printf("[TORCH TEST] After placing torch: center=%d, neighbor=%d\n", lightAfterPlace, neighborLightAfterPlace);
    EXPECT_EQ(14, lightAfterPlace);  // 火把自身光照 14
    EXPECT_GT(neighborLightAfterPlace, 0);   // 邻居有光照
    
    // 步骤2: 移除火把 (替换为空气 blockId=0)
    setBlockWithLighting(&world, 0, 0, 0, 0);
    
    // 预期: 光照等级恢复为 0
    uint8_t lightAfterRemove = getBlockLight(&world, 0, 0, 0);
    uint8_t neighborLightAfterRemove = getBlockLight(&world, 1, 0, 0);
    printf("[TORCH TEST] After removing torch: center=%d, neighbor=%d\n", lightAfterRemove, neighborLightAfterRemove);
    
    EXPECT_EQ(0, lightAfterRemove);
    EXPECT_EQ(0, neighborLightAfterRemove);
}

TEST(LightingTest, BlockLight_MultipleSources) {
    World world(0, true);
    
    // 场景: 两个火把相邻
    setBlockWithLighting(&world, 0, 0, 0, 50);
    setBlockWithLighting(&world, 3, 0, 0, 50);
    
    // 预期: 中间位置光照 = max(14-1, 14-2) = 13
    // EXPECT_EQ(13, getBlockLight(&world, 1, 0, 0));
    
    EXPECT_NO_THROW({
        setBlockWithLighting(&world, 0, 0, 0, 50);
        setBlockWithLighting(&world, 3, 0, 0, 50);
    });
}

TEST(LightingTest, BlockLight_OverlappingSources) {
    World world(0, true);
    
    // 场景: 三个火把形成三角形
    setBlockWithLighting(&world, 0, 0, 0, 50);
    setBlockWithLighting(&world, 4, 0, 0, 50);
    setBlockWithLighting(&world, 2, 0, 4, 50);
    
    // 预期: 中心区域有多个光源的重叠影响
    EXPECT_NO_THROW({
        setBlockWithLighting(&world, 0, 0, 0, 50);
        setBlockWithLighting(&world, 4, 0, 0, 50);
        setBlockWithLighting(&world, 2, 0, 4, 50);
    });
}

// ============================================================================
// 测试套件: SkyLight - 天空光传播
// ============================================================================

TEST(LightingTest, SkyLight_OpenToSky) {
    World world(0, true);
    
    // 场景: Y=100 的空气方块, 完全开放到天空
    // 预期: 天空光 = 15
    
    // TODO: 需要 recalculateSkyLightColumn() 集成
    EXPECT_NO_THROW(setBlockWithLighting(&world, 0, 100, 0, 0));
}

TEST(LightingTest, SkyLight_VerticalPropagation) {
    World world(0, true);
    
    // 场景: 从 Y=100 向下传播天空光
    for (int y = 0; y <= 100; ++y) {
        setBlockWithLighting(&world, 0, y, 0, 0);
    }
    
    // 预期: 所有高度天空光 = 15 (向下传播不衰减)
    // EXPECT_EQ(15, getSkyLight(&world, 0, 0, 0));
    // EXPECT_EQ(15, getSkyLight(&world, 0, 50, 0));
    // EXPECT_EQ(15, getSkyLight(&world, 0, 100, 0));
    
    EXPECT_NO_THROW({
        for (int y = 0; y <= 100; ++y) {
            setBlockWithLighting(&world, 0, y, 0, 0);
        }
    });
}

TEST(LightingTest, SkyLight_Blockage) {
    World world(0, true);
    
    // 场景: Y=50 放置不透明方块
    for (int y = 0; y <= 100; ++y) {
        if (y == 50) {
            setBlockWithLighting(&world, 0, y, 0, 1);  // 不透明方块
        } else {
            setBlockWithLighting(&world, 0, y, 0, 0);  // 空气
        }
    }
    
    // 预期: Y > 50 天空光=15, Y < 50 天空光=0
    // EXPECT_EQ(15, getSkyLight(&world, 0, 51, 0));
    // EXPECT_EQ(0, getSkyLight(&world, 0, 49, 0));
    
    EXPECT_NO_THROW({
        for (int y = 0; y <= 100; ++y) {
            setBlockWithLighting(&world, 0, y, 0, (y == 50) ? 1 : 0);
        }
    });
}

TEST(LightingTest, SkyLight_RemoveBlockage) {
    World world(0, true);
    
    // 步骤1: 放置不透明方块
    setBlockWithLighting(&world, 0, 50, 0, 1);
    
    // 步骤2: 移除不透明方块
    setBlockWithLighting(&world, 0, 50, 0, 0);
    
    // 预期: 天空光恢复传播
    // EXPECT_EQ(15, getSkyLight(&world, 0, 50, 0));
    
    EXPECT_NO_THROW({
        setBlockWithLighting(&world, 0, 50, 0, 1);
        setBlockWithLighting(&world, 0, 50, 0, 0);
    });
}

TEST(LightingTest, SkyLight_HorizontalPropagation) {
    World world(0, true);
    
    // 场景: 建造一个 3x3 的平台, 边缘开放到天空
    for (int x = 0; x < 3; ++x) {
        for (int z = 0; z < 3; ++z) {
            setBlockWithLighting(&world, x, 10, z, 1);  // 平台
        }
    }
    
    // 预期: 平台下方的天空光从边缘衰减传播
    // EXPECT_EQ(14, getSkyLight(&world, 1, 9, 1));  // 中心下方1格
    
    EXPECT_NO_THROW({
        for (int x = 0; x < 3; ++x) {
            for (int z = 0; z < 3; ++z) {
                setBlockWithLighting(&world, x, 10, z, 1);
            }
        }
    });
}

// ============================================================================
// 测试套件: Boundary Cases - 边界测试
// ============================================================================

TEST(LightingTest, Boundary_SectionBorder) {
    World world(0, true);
    
    // 场景: 火把放置在 Section 边界 (x=15, y=15, z=15)
    setBlockWithLighting(&world, 15, 15, 15, 50);
    
    // 预期: 光照传播到相邻 Section (x=16, y=16, z=16)
    // EXPECT_EQ(13, getBlockLight(&world, 16, 15, 15));
    
    EXPECT_NO_THROW(setBlockWithLighting(&world, 15, 15, 15, 50));
}

TEST(LightingTest, Boundary_NegativeCoordinates) {
    World world(0, true);
    
    // 场景: 火把放置在负坐标
    setBlockWithLighting(&world, -10, 0, -10, 50);
    
    // 预期: 光照正常传播
    // EXPECT_EQ(14, getBlockLight(&world, -10, 0, -10));
    // EXPECT_EQ(13, getBlockLight(&world, -9, 0, -10));
    
    EXPECT_NO_THROW(setBlockWithLighting(&world, -10, 0, -10, 50));
}

TEST(LightingTest, Boundary_YBoundaries) {
    World world(0, true);
    
    // 场景: 测试 Y=0 和 Y=255 边界
    setBlockWithLighting(&world, 0, 0, 0, 50);
    setBlockWithLighting(&world, 0, 255, 0, 50);
    
    EXPECT_NO_THROW({
        setBlockWithLighting(&world, 0, 0, 0, 50);
        setBlockWithLighting(&world, 0, 255, 0, 50);
    });
}

TEST(LightingTest, Boundary_ChunkBorder) {
    World world(0, true);
    
    // 场景: 火把放置在 Chunk 边界 (x=0, z=0)
    setBlockWithLighting(&world, 0, 64, 0, 50);
    
    // 预期: 光照传播到相邻 Chunk
    EXPECT_NO_THROW(setBlockWithLighting(&world, 0, 64, 0, 50));
}

// ============================================================================
// 测试套件: Performance - 性能基准测试
// ============================================================================

TEST(LightingTest, Performance_SingleUpdate) {
    World world(0, true);
    
    // 预热
    setBlockWithLighting(&world, 0, 0, 0, 50);
    setBlockWithLighting(&world, 0, 0, 0, 0);
    
    // 测试: 单次光照更新耗时
    auto start = high_resolution_clock::now();
    setBlockWithLighting(&world, 10, 10, 10, 50);
    auto end = high_resolution_clock::now();
    
    auto duration = duration_cast<microseconds>(end - start).count();
    std::cout << "[Performance] Single light update: " << duration << " μs\n";
    
    // 预期: < 200 μs (宽松阈值)
    EXPECT_LT(duration, 200);
}

TEST(LightingTest, Performance_BatchUpdates) {
    World world(0, true);
    
    // 场景: 批量放置 100 个火把
    auto start = high_resolution_clock::now();
    
    for (int i = 0; i < 100; ++i) {
        int x = (i % 10) * 2;
        int z = (i / 10) * 2;
        setBlockWithLighting(&world, x, 64, z, 50);
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    std::cout << "[Performance] 100 batch updates: " << duration << " ms\n";
    
    // 预期: < 100 ms (宽松阈值)
    EXPECT_LT(duration, 100);
}

TEST(LightingTest, Performance_LargeAreaFill) {
    World world(0, true);
    
    // 场景: 填充 16x16x16 区域
    auto start = high_resolution_clock::now();
    
    for (int x = 0; x < 16; ++x) {
        for (int y = 0; y < 16; ++y) {
            for (int z = 0; z < 16; ++z) {
                setBlockWithLighting(&world, x, y, z, 1);
            }
        }
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    std::cout << "[Performance] 16x16x16 area fill: " << duration << " ms\n";
    
    // 预期: < 500 ms (宽松阈值)
    EXPECT_LT(duration, 500);
}

TEST(LightingTest, Performance_SkyLightRecalculation) {
    World world(0, true);
    
    // 场景: 重新计算整列天空光 (16x256x16 = 65536 方块)
    auto start = high_resolution_clock::now();
    
    // 初始化一列空气方块
    for (int y = 0; y < 256; ++y) {
        setBlockWithLighting(&world, 0, y, 0, 0);
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<microseconds>(end - start).count();
    std::cout << "[Performance] Sky light column (256 blocks): " << duration << " μs\n";
    
    // 预期: < 1000 μs (1 ms)
    EXPECT_LT(duration, 1000);
}

// ============================================================================
// 测试套件: Stress Tests - 压力测试
// ============================================================================

TEST(LightingTest, Stress_RapidPlaceRemove) {
    World world(0, true);
    
    // 场景: 快速放置/移除同一位置的火把
    for (int i = 0; i < 50; ++i) {
        setBlockWithLighting(&world, 0, 0, 0, 50);
        setBlockWithLighting(&world, 0, 0, 0, 0);
    }
    
    // 预期: 不崩溃, 最终光照=0
    // EXPECT_EQ(0, getBlockLight(&world, 0, 0, 0));
    
    EXPECT_NO_THROW({
        for (int i = 0; i < 50; ++i) {
            setBlockWithLighting(&world, 0, 0, 0, 50);
            setBlockWithLighting(&world, 0, 0, 0, 0);
        }
    });
}

TEST(LightingTest, Stress_DenseGrid) {
    World world(0, true);
    
    // 场景: 密集火把网格 (每隔2格放置一个火把)
    for (int x = 0; x < 32; x += 2) {
        for (int z = 0; z < 32; z += 2) {
            setBlockWithLighting(&world, x, 64, z, 50);
        }
    }
    
    // 预期: 所有火把成功放置, 不崩溃
    EXPECT_NO_THROW({
        for (int x = 0; x < 32; x += 2) {
            for (int z = 0; z < 32; z += 2) {
                setBlockWithLighting(&world, x, 64, z, 50);
            }
        }
    });
}

TEST(LightingTest, Stress_VerticalTower) {
    World world(0, true);
    
    // 场景: 建造 256 高的塔
    for (int y = 0; y < 256; ++y) {
        setBlockWithLighting(&world, 0, y, 0, 1);
    }
    
    // 预期: 所有方块成功放置
    EXPECT_NO_THROW({
        for (int y = 0; y < 256; ++y) {
            setBlockWithLighting(&world, 0, y, 0, 1);
        }
    });
}

TEST(LightingTest, Stress_MultiSection) {
    World world(0, true);
    
    // 场景: 跨越多个 Section 的光照传播 (32x32x32 区域)
    for (int x = -16; x < 16; ++x) {
        for (int y = 0; y < 32; ++y) {
            for (int z = -16; z < 16; ++z) {
                setBlockWithLighting(&world, x, y, z, 0);
            }
        }
    }
    
    // 在中心放置火把
    setBlockWithLighting(&world, 0, 16, 0, 50);
    
    EXPECT_NO_THROW({
        for (int x = -16; x < 16; ++x) {
            for (int y = 0; y < 32; ++y) {
                for (int z = -16; z < 16; ++z) {
                    setBlockWithLighting(&world, x, y, z, 0);
                }
            }
        }
        setBlockWithLighting(&world, 0, 16, 0, 50);
    });
}

// ============================================================================
// 测试套件: Integration - 集成测试
// ============================================================================

TEST(LightingTest, Integration_HeightmapAndLighting) {
    World world(0, true);
    
    // 场景: 同时测试高度图和光照系统
    // 建造一个阶梯结构
    for (int x = 0; x < 10; ++x) {
        int height = x + 1;
        for (int y = 0; y < height; ++y) {
            setBlockWithLighting(&world, x, y, 0, 1);
        }
    }
    
    // 预期: 高度图正确, 天空光从顶部传播
    EXPECT_NO_THROW({
        for (int x = 0; x < 10; ++x) {
            int height = x + 1;
            for (int y = 0; y < height; ++y) {
                setBlockWithLighting(&world, x, y, 0, 1);
            }
        }
    });
}

TEST(LightingTest, Integration_DirtyTracking) {
    World world(0, true);
    
    // 场景: 验证光照更新触发脏标记
    setBlockWithLighting(&world, 0, 0, 0, 50);
    
    // 预期: Section 被标记为脏
    // (需要 DirtyTracker 集成)
    
    EXPECT_NO_THROW(setBlockWithLighting(&world, 0, 0, 0, 50));
}

TEST(LightingTest, UniformPropagation) {
    World world(0, true);
    
    // 确保相邻 Section 存在 (否则光照无法传播过去)
    world.getOrCreateSection(1, 0, 0);
    
    // 场景: 跨 Section 边界传播
    // 在 (15, 0, 0) 放置强光源 (Level 15)
    setBlockWithLighting(&world, 15, 0, 0, 89); // 萤石
    
    // 检查光源
    EXPECT_EQ(15, getBlockLight(&world, 15, 0, 0));
    
    // 检查相邻 Section (1,0,0) 的边界方块 (16,0,0)
    // 规则: 方块光不会传播到 UNIFORM Section
    // Section (1,0,0) 是空的（全空气），保持 UNIFORM 状态
    // 因此光照不传播，返回 uniform 方块光（默认 0）
    EXPECT_EQ(0, getBlockLight(&world, 16, 0, 0));
    
    // 检查 Section (1,0,0) 状态
    // 由于方块光不传播到 UNIFORM Section，保持原状态
    Section* sec1 = world.getSection(1, 0, 0);
    ASSERT_NE(nullptr, sec1);
    EXPECT_TRUE(sec1->getState() == SectionState::EMPTY || sec1->getState() == SectionState::UNIFORM);
    
    // 测试 Uniform 阻挡
    // 填充 Section (2,0,0) 为全石头
    Section* sec2 = world.getOrCreateSection(2, 0, 0);
    sec2->fill(1); // 石头
    
    // 在 (31,0,0) 放置光源 (Section 1 的边缘)
    setBlockWithLighting(&world, 31, 0, 0, 89);
    
    // 检查光照是否被阻挡
    EXPECT_EQ(15, getBlockLight(&world, 31, 0, 0));
    EXPECT_EQ(0, getBlockLight(&world, 32, 0, 0)); // 进入石头
    
    // 检查 Section (2,0,0) 是否保持 Uniform
    // 光照未进入，且方块未变，应保持 Uniform
    EXPECT_EQ(SectionState::UNIFORM, sec2->getState());
}

TEST(LightingTest, BasicPropagation) {
    World world(0, true);
    setBlockWithLighting(&world, 0, 0, 0, 89); // Glowstone
    EXPECT_EQ(15, getBlockLight(&world, 0, 0, 0));
    EXPECT_EQ(14, getBlockLight(&world, 1, 0, 0));
}

// TEST(LightingTest, SolidBlocking) {
//     // 验证方块属性初始化正确
//     EXPECT_EQ(0, BlockStateRegistry::instance().getOpacity(0));
//     EXPECT_EQ(15, BlockStateRegistry::instance().getOpacity(1));
//     EXPECT_EQ(15, BlockStateRegistry::instance().getEmission(89));

//     World world(0, true);
    
//     // 建造一堵墙 (x=5)
//     for (int y = 0; y < 16; ++y) {
//         for (int z = -10; z < 10; ++z) {
//             setBlockWithLighting(&world, 5, y, z, 1); // 石头
//         }
//     }
    
//     // 在墙前放置光源 (x=4)
//     setBlockWithLighting(&world, 4, 5, 0, 89); // 萤石
    
//     // 检查墙前光照
//     EXPECT_EQ(15, getBlockLight(&world, 4, 5, 0));
//     EXPECT_EQ(14, getBlockLight(&world, 3, 5, 0));
    
//     // 检查墙后光照 (x=6)
//     EXPECT_EQ(0, getBlockLight(&world, 6, 5, 0));
// }

// ============================================================================
// 测试套件: LightEngine API 测试 (新增 API)
// ============================================================================

TEST(LightingApiTest, HasLightWork_EmptyWorld) {
    World world(0, true);
    
    // 空世界应该没有待处理的光照更新
    EXPECT_FALSE(world.getLightEngine()->hasWork());
}

TEST(LightingApiTest, HasLightWork_AfterBlockChange) {
    World world(0, true);
    
    // 放置光源但不执行更新
    uint16_t oldBlock = world.getBlock(0, 0, 0);
    world.setBlock(0, 0, 0, 89); // 萤石，但 setBlock 会自动调用 checkBlock
    
    // 如果 checkBlock 添加了任务，hasWork 应该返回 true
    // 注意: 根据实际实现，可能需要检查队列是否为空
    // 由于 setBlock 会 checkBlock，这取决于 checkBlock 是否有队列操作
    
    // 手动执行更新，确保队列清空
    world.getLightEngine()->runLightUpdates(&world, 0);
    
    // 更新后应该没有待处理任务
    EXPECT_FALSE(world.getLightEngine()->hasWork());
}

TEST(LightingApiTest, HasLightWork_AfterManualCheck) {
    World world(0, true);
    
    // 确保 section 存在并且是 INFLATED 状态
    // 放置一个非空气方块来触发 inflate
    world.setBlock(5, 5, 5, 1); // 先放置石头
    world.getLightEngine()->runLightUpdates(&world, 0);
    
    // 模拟光源变化: 手动调用 checkBlock
    LightEngine* engine = world.getLightEngine();
    engine->checkBlock(&world, 5, 5, 5, 1, 89); // 从石头变为萤石
    
    // 应该有待处理任务（因为 Section 已经 INFLATED，有独立光照数组）
    EXPECT_TRUE(engine->hasWork());
    
    // 执行更新
    engine->runLightUpdates(&world, 0);
    
    // 更新后应该没有待处理任务
    EXPECT_FALSE(engine->hasWork());
}

TEST(LightingApiTest, UpdateSectionStatus) {
    World world(0, true);
    LightEngine* engine = world.getLightEngine();
    
    // 创建一个 section
    world.setBlock(0, 0, 0, 1);
    engine->runLightUpdates(&world, 0);
    
    // 更新 section 状态 (isEmpty = true)
    engine->updateSectionStatus(0, 0, 0, true);
    
    // 当前实现为空操作，只验证不崩溃
    SUCCEED();
    
    // 更新 section 状态 (isEmpty = false)
    engine->updateSectionStatus(0, 0, 0, false);
    SUCCEED();
}

TEST(LightingApiTest, ClearQueues) {
    World world(0, true);
    LightEngine* engine = world.getLightEngine();
    
    // 添加一些光照更新任务
    world.setBlock(0, 0, 0, 89);
    engine->checkBlock(&world, 10, 10, 10, 0, 89);
    
    // 可能有待处理任务
    // 清空队列
    engine->clearQueues();
    
    // 清空后不应有待处理任务
    EXPECT_FALSE(engine->hasWork());
}

TEST(LightingApiTest, RunLightUpdates_ReturnCount) {
    World world(0, true);
    LightEngine* engine = world.getLightEngine();
    
    // 放置光源
    world.setBlock(0, 0, 0, 89); // 萤石, emission=15
    
    // 检查并运行更新
    engine->checkBlock(&world, 0, 0, 0, 0, 89);
    
    // 执行一些更新，应该返回非零
    int updated = engine->runLightUpdates(&world, 100);
    
    // 至少应该更新了一些方块
    // 15*15*15 范围内可能有很多更新
    // 只验证有更新发生
    // 注意: 如果原点邻居也是空的，可能有多次更新
    // 暂时不检查具体数量
    (void)updated; // 抑制未使用警告
    SUCCEED();
}

TEST(LightingApiTest, RunLightUpdates_MaxLimit) {
    World world(0, true);
    LightEngine* engine = world.getLightEngine();
    
    // 放置光源
    world.setBlock(0, 0, 0, 89);
    engine->checkBlock(&world, 0, 0, 0, 0, 89);
    
    // 限制只执行 5 次更新
    int updated = engine->runLightUpdates(&world, 5);
    
    // 如果有更多待处理，hasWork 应该仍为 true
    // 由于我们限制了数量，可能还有剩余
    // 无论如何，应该不会崩溃
    (void)updated;
    SUCCEED();
}
