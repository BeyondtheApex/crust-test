/**
 * test_light_removal_from_dump.cpp - 从导出文件测试光照移除
 * 
 * 测试流程：
 * 1. 加载导出的 .crust3 区域文件和 .crustregistry 注册表
 * 2. 在 World 中重建区块数据
 * 3. 填充周边 Section 确保边界正确
 * 4. 按游戏逻辑依次移除光源 (checkBlock)
 * 5. 运行光照更新直到完成
 * 6. 验证所有方块光被清零
 */

#include <gtest/gtest.h>
#include "TestRegionLoader.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "lighting/LightEngine.h"
#include "BlockStateRegistry.h"
#include "crust_api.h"
#include <filesystem>
#include <iostream>
#include <set>

namespace crust {
namespace test {

// ============================================================================
// 测试配置
// ============================================================================

static const char* REGION_PATH = "F:/code/mc/crust/run/crust_dumps/test3.crust3";
static const char* REGISTRY_PATH = "F:/code/mc/crust/run/crust_dumps/block_registry.crustregistry";

// ============================================================================
// 辅助函数
// ============================================================================

// 从 nibble 数组获取值
static inline uint8_t getNibble(const uint8_t* array, int index) {
    int byteIdx = index >> 1;
    if (index & 1) {
        return (array[byteIdx] >> 4) & 0x0F;
    } else {
        return array[byteIdx] & 0x0F;
    }
}

// 设置 nibble 数组的值
static inline void setNibble(uint8_t* array, int index, uint8_t value) {
    int byteIdx = index >> 1;
    if (index & 1) {
        array[byteIdx] = (array[byteIdx] & 0x0F) | ((value & 0x0F) << 4);
    } else {
        array[byteIdx] = (array[byteIdx] & 0xF0) | (value & 0x0F);
    }
}

// ============================================================================
// 测试固件
// ============================================================================

class LightRemovalFromDumpTest : public ::testing::Test {
protected:
    static TestLightEnvironment testEnv;
    static bool envLoaded;
    
    World* world = nullptr;
    LightEngine* lightEngine = nullptr;
    int worldId = -1;
    
    static void SetUpTestSuite() {
        if (!std::filesystem::exists(REGION_PATH)) {
            std::cout << "Test data not found: " << REGION_PATH << "\n";
            return;
        }
        if (!std::filesystem::exists(REGISTRY_PATH)) {
            std::cout << "Registry not found: " << REGISTRY_PATH << "\n";
            return;
        }
        
        std::cout << "Loading test environment...\n";
        if (testEnv.setup(REGION_PATH, REGISTRY_PATH)) {
            envLoaded = true;
            std::cout << "  Loaded " << testEnv.loader.getChunkCount() << " chunks\n";
            std::cout << "  Light sources: " << testEnv.loader.getTotalLightSources() << "\n";
        }
    }
    
    void SetUp() override {
        if (!envLoaded) return;
        
        // 使用 World 直接构造
        worldId = 100;  // 使用固定的测试 ID
        world = new World(worldId, false);  // false = 服务端模式
        
        ASSERT_NE(world, nullptr);
        
        lightEngine = world->getLightEngine();
        ASSERT_NE(lightEngine, nullptr);
        
        // 设置方块注册表
        setupBlockRegistry();
        
        // 从测试数据重建区块
        rebuildChunksFromDump();
    }
    
    void TearDown() override {
        if (world) {
            delete world;
            world = nullptr;
        }
    }
    
    void setupBlockRegistry() {
        auto& registry = BlockStateRegistry::instance();
        const auto& testRegistry = testEnv.loader.getRegistry();
        
        // 批量设置方块属性
        for (int i = 0; i < 65536; i++) {
            if (testRegistry.emission[i] > 0 || testRegistry.opacity[i] > 0) {
                registry.setLightProperties(i, testRegistry.emission[i], testRegistry.opacity[i]);
            }
        }
    }
    
    void rebuildChunksFromDump() {
        const auto& chunks = testEnv.loader.getChunks();
        
        for (const auto& testChunk : chunks) {
            int32_t cx = testChunk.chunkX;
            int32_t cz = testChunk.chunkZ;
            
            for (const auto& testSection : testChunk.sections) {
                int8_t sy = testSection.sectionY;
                
                // 创建并膨胀 Section
                Section* section = world->getOrCreateSection(cx, sy, cz);
                if (!section) continue;
                
                section->inflate();
                SectionData* data = section->getSectionData();
                if (!data) continue;
                
                // 复制方块数据
                std::memcpy(data->blocks, testSection.blocks.data(), 
                           testSection.blocks.size() * sizeof(uint16_t));
                
                // 复制光照数据
                std::memcpy(data->block_light, testSection.blockLight.data(),
                           testSection.blockLight.size());
                std::memcpy(data->sky_light, testSection.skyLight.data(),
                           testSection.skyLight.size());
            }
        }
        
        std::cout << "  Rebuilt " << chunks.size() << " chunks in World\n";
    }
    
