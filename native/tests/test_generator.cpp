/**
 * ChunkGenerator 测试
 */

#include <gtest/gtest.h>
#include "generator/ChunkGenerator.h"
#include "section/Section.h"
#include "world/World.h"
#include "crust_api.h"

using namespace crust;

// ============================================================================
// FlatGeneratorSettings 测试
// ============================================================================

TEST(FlatGeneratorSettingsTest, EmptySettings) {
    FlatGeneratorSettings settings;
    EXPECT_EQ(settings.getTotalHeight(), 0);
    EXPECT_EQ(settings.getBlockAt(0), 0);
    EXPECT_EQ(settings.getBlockAt(100), 0);
}

TEST(FlatGeneratorSettingsTest, SingleLayer) {
    FlatGeneratorSettings settings;
    settings.addLayer(1, 5);  // 5 层石头
    
    EXPECT_EQ(settings.getTotalHeight(), 5);
    EXPECT_EQ(settings.getBlockAt(0), 1);
    EXPECT_EQ(settings.getBlockAt(4), 1);
    EXPECT_EQ(settings.getBlockAt(5), 0);  // 超出范围
}

TEST(FlatGeneratorSettingsTest, MultipleLayers) {
    FlatGeneratorSettings settings;
    settings.addLayer(10, 1)   // 基岩 1 层
            .addLayer(20, 3)   // 石头 3 层
            .addLayer(30, 1);  // 草方块 1 层
    
    EXPECT_EQ(settings.getTotalHeight(), 5);
    
    // 基岩层 y=0
    EXPECT_EQ(settings.getBlockAt(0), 10);
    
    // 石头层 y=1,2,3
    EXPECT_EQ(settings.getBlockAt(1), 20);
    EXPECT_EQ(settings.getBlockAt(2), 20);
    EXPECT_EQ(settings.getBlockAt(3), 20);
    
    // 草方块层 y=4
    EXPECT_EQ(settings.getBlockAt(4), 30);
    
    // 空气 y>=5
    EXPECT_EQ(settings.getBlockAt(5), 0);
    EXPECT_EQ(settings.getBlockAt(100), 0);
    
    // 负数 y
    EXPECT_EQ(settings.getBlockAt(-1), 0);
}

TEST(FlatGeneratorSettingsTest, ChainedAddLayer) {
    FlatGeneratorSettings settings;
    settings.addLayer(1, 1)
            .addLayer(2, 2)
            .addLayer(3, 3)
            .addLayer(4, 4);
    
    EXPECT_EQ(settings.getTotalHeight(), 10);
    EXPECT_EQ(settings.layers.size(), 4u);
}

// ============================================================================
// FlatChunkGenerator 测试
// ============================================================================

TEST(FlatChunkGeneratorTest, CreateDefaultFlat) {
    auto generator = GeneratorFactory::createDefaultFlat(10, 20, 30, 40);
    
    EXPECT_EQ(generator->getType(), GeneratorType::FLAT);
    EXPECT_EQ(generator->getName(), "flat");
    EXPECT_TRUE(generator->supportsParallel());
    
    int minY, maxY;
    generator->getYRange(minY, maxY);
    EXPECT_EQ(minY, -64);
    EXPECT_EQ(maxY, -64 + 6);  // 1+3+1+1 = 6
}

TEST(FlatChunkGeneratorTest, CreateClassicFlat) {
    auto generator = GeneratorFactory::createClassicFlat(10, 20, 30);
    
    const auto& settings = generator->getSettings();
    EXPECT_EQ(settings.layers.size(), 3u);
    EXPECT_EQ(settings.getTotalHeight(), 4);  // 1+2+1
}