    // 填充周边 Section（确保边界正确）
    void fillSurroundingSections() {
        std::set<std::pair<int32_t, int32_t>> existingChunks;
        for (const auto& chunk : testEnv.loader.getChunks()) {
            existingChunks.insert({chunk.chunkX, chunk.chunkZ});
        }
        
        // 为每个现有区块的周围创建空 Section
        for (const auto& [cx, cz] : existingChunks) {
            for (int dx = -1; dx <= 1; dx++) {
                for (int dz = -1; dz <= 1; dz++) {
                    if (dx == 0 && dz == 0) continue;
                    
                    int32_t ncx = cx + dx;
                    int32_t ncz = cz + dz;
                    
                    if (existingChunks.count({ncx, ncz}) == 0) {
                        // 创建边界 Section
                        world->getOrCreateSection(ncx, -4, ncz);
                    }
                }
            }
        }
    }
};

TestLightEnvironment LightRemovalFromDumpTest::testEnv;
bool LightRemovalFromDumpTest::envLoaded = false;

// ============================================================================
// 测试用例
// ============================================================================

TEST_F(LightRemovalFromDumpTest, EnvironmentLoaded) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    EXPECT_NE(world, nullptr);
    EXPECT_NE(lightEngine, nullptr);
}

TEST_F(LightRemovalFromDumpTest, InitialBlockLightExists) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    // 统计初始的方块光数量
    int totalBlocksWithLight = 0;
    int totalLightSources = 0;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        Section* section = world->getSection(testChunk.chunkX, -4, testChunk.chunkZ);
        if (!section) continue;
        
        SectionData* data = section->getSectionData();
        if (!data) continue;
        
        for (int i = 0; i < 4096; i++) {
            uint8_t bl = getNibble(data->block_light, i);
            if (bl > 0) totalBlocksWithLight++;
            
            uint16_t blockId = data->blocks[i];
            if (testEnv.loader.getRegistry().isLightSource(blockId)) {
                totalLightSources++;
            }
        }
    }
    
    std::cout << "Initial state:\n";
    std::cout << "  Blocks with light: " << totalBlocksWithLight << "\n";
    std::cout << "  Light sources: " << totalLightSources << "\n";
    
    EXPECT_GT(totalBlocksWithLight, 0) << "Expected some blocks with light";
    EXPECT_GT(totalLightSources, 0) << "Expected some light sources";
}