TEST(FlatChunkGeneratorTest, GenerateSectionInLayerRange) {
    // 创建一个简单的超平坦配置
    FlatGeneratorSettings settings;
    settings.baseY = 0;  // 从 Y=0 开始
    settings.addLayer(10, 1)   // 基岩
            .addLayer(20, 3)   // 石头
            .addLayer(30, 1);  // 草方块
    
    FlatChunkGenerator generator(settings);
    
    // 创建一个 Section (位于 sectionY=0，即 Y=0-15)
    Section section;
    
    // 创建临时 World（不需要完整功能）
    World world(0, false);
    GenerationContext ctx(&world, 0, 0, 0, 12345);  // sectionY=0
    
    GenerationResult result = generator.generateSection(ctx, &section);
    
    EXPECT_TRUE(result.success);
    EXPECT_GT(result.blocksGenerated, 0);
    
    // 验证生成的方块
    // Y=0 应该是基岩(10)
    EXPECT_EQ(section.getBlock(0, 0, 0), 10);
    EXPECT_EQ(section.getBlock(8, 0, 8), 10);
    
    // Y=1,2,3 应该是石头(20)
    EXPECT_EQ(section.getBlock(0, 1, 0), 20);
    EXPECT_EQ(section.getBlock(0, 2, 0), 20);
    EXPECT_EQ(section.getBlock(0, 3, 0), 20);
    
    // Y=4 应该是草方块(30)
    EXPECT_EQ(section.getBlock(0, 4, 0), 30);
    
    // Y>=5 应该是空气(0)
    EXPECT_EQ(section.getBlock(0, 5, 0), 0);
    EXPECT_EQ(section.getBlock(0, 15, 0), 0);
}

TEST(FlatChunkGeneratorTest, GenerateSectionAboveLayers) {
    // 测试在层之上的 Section（应该全是空气）
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(10, 1)
            .addLayer(20, 3)
            .addLayer(30, 1);
    // 层顶部在 Y = -64 + 5 = -59
    
    FlatChunkGenerator generator(settings);
    
    Section section;
    World world(0, false);
    GenerationContext ctx(&world, 0, 0, 4, 12345);  // sectionY=4 => Y=64-79
    
    GenerationResult result = generator.generateSection(ctx, &section);
    
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.blocksGenerated, 0);  // 没有方块生成（全空气）
    
    // 验证全是空气
    for (int y = 0; y < 16; ++y) {
        EXPECT_EQ(section.getBlock(0, y, 0), 0);
    }
}

TEST(FlatChunkGeneratorTest, GenerateSectionBelowLayers) {
    // 测试在层之下的 Section（应该全是空气）
    FlatGeneratorSettings settings;
    settings.baseY = 0;  // 层从 Y=0 开始
    settings.addLayer(10, 5);
    
    FlatChunkGenerator generator(settings);
    
    Section section;
    World world(0, false);
    GenerationContext ctx(&world, 0, 0, -1, 12345);  // sectionY=-1 => Y=-16 to -1
    
    GenerationResult result = generator.generateSection(ctx, &section);
    
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.blocksGenerated, 0);
    
    for (int y = 0; y < 16; ++y) {
        EXPECT_EQ(section.getBlock(0, y, 0), 0);
    }
}

TEST(FlatChunkGeneratorTest, GenerateSectionPartialOverlap) {
    // 测试 Section 部分与层重叠的情况
    FlatGeneratorSettings settings;
    settings.baseY = 10;  // 层从 Y=10 开始
    settings.addLayer(99, 20);  // 20 层高，到 Y=29
    
    FlatChunkGenerator generator(settings);
    
    Section section;
    World world(0, false);
    GenerationContext ctx(&world, 0, 0, 0, 12345);  // sectionY=0 => Y=0-15
    
    // 只有 Y=10-15 应该有方块
    GenerationResult result = generator.generateSection(ctx, &section);
    
    EXPECT_TRUE(result.success);
    // 应该生成 6 层 (Y=10 到 Y=15) * 16*16 = 6 * 256 = 1536 个方块
    EXPECT_EQ(result.blocksGenerated, 6 * 16 * 16);
    
    // Y=0-9 应该是空气
    for (int y = 0; y < 10; ++y) {
        EXPECT_EQ(section.getBlock(0, y, 0), 0);
    }
    
    // Y=10-15 应该是方块
    for (int y = 10; y < 16; ++y) {
        EXPECT_EQ(section.getBlock(0, y, 0), 99);
    }
}

// ============================================================================
// GeneratorFactory 测试
// ============================================================================

TEST(GeneratorFactoryTest, CreateFromLayers) {
    std::vector<LayerConfig> layers = {
        {100, 1},  // 1 层
        {200, 5},  // 5 层
        {300, 2}   // 2 层
    };
    
    auto generator = GeneratorFactory::createFromLayers(layers, -32);
    
    const auto& settings = generator->getSettings();
    EXPECT_EQ(settings.baseY, -32);
    EXPECT_EQ(settings.getTotalHeight(), 8);
    EXPECT_EQ(settings.getBlockAt(0), 100);
    EXPECT_EQ(settings.getBlockAt(1), 200);
    EXPECT_EQ(settings.getBlockAt(5), 200);
    EXPECT_EQ(settings.getBlockAt(6), 300);
}

// ============================================================================
// GeneratorManager 测试
// ============================================================================

TEST(GeneratorManagerTest, SetAndGetGenerator) {
    GeneratorManager manager;
    
    EXPECT_EQ(manager.getGenerator(0), nullptr);
    
    auto generator = GeneratorFactory::createDefaultFlat(1, 2, 3, 4);
    ChunkGenerator* rawPtr = generator.get();
    
    manager.setGenerator(0, std::move(generator));
    
    EXPECT_EQ(manager.getGenerator(0), rawPtr);
    EXPECT_EQ(manager.getGenerator(1), nullptr);  // 不同世界
}

TEST(GeneratorManagerTest, RemoveGenerator) {
    GeneratorManager manager;
    
    manager.setGenerator(5, GeneratorFactory::createDefaultFlat(1, 2, 3, 4));
    EXPECT_NE(manager.getGenerator(5), nullptr);
    
    manager.removeGenerator(5);
    EXPECT_EQ(manager.getGenerator(5), nullptr);
}

TEST(GeneratorManagerTest, ReplaceGenerator) {
    GeneratorManager manager;
    
    auto gen1 = GeneratorFactory::createDefaultFlat(1, 2, 3, 4);
    auto gen2 = GeneratorFactory::createClassicFlat(10, 20, 30);
    ChunkGenerator* ptr2 = gen2.get();
    
    manager.setGenerator(0, std::move(gen1));
    manager.setGenerator(0, std::move(gen2));  // 替换
    
    EXPECT_EQ(manager.getGenerator(0), ptr2);
}

// ============================================================================
// 集成测试
// ============================================================================

TEST(GeneratorIntegrationTest, GenerateChunkInWorld) {
    // 创建世界
    World world(0, false);
    
    // 创建生成器
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(10, 1)   // 基岩
            .addLayer(20, 3)   // 石头
            .addLayer(30, 1)   // 泥土
            .addLayer(40, 1);  // 草方块
    
    FlatChunkGenerator generator(settings);
    
    // 生成区块 (0, 0)
    GenerationContext ctx(&world, 0, 0, -4, 12345);  // 从 sectionY=-4 开始
    GenerationResult result = generator.generateChunk(ctx, -4, 3);  // 生成 sectionY -4 到 3
    
    EXPECT_TRUE(result.success);
    EXPECT_GT(result.blocksGenerated, 0);
    
    // 验证世界中的方块
    // Y=-64 应该是基岩(10)
    EXPECT_EQ(world.getBlock(0, -64, 0), 10);
    EXPECT_EQ(world.getBlock(8, -64, 8), 10);
    
    // Y=-63,-62,-61 应该是石头(20)
    EXPECT_EQ(world.getBlock(0, -63, 0), 20);
    EXPECT_EQ(world.getBlock(0, -62, 0), 20);
    EXPECT_EQ(world.getBlock(0, -61, 0), 20);
    
    // Y=-60 应该是泥土(30)
    EXPECT_EQ(world.getBlock(0, -60, 0), 30);
    
    // Y=-59 应该是草方块(40)
    EXPECT_EQ(world.getBlock(0, -59, 0), 40);
    
    // Y=-58 及以上应该是空气(0)
    EXPECT_EQ(world.getBlock(0, -58, 0), 0);
    EXPECT_EQ(world.getBlock(0, 0, 0), 0);
    EXPECT_EQ(world.getBlock(0, 64, 0), 0);
}