TEST_F(LightRemovalFromDumpTest, RemoveAllLightSources) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    // 填充周边确保边界正确
    fillSurroundingSections();
    
    // 收集所有光源位置
    struct LightSourcePos {
        int32_t cx, cz;
        int x, y, z;
        uint16_t blockId;
    };
    std::vector<LightSourcePos> lightSources;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            for (int ly = 0; ly < 16; ly++) {
                for (int lz = 0; lz < 16; lz++) {
                    for (int lx = 0; lx < 16; lx++) {
                        uint16_t blockId = testSection.getBlock(lx, ly, lz);
                        if (testEnv.loader.getRegistry().isLightSource(blockId)) {
                            LightSourcePos pos;
                            pos.cx = testChunk.chunkX;
                            pos.cz = testChunk.chunkZ;
                            pos.x = testChunk.chunkX * 16 + lx;
                            pos.y = testSection.sectionY * 16 + ly;
                            pos.z = testChunk.chunkZ * 16 + lz;
                            pos.blockId = blockId;
                            lightSources.push_back(pos);
                        }
                    }
                }
            }
        }
    }
    
    std::cout << "Found " << lightSources.size() << " light sources to remove\n";
    
    // 依次移除每个光源（模拟游戏中的 setBlock）
    for (const auto& src : lightSources) {
        // 调用 LightEngine::checkBlock: oldBlockId = 光源, newBlockId = 0 (空气)
        lightEngine->checkBlock(world, src.x, src.y, src.z, src.blockId, 0);
        
        // 更新方块数据为空气
        Section* section = world->getSection(src.x >> 4, src.y >> 4, src.z >> 4);
        if (section) {
            SectionData* data = section->getSectionData();
            if (data) {
                int idx = (src.y & 15) * 256 + (src.z & 15) * 16 + (src.x & 15);
                data->blocks[idx] = 0;  // 设为空气
            }
        }
    }
    
    // 运行光照更新直到完成
    int totalUpdates = 0;
    int iterations = 0;
    const int MAX_ITERATIONS = 1000;
    
    while (lightEngine->hasWork() && iterations < MAX_ITERATIONS) {
        int updates = lightEngine->runLightUpdates(world, 10000);
        totalUpdates += updates;
        iterations++;
    }
    
    std::cout << "Light updates completed:\n";
    std::cout << "  Total updates: " << totalUpdates << "\n";
    std::cout << "  Iterations: " << iterations << "\n";
    
    // 验证所有方块光都被清除
    int remainingBlockLight = 0;
    int maxRemainingLight = 0;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            for (int i = 0; i < 4096; i++) {
                uint8_t bl = getNibble(data->block_light, i);
                if (bl > 0) {
                    remainingBlockLight++;
                    if (bl > maxRemainingLight) maxRemainingLight = bl;
                }
            }
        }
    }
    
    std::cout << "After removal:\n";
    std::cout << "  Remaining blocks with light: " << remainingBlockLight << "\n";
    std::cout << "  Max remaining light level: " << maxRemainingLight << "\n";
    
    // 预期：所有方块光应该被清除
    EXPECT_EQ(remainingBlockLight, 0) 
        << "Expected all block light to be removed, but " 
        << remainingBlockLight << " blocks still have light";
}

TEST_F(LightRemovalFromDumpTest, DetailedLightRemovalAnalysis) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    fillSurroundingSections();
    
    // 找到一个有多个光源的 Section 进行详细分析
    const TestSection* targetSection = nullptr;
    const TestChunk* targetChunk = nullptr;
    int maxLightSources = 0;
    
    for (const auto& chunk : testEnv.loader.getChunks()) {
        for (const auto& section : chunk.sections) {
            int count = section.countLightSources(testEnv.loader.getRegistry());
            if (count > maxLightSources) {
                maxLightSources = count;
                targetSection = &section;
                targetChunk = &chunk;
            }
        }
    }
    
    if (!targetSection) {
        GTEST_SKIP() << "No sections with light sources found";
    }
    
    std::cout << "\nDetailed analysis of Chunk(" << targetChunk->chunkX 
              << ", " << targetChunk->chunkZ << ") Section Y=" 
              << static_cast<int>(targetSection->sectionY) << ":\n";
    std::cout << "  Light sources: " << maxLightSources << "\n";
    
    Section* section = world->getSection(targetChunk->chunkX, 
                                          targetSection->sectionY, 
                                          targetChunk->chunkZ);
    ASSERT_NE(section, nullptr);
    
    SectionData* data = section->getSectionData();
    ASSERT_NE(data, nullptr);
    
    // 统计初始状态
    int initialBlocksWithLight = 0;
    for (int i = 0; i < 4096; i++) {
        if (getNibble(data->block_light, i) > 0) initialBlocksWithLight++;
    }
    std::cout << "  Initial blocks with light: " << initialBlocksWithLight << "\n";
    
    // 找到此 Section 中的光源并移除
    std::vector<std::tuple<int, int, int, uint16_t>> sectionLightSources;
    for (int ly = 0; ly < 16; ly++) {
        for (int lz = 0; lz < 16; lz++) {
            for (int lx = 0; lx < 16; lx++) {
                int idx = ly * 256 + lz * 16 + lx;
                uint16_t blockId = data->blocks[idx];
                if (testEnv.loader.getRegistry().isLightSource(blockId)) {
                    sectionLightSources.push_back({lx, ly, lz, blockId});
                }
            }
        }
    }
    
    std::cout << "  Removing " << sectionLightSources.size() << " light sources one by one:\n";
    
    for (size_t i = 0; i < sectionLightSources.size(); i++) {
        auto [lx, ly, lz, blockId] = sectionLightSources[i];
        int worldX = targetChunk->chunkX * 16 + lx;
        int worldY = targetSection->sectionY * 16 + ly;
        int worldZ = targetChunk->chunkZ * 16 + lz;
        
        // 移除光源
        lightEngine->checkBlock(world, worldX, worldY, worldZ, blockId, 0);
        data->blocks[ly * 256 + lz * 16 + lx] = 0;
        
        // 运行光照更新
        while (lightEngine->hasWork()) {
            lightEngine->runLightUpdates(world, 10000);
        }
        
        // 统计当前状态
        int currentBlocksWithLight = 0;
        for (int j = 0; j < 4096; j++) {
            if (getNibble(data->block_light, j) > 0) currentBlocksWithLight++;
        }
        
        std::cout << "    After removing light source " << (i + 1) 
                  << ": " << currentBlocksWithLight << " blocks with light\n";
    }
    
    // 最终验证
    int finalBlocksWithLight = 0;
    for (int i = 0; i < 4096; i++) {
        if (getNibble(data->block_light, i) > 0) finalBlocksWithLight++;
    }
    
    std::cout << "  Final blocks with light: " << finalBlocksWithLight << "\n";
}