TEST(GeneratorIntegrationTest, MultipleChunksConsistency) {
    World world(0, false);
    
    FlatGeneratorSettings settings;
    settings.baseY = 0;
    settings.addLayer(100, 10);  // 10 层
    
    FlatChunkGenerator generator(settings);
    
    // 生成多个区块
    for (int cx = -2; cx <= 2; ++cx) {
        for (int cz = -2; cz <= 2; ++cz) {
            GenerationContext ctx(&world, cx, cz, 0, 12345);
            GenerationResult result = generator.generateChunk(ctx, 0, 0);
            EXPECT_TRUE(result.success);
        }
    }
    
    // 验证所有区块一致
    for (int x = -32; x < 48; ++x) {
        for (int z = -32; z < 48; ++z) {
            for (int y = 0; y < 10; ++y) {
                EXPECT_EQ(world.getBlock(x, y, z), 100);
            }
            EXPECT_EQ(world.getBlock(x, 10, z), 0);  // 空气
        }
    }
}
// ============================================================================
// 高度图集成测试
// ============================================================================

TEST(GeneratorHeightmapTest, FinalizeHeightmapsBasic) {
    // 模拟 Java 调用流程:
    // 1. setFlatGenerator
    // 2. generateChunk (内部调用 finalizeHeightmaps)
    // 3. getHeight 应该返回正确的值
    
    World world(0, false);
    
    // 创建生成器配置 (模拟 Minecraft 超平坦)
    // 基岩(1) + 泥土(3) x 2 + 草方块(1) = 4 层, 从 Y=-64 开始
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(1, 1)    // 基岩 1 层
            .addLayer(2, 2)    // 泥土 2 层  
            .addLayer(3, 1);   // 草方块 1 层
    // 总高度 = 4, topY = -64 + 4 = -60
    
    FlatChunkGenerator generator(settings);
    
    // 生成区块 (0, 0)
    int chunkX = 0, chunkZ = 0;
    int minSectionY = -4, maxSectionY = 19;  // 模拟主世界范围
    
    GenerationContext ctx(&world, chunkX, chunkZ, 0, 12345);
    GenerationResult result = generator.generateChunk(ctx, minSectionY, maxSectionY);
    
    EXPECT_TRUE(result.success);
    EXPECT_GT(result.blocksGenerated, 0);
    
    // 验证高度图
    int expectedHeight = settings.baseY + settings.getTotalHeight();  // -60
    
    // 检查所有 256 个位置
    ChunkColumn* column = world.getColumn(chunkX, chunkZ);
    ASSERT_NE(column, nullptr);
    
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int height = column->getHeight(x, z, HeightmapType::WORLD_SURFACE);
            EXPECT_EQ(height, expectedHeight) 
                << "Height mismatch at (" << x << ", " << z << "): "
                << "expected " << expectedHeight << ", got " << height;
        }
    }
}

TEST(GeneratorHeightmapTest, FinalizeHeightmapsMultipleChunks) {
    // 测试生成多个区块后的高度图
    World world(0, false);
    
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(1, 1)
            .addLayer(2, 3);
    // topY = -64 + 4 = -60
    
    FlatChunkGenerator generator(settings);
    
    int expectedHeight = -60;
    int minSectionY = -4, maxSectionY = 19;
    
    // 生成 3x3 = 9 个区块
    for (int cx = -1; cx <= 1; ++cx) {
        for (int cz = -1; cz <= 1; ++cz) {
            GenerationContext ctx(&world, cx, cz, 0, 12345);
            GenerationResult result = generator.generateChunk(ctx, minSectionY, maxSectionY);
            EXPECT_TRUE(result.success) << "Failed to generate chunk (" << cx << ", " << cz << ")";
        }
    }
    
    // 验证所有区块的高度图
    for (int cx = -1; cx <= 1; ++cx) {
        for (int cz = -1; cz <= 1; ++cz) {
            ChunkColumn* column = world.getColumn(cx, cz);
            ASSERT_NE(column, nullptr) << "Column missing for chunk (" << cx << ", " << cz << ")";
            
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    int height = column->getHeight(x, z, HeightmapType::WORLD_SURFACE);
                    EXPECT_EQ(height, expectedHeight)
                        << "Chunk (" << cx << ", " << cz << ") "
                        << "local (" << x << ", " << z << "): "
                        << "expected " << expectedHeight << ", got " << height;
                }
            }
        }
    }
    
    // 使用 World::getHeight API 验证
    for (int worldX = -16; worldX < 32; ++worldX) {
        for (int worldZ = -16; worldZ < 32; ++worldZ) {
            int height = world.getHeight(worldX, worldZ, 0);  // WORLD_SURFACE
            EXPECT_EQ(height, expectedHeight)
                << "World pos (" << worldX << ", " << worldZ << "): "
                << "expected " << expectedHeight << ", got " << height;
        }
    }
}

TEST(GeneratorHeightmapTest, HeightmapInitialValue) {
    // 验证 ChunkColumn 在调用 recalculateHeightmap() 后高度图的初始值
    // 注意: 新创建的 ChunkColumn 高度图未初始化，必须调用 recalculateHeightmap()
    ChunkColumn column(0, 0);
    column.recalculateHeightmap();  // 初始化高度图
    
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int height = column.getHeight(x, z, HeightmapType::WORLD_SURFACE);
            EXPECT_EQ(height, ChunkColumn::MIN_WORLD_Y)
                << "Initial height at (" << x << ", " << z << "): "
                << "expected " << ChunkColumn::MIN_WORLD_Y << ", got " << height;
        }
    }
}

TEST(GeneratorHeightmapTest, DirectHeightmapFill) {
    // 测试直接填充高度图数组（finalizeHeightmaps 的核心逻辑）
    ChunkColumn column(0, 0);
    
    int16_t testValue = 42;
    
    // 获取高度图数组并直接填充
    int16_t* heightmap = column.getHeightmapArray(HeightmapType::WORLD_SURFACE);
    ASSERT_NE(heightmap, nullptr);
    
    for (int i = 0; i < 256; ++i) {
        heightmap[i] = testValue;
    }
    
    // 验证读取
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int height = column.getHeight(x, z, HeightmapType::WORLD_SURFACE);
            EXPECT_EQ(height, testValue)
                << "After direct fill at (" << x << ", " << z << ")";
        }
    }
}

// ============================================================================
// 生成器 LOD 计数器测试
// ============================================================================