// ============================================================================
// 诊断测试：重建光照并对比
// ============================================================================

TEST_F(LightRemovalFromDumpTest, DiagnoseByRecalculatingLight) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    fillSurroundingSections();
    
    // 1. 备份原始光照数据
    std::map<std::tuple<int32_t, int8_t, int32_t>, std::vector<uint8_t>> originalBlockLight;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            auto key = std::make_tuple(testChunk.chunkX, testSection.sectionY, testChunk.chunkZ);
            originalBlockLight[key] = std::vector<uint8_t>(data->block_light, 
                                                            data->block_light + 2048);
        }
    }
    
    // 统计原始光照状态
    int originalBlocksWithLight = 0;
    int originalMaxLight = 0;
    for (const auto& [key, lightData] : originalBlockLight) {
        for (int i = 0; i < 4096; i++) {
            uint8_t light = getNibble(lightData.data(), i);
            if (light > 0) {
                originalBlocksWithLight++;
                if (light > originalMaxLight) originalMaxLight = light;
            }
        }
    }
    
    std::cout << "Step 1: Backed up " << originalBlockLight.size() << " section light data\n";
    std::cout << "  ORIGINAL STATE: " << originalBlocksWithLight << " blocks with light (max: " << (int)originalMaxLight << ")\n";
    
    // 2. 清零所有方块光
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            std::memset(data->block_light, 0, 2048);
        }
    }
    
    // 验证已清空
    int afterClearCount = 0;
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            for (int i = 0; i < 4096; i++) {
                if (getNibble(data->block_light, i) > 0) afterClearCount++;
            }
        }
    }
    
    std::cout << "Step 2: Cleared all block light\n";
    std::cout << "  AFTER CLEAR: " << afterClearCount << " blocks with light (should be 0)\n";
    
    // 3. 收集所有光源位置
    struct LightSourceInfo {
        int x, y, z;
        uint16_t blockId;
        uint8_t emission;
    };
    std::vector<LightSourceInfo> lightSources;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            for (int ly = 0; ly < 16; ly++) {
                for (int lz = 0; lz < 16; lz++) {
                    for (int lx = 0; lx < 16; lx++) {
                        int idx = ly * 256 + lz * 16 + lx;
                        uint16_t blockId = data->blocks[idx];
                        uint8_t emission = testEnv.loader.getRegistry().getEmission(blockId);
                        if (emission > 0) {
                            LightSourceInfo src;
                            src.x = testChunk.chunkX * 16 + lx;
                            src.y = testSection.sectionY * 16 + ly;
                            src.z = testChunk.chunkZ * 16 + lz;
                            src.blockId = blockId;
                            src.emission = emission;
                            lightSources.push_back(src);
                        }
                    }
                }
            }
        }
    }
    
    std::cout << "Step 3: Found " << lightSources.size() << " light sources\n";
    
    // 4. 从每个光源触发光照计算（使用 checkBlock 设置光源）
    for (const auto& src : lightSources) {
        // oldBlockId = 0 (空气), newBlockId = 光源方块
        lightEngine->checkBlock(world, src.x, src.y, src.z, 0, src.blockId);
    }
    
    // 运行光照更新
    int totalUpdates = 0;
    while (lightEngine->hasWork()) {
        totalUpdates += lightEngine->runLightUpdates(world, 100000);
    }
    
    std::cout << "Step 4: Recalculated light with " << totalUpdates << " updates\n";
    
    // 统计重新计算后的光照
    int recalcBlocksWithLight = 0;
    int recalcMaxLight = 0;
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            for (int i = 0; i < 4096; i++) {
                uint8_t light = getNibble(data->block_light, i);
                if (light > 0) {
                    recalcBlocksWithLight++;
                    if (light > recalcMaxLight) recalcMaxLight = light;
                }
            }
        }
    }
    std::cout << "  AFTER RECALC: " << recalcBlocksWithLight << " blocks with light (max: " << (int)recalcMaxLight << ")\n";
    
    // 5. 对比重新计算的光照与原始光照
    int totalBlocks = 0;
    int matchingBlocks = 0;
    int differentBlocks = 0;
    int originalHasMore = 0;  // 原始有光但重算无光
    int recalcHasMore = 0;    // 重算有光但原始无光
    int bothHaveButDifferent = 0;  // 都有光但值不同
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            auto key = std::make_tuple(testChunk.chunkX, testSection.sectionY, testChunk.chunkZ);
            const auto& origLight = originalBlockLight[key];
            
            for (int i = 0; i < 4096; i++) {
                uint8_t origVal = getNibble(origLight.data(), i);
                uint8_t newVal = getNibble(data->block_light, i);
                
                totalBlocks++;
                if (origVal == newVal) {
                    matchingBlocks++;
                } else {
                    differentBlocks++;
                    if (origVal > 0 && newVal == 0) originalHasMore++;
                    else if (origVal == 0 && newVal > 0) recalcHasMore++;
                    else bothHaveButDifferent++;
                }
            }
        }
    }
    
    std::cout << "\nStep 5: Comparison Results\n";
    std::cout << "  Total blocks checked: " << totalBlocks << "\n";
    std::cout << "  Matching: " << matchingBlocks << " (" 
              << (100.0 * matchingBlocks / totalBlocks) << "%)\n";
    std::cout << "  Different: " << differentBlocks << "\n";
    std::cout << "    Original has light, recalc doesn't: " << originalHasMore << "\n";
    std::cout << "    Recalc has light, original doesn't: " << recalcHasMore << "\n";
    std::cout << "    Both have but different values: " << bothHaveButDifferent << "\n";
    
    // 6. 现在尝试移除重新计算的光照
    std::cout << "\nStep 6: Removing recalculated light sources one by one...\n";
    
    int sourceIndex = 0;
    for (const auto& src : lightSources) {
        // 移除光源：oldBlockId = 光源, newBlockId = 0 (空气)
        lightEngine->checkBlock(world, src.x, src.y, src.z, src.blockId, 0);
        
        // 更新方块数据
        Section* section = world->getSection(src.x >> 4, src.y >> 4, src.z >> 4);
        if (section) {
            SectionData* data = section->getSectionData();
            if (data) {
                int idx = (src.y & 15) * 256 + (src.z & 15) * 16 + (src.x & 15);
                data->blocks[idx] = 0;
            }
        }
        
        // 运行光照更新
        while (lightEngine->hasWork()) {
            lightEngine->runLightUpdates(world, 100000);
        }
        
        // 每移除 10 个光源输出一次状态
        sourceIndex++;
        if (sourceIndex % 10 == 0 || sourceIndex == lightSources.size()) {
            int currentLightCount = 0;
            for (const auto& testChunk : testEnv.loader.getChunks()) {
                for (const auto& testSection : testChunk.sections) {
                    Section* sec = world->getSection(testChunk.chunkX, 
                                                      testSection.sectionY, 
                                                      testChunk.chunkZ);
                    if (!sec) continue;
                    SectionData* dat = sec->getSectionData();
                    if (!dat) continue;
                    
                    for (int i = 0; i < 4096; i++) {
                        if (getNibble(dat->block_light, i) > 0) currentLightCount++;
                    }
                }
            }
            std::cout << "  After removing " << sourceIndex << "/" << lightSources.size() 
                      << " sources: " << currentLightCount << " blocks with light\n";
        }
    }

    
    // 7. 检查是否有残留光照
    int remainingLight = 0;
    int maxRemaining = 0;
    
    for (const auto& testChunk : testEnv.loader.getChunks()) {
        for (const auto& testSection : testChunk.sections) {
            Section* section = world->getSection(testChunk.chunkX, 
                                                  testSection.sectionY, 
                                                  testChunk.chunkZ);
            if (!section) continue;
            SectionData* data = section->getSectionData();
            if (!data) continue;
            
            for (int i = 0; i < 4096; i++) {
                uint8_t bl = getNibble(data->block_light, i);
                if (bl > 0) {
                    remainingLight++;
                    if (bl > maxRemaining) maxRemaining = bl;
                }
            }
        }
    }
    
    std::cout << "\nStep 7: After removing recalculated light\n";
    std::cout << "  Remaining blocks with light: " << remainingLight << "\n";
    std::cout << "  Max remaining light level: " << maxRemaining << "\n";
    
    // 8. 判断结论
    std::cout << "\n=== DIAGNOSIS ===\n";
    if (differentBlocks > 0) {
        std::cout << "Original light data differs from recalculated!\n";
        std::cout << "This suggests the original world generation light initialization may have issues.\n";
    } else {
        std::cout << "Original and recalculated light data match perfectly.\n";
    }
    
    if (remainingLight > 0) {
        std::cout << "Light removal from RECALCULATED data also has residual light!\n";
        std::cout << "This suggests a BUG in the light engine's removal algorithm.\n";
    } else {
        std::cout << "Light removal from recalculated data works correctly!\n";
        std::cout << "The issue is likely in the original light data, not the engine.\n";
    }
}

// ============================================================================
// 天空光分析测试
// ============================================================================

TEST_F(LightRemovalFromDumpTest, AnalyzeSkyLightDistribution) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    
    const auto& chunks = testEnv.loader.getChunks();
    
    // 分析高度图值分布
    std::map<int, int> heightmapDistribution;
    int totalColumns = 0;
    int chunksWithHeightmap = 0;
    
    for (const auto& chunk : chunks) {
        if (chunk.worldSurface.size() == 256) {
            chunksWithHeightmap++;
            for (int i = 0; i < 256; ++i) {
                heightmapDistribution[chunk.worldSurface[i]]++;
                totalColumns++;
            }
        }
    }
    
    std::cout << "\n=== Heightmap Distribution ===\n";
    std::cout << "Chunks with WORLD_SURFACE heightmap: " << chunksWithHeightmap 
              << " / " << chunks.size() << "\n";
    std::cout << "Total columns: " << totalColumns << "\n";
    for (auto& [height, count] : heightmapDistribution) {
        double pct = 100.0 * count / totalColumns;
        std::cout << "  Height " << height << ": " << count << " (" << pct << "%)\n";
    }
    
    // 统计天空光分布
    std::map<int, int> skyLightDistribution;
    int totalBlocks = 0;
    int blocksWithPartialSkyLight = 0;
    
    // 异常详细信息
    struct AnomalyBlock {
        int worldX, worldY, worldZ;
        int skyLight;
        uint16_t blockId;
        int heightmapValue;
    };
    std::vector<AnomalyBlock> anomalies;
    
    for (const auto& chunk : chunks) {
        for (const auto& section : chunk.sections) {
            if (section.sectionY < -4) continue;
            
            for (int i = 0; i < 4096; ++i) {
                int localX = i & 15;
                int localY = (i >> 8) & 15;
                int localZ = (i >> 4) & 15;
                
                uint8_t skyLight = getNibble(section.skyLight.data(), i);
                uint16_t blockId = section.blocks[i];
                
                skyLightDistribution[skyLight]++;
                totalBlocks++;
                
                if (skyLight > 0 && skyLight < 15) {
                    blocksWithPartialSkyLight++;
                    int worldX = (chunk.chunkX << 4) | localX;
                    int worldY = (section.sectionY << 4) | localY;
                    int worldZ = (chunk.chunkZ << 4) | localZ;
                    int heightVal = chunk.getWorldSurfaceHeight(localX, localZ);
                    
                    if (anomalies.size() < 50) {
                        anomalies.push_back({worldX, worldY, worldZ, skyLight, blockId, heightVal});
                    }
                }
            }
        }
    }
    
    std::cout << "\n=== Sky Light Distribution ===\n";
    for (auto& [level, count] : skyLightDistribution) {
        double pct = 100.0 * count / totalBlocks;
        std::cout << "  Level " << level << ": " << count << " (" << pct << "%)\n";
    }
    
    std::cout << "\nBlocks with partial sky light (1-14): " << blocksWithPartialSkyLight << "\n";
    
    if (!anomalies.empty()) {
        std::cout << "\nSample anomalies with heightmap values:\n";
        for (const auto& a : anomalies) {
            bool aboveSurface = a.worldY >= a.heightmapValue;
            std::cout << "  (" << a.worldX << ", " << a.worldY << ", " << a.worldZ 
                      << ") sky=" << a.skyLight << " blockId=" << a.blockId
                      << " heightmap=" << a.heightmapValue
                      << (aboveSurface ? " [ABOVE]" : " [BELOW]")
                      << "\n";
        }
    }
}

} // namespace test
} // namespace crust