TEST(GeneratorHeightmapTest, GeneratorUpdatesLODCounters) {
    // 验证生成器生成方块后，Section 的 LOD 计数器被正确更新
    World world(0, false);
    
    FlatGeneratorSettings settings;
    settings.baseY = -64;
    settings.addLayer(1, 1)    // 基岩 1 层 (Y=-64)
            .addLayer(2, 2)    // 泥土 2 层 (Y=-63 到 -62)
            .addLayer(3, 1);   // 草方块 1 层 (Y=-61)
    // 4 层方块，从 Y=-64 到 Y=-61
    
    FlatChunkGenerator generator(settings);
    
    // 生成区块
    int chunkX = 0, chunkZ = 0;
    int minSectionY = -4, maxSectionY = 0;  // 只测试有方块的范围
    
    GenerationContext ctx(&world, chunkX, chunkZ, 0, 12345);
    GenerationResult result = generator.generateChunk(ctx, minSectionY, maxSectionY);
    
    EXPECT_TRUE(result.success);
    
    // 检查 Section Y=-4 的 LOD 计数器
    // Y=-64 到 -49 对应 sectionY=-4
    // 应该有 4 层 * 256 = 1024 个非空方块
    Section* section = world.getSection(chunkX, -4, chunkZ);
    ASSERT_NE(section, nullptr);
    
    const LODHeader& lod = section->getLOD();
    EXPECT_EQ(lod.nonEmptyCount, 1024) 
        << "Expected 1024 non-empty blocks (4 layers * 16 * 16)";
    
    // 检查 nonEmptyMask_ 是否被正确设置
    ChunkColumn* column = world.getColumn(chunkX, chunkZ);
    ASSERT_NE(column, nullptr);
    
    EXPECT_TRUE(column->isSectionNonEmpty(-4))
        << "Section -4 should be marked as non-empty";
    
    // 检查其他 Section 应该是空的
    for (int sy = -3; sy <= maxSectionY; ++sy) {
        Section* sec = world.getSection(chunkX, sy, chunkZ);
        if (sec) {
            const LODHeader& secLod = sec->getLOD();
            EXPECT_EQ(secLod.nonEmptyCount, 0)
                << "Section " << sy << " should have 0 non-empty blocks";
        }
    }
}

// ============================================================================
// 测试 crust_updateCountersAndMask API
// ============================================================================

TEST(GeneratorHeightmapTest, UpdateCountersAndMaskAPI) {
    // 使用内部类而不是 API
    World world(0, false);
    
    // 创建一个 Section
    Section* section = world.getOrCreateSection(0, 0, 0);
    ASSERT_NE(section, nullptr);
    EXPECT_EQ(section->getNonEmptyCount(), 0);
    
    // 获取 ChunkColumn
    ChunkColumn* column = world.getColumn(0, 0);
    ASSERT_NE(column, nullptr);
    
    // 初始时 Section 应该被标记为空
    EXPECT_FALSE(column->isSectionNonEmpty(0))
        << "Empty section should not be marked as non-empty";
    
    // 测试：更新计数器并同步 nonEmptyMask
    // 模拟放置一个方块 (air -> stone)
    uint16_t oldCount = section->getNonEmptyCount();
    section->updateCounters(0, 1);  // air -> stone
    uint16_t newCount = section->getNonEmptyCount();
    
    // 如果非空状态改变，更新 nonEmptyMask_
    bool wasNonEmpty = (oldCount > 0);
    bool isNonEmpty = (newCount > 0);
    if (wasNonEmpty != isNonEmpty) {
        column->updateNonEmptyStatus(0, isNonEmpty);
    }
    
    // 验证计数器更新
    EXPECT_EQ(section->getNonEmptyCount(), 1)
        << "NonEmptyCount should be 1 after placing stone";
    
    // 验证 nonEmptyMask_ 更新
    EXPECT_TRUE(column->isSectionNonEmpty(0))
        << "Section should be marked as non-empty after placing block";
    
    // 模拟移除方块 (stone -> air)
    oldCount = section->getNonEmptyCount();
    section->updateCounters(1, 0);  // stone -> air
    newCount = section->getNonEmptyCount();
    
    wasNonEmpty = (oldCount > 0);
    isNonEmpty = (newCount > 0);
    if (wasNonEmpty != isNonEmpty) {
        column->updateNonEmptyStatus(0, isNonEmpty);
    }
    
    // 验证计数器更新
    EXPECT_EQ(section->getNonEmptyCount(), 0)
        << "NonEmptyCount should be 0 after removing stone";
    
    // 验证 nonEmptyMask_ 更新
    EXPECT_FALSE(column->isSectionNonEmpty(0))
        << "Section should be marked as empty after removing all blocks";
}