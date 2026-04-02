/**
 * test_parallel_light.cpp - 批量光照初始化一致性测试 + 幽灵光检测
 *
 * 测试内容:
 * 1. lightChunkBatch (串行模式 scheduler=nullptr) vs 逐个 lightChunk 一致性
 * 2. 批量初始化后，通过 checkBlock 移除所有光源，检测幽灵光照
 *
 * 数据来源: 从 crust_dumps/ 加载的真实游戏数据
 *
 * 注意: 吞吐量基准测试已移至 test_light_throughput.cpp (独立二进制)
 */

#include <gtest/gtest.h>
#include "../old/TestRegionLoader.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "lighting/LightEngine.h"
#include "BlockStateRegistry.h"
#include <filesystem>
#include <iostream>
#include <cstring>
#include <vector>
#include <set>
#include <map>
#include <deque>

namespace crust {
namespace test {

// ============================================================================
// 测试配置
// ============================================================================

static const char* REGION_PATH = "F:/code/mc/crust/run/crust_dumps/region_-90_-95_to_-82_-89.crust3";
static const char* REGISTRY_PATH = "F:/code/mc/crust/run/crust_dumps/block_registry.crustregistry";

static constexpr int MIN_SECTION_Y = -4;
static constexpr int MAX_SECTION_Y = 19;

// ============================================================================
// nibble 辅助
// ============================================================================

static inline uint8_t getNibble(const uint8_t* array, int index) {
    int byteIdx = index >> 1;
    if (index & 1) {
        return (array[byteIdx] >> 4) & 0x0F;
    } else {
        return array[byteIdx] & 0x0F;
    }
}

// ============================================================================
// 保存的光照快照 (per section)
// ============================================================================

struct LightSnapshot {
    int cx, sy, cz;
    uint8_t blockLight[2048];
    uint8_t skyLight[2048];
};

// ============================================================================
// 测试固件
// ============================================================================

class ParallelLightTest : public ::testing::Test {
protected:
    static TestLightEnvironment testEnv;
    static bool envLoaded;
    static int nextWorldId;

    World* world = nullptr;
    LightEngine* lightEngine = nullptr;
    int worldId = -1;

    static void SetUpTestSuite() {
        if (!std::filesystem::exists(REGION_PATH)) {
            std::cout << "Region not found: " << REGION_PATH << "\n";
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

        worldId = nextWorldId++;
        world = new World(worldId, false);
        ASSERT_NE(world, nullptr);

        lightEngine = world->getLightEngine();
        ASSERT_NE(lightEngine, nullptr);

        setupBlockRegistry();
    }

    void TearDown() override {
        if (world) {
            delete world;
            world = nullptr;
        }
    }

    // 设置方块注册表
    void setupBlockRegistry() {
        auto& registry = BlockStateRegistry::instance();
        registry.initialize(65536);
        const auto& testReg = testEnv.loader.getRegistry();
        for (int i = 0; i < 65536; i++) {
            if (testReg.emission[i] > 0 || testReg.opacity[i] > 0) {
                registry.setLightProperties(i, testReg.emission[i], testReg.opacity[i]);
            }
            if (testReg.faceOcclusion[i] > 0) {
                registry.setFaceOcclusion(i, testReg.faceOcclusion[i]);
            }
        }
    }

    // 从 dump 重建区块 (只拷贝方块数据, 不拷贝光照)
    void rebuildChunksBlocksOnly() {
        const auto& chunks = testEnv.loader.getChunks();
        auto& pool = world->getContext().getSectionDataPool();

        for (const auto& testChunk : chunks) {
            int32_t cx = testChunk.chunkX;
            int32_t cz = testChunk.chunkZ;

            // 确保 ChunkColumn 存在 + 拷贝高度图
            ChunkColumn* col = world->getOrCreateColumn(cx, cz);
            if (col && testChunk.worldSurface.size() == 256) {
                int16_t* hm = col->getHeightmapArray(HeightmapType::WORLD_SURFACE);
                std::memcpy(hm, testChunk.worldSurface.data(), 256 * sizeof(int16_t));
            }

            for (const auto& testSection : testChunk.sections) {
                int8_t sy = testSection.sectionY;
                Section* section = world->getOrCreateSection(cx, sy, cz);
                if (!section) continue;

                section->inflate(pool);
                SectionData* data = section->getSectionData(pool);
                if (!data) continue;

                // 只拷贝方块数据
                std::memcpy(data->blocks, testSection.blocks.data(),
                            testSection.blocks.size() * sizeof(uint16_t));
                // 清零光照
                std::memset(data->block_light, 0, 2048);
                std::memset(data->sky_light, 0, 2048);

                section->clearFlag(Section::FLAG_LIGHT_INITIALIZED);
            }
        }
    }

    // 给没有数据的周围区块也创建空 section (边界传播需要)
    void ensureSurroundingSections() {
        std::set<std::pair<int32_t, int32_t>> existing;
        for (const auto& chunk : testEnv.loader.getChunks()) {
            existing.insert({chunk.chunkX, chunk.chunkZ});
        }
        for (const auto& [cx, cz] : existing) {
            for (int dx = -1; dx <= 1; dx++) {
                for (int dz = -1; dz <= 1; dz++) {
                    if (dx == 0 && dz == 0) continue;
                    int32_t ncx = cx + dx;
                    int32_t ncz = cz + dz;
                    if (existing.count({ncx, ncz}) == 0) {
                        world->getOrCreateSection(ncx, -4, ncz);
                    }
                }
            }
        }
    }

    // 清零 world 中所有 section 的光照数据
    void clearAllLight() {
        auto& pool = world->getContext().getSectionDataPool();
        const auto& chunks = testEnv.loader.getChunks();
        for (const auto& tc : chunks) {
            for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
                Section* s = world->getSection(tc.chunkX, sy, tc.chunkZ);
                if (!s) continue;
                SectionData* d = s->getSectionData(pool);
                if (d) {
                    std::memset(d->block_light, 0, 2048);
                    std::memset(d->sky_light, 0, 2048);
                }
                s->clearFlag(Section::FLAG_LIGHT_INITIALIZED);
                s->getLODMutable().setUniformBlockLight(0);
                s->getLODMutable().setUniformSkyLight(0);
            }
        }
        lightEngine->clearQueues();
    }

    // 对所有区块保存光照快照
    std::vector<LightSnapshot> captureLightSnapshot() {
        std::vector<LightSnapshot> snapshots;
        auto& pool = world->getContext().getSectionDataPool();
        const auto& chunks = testEnv.loader.getChunks();
        for (const auto& tc : chunks) {
            for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
                Section* s = world->getSection(tc.chunkX, sy, tc.chunkZ);
                if (!s) continue;
                SectionData* d = s->getSectionData(pool);
                if (!d) continue;

                LightSnapshot snap;
                snap.cx = tc.chunkX;
                snap.sy = sy;
                snap.cz = tc.chunkZ;
                std::memcpy(snap.blockLight, d->block_light, 2048);
                std::memcpy(snap.skyLight, d->sky_light, 2048);
                snapshots.push_back(snap);
            }
        }
        return snapshots;
    }

    // 收集区块坐标列表
    std::vector<ChunkCoord> getChunkCoords() {
        std::vector<ChunkCoord> coords;
        for (const auto& tc : testEnv.loader.getChunks()) {
            coords.push_back({tc.chunkX, tc.chunkZ});
        }
        return coords;
    }
};

TestLightEnvironment ParallelLightTest::testEnv;
bool ParallelLightTest::envLoaded = false;
int ParallelLightTest::nextWorldId = 200;

// ============================================================================
// Test 1: 环境加载验证
// ============================================================================

TEST_F(ParallelLightTest, EnvironmentLoaded) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";
    EXPECT_NE(world, nullptr);
    EXPECT_NE(lightEngine, nullptr);
}

// ============================================================================
// Test 2: lightChunkBatch vs 逐个 lightChunk 一致性
// ============================================================================

TEST_F(ParallelLightTest, BatchVsSingleConsistency) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";

    auto coords = getChunkCoords();
    ASSERT_GT(coords.size(), 0u);

    // --- 参考: 逐个 lightChunk ---
    rebuildChunksBlocksOnly();
    ensureSurroundingSections();

    for (const auto& c : coords) {
        lightEngine->lightChunk(world, c.x, c.z);
    }
    auto refSnapshot = captureLightSnapshot();

    // --- 被测: lightChunkBatch (scheduler=nullptr → 串行) ---
    clearAllLight();

    lightEngine->lightChunkBatch(world, coords.data(),
                                  static_cast<int>(coords.size()), nullptr);
    auto batchSnapshot = captureLightSnapshot();

    // --- 比较 ---
    ASSERT_EQ(refSnapshot.size(), batchSnapshot.size())
        << "Snapshot count mismatch";

    int totalMismatchBlock = 0;
    int totalMismatchSky = 0;

    for (size_t i = 0; i < refSnapshot.size(); ++i) {
        const auto& rs = refSnapshot[i];
        const auto& bs = batchSnapshot[i];
        ASSERT_EQ(rs.cx, bs.cx);
        ASSERT_EQ(rs.sy, bs.sy);
        ASSERT_EQ(rs.cz, bs.cz);

        for (int idx = 0; idx < 4096; idx++) {
            uint8_t rb = getNibble(rs.blockLight, idx);
            uint8_t bb = getNibble(bs.blockLight, idx);
            if (rb != bb) totalMismatchBlock++;

            uint8_t rk = getNibble(rs.skyLight, idx);
            uint8_t bk = getNibble(bs.skyLight, idx);
            if (rk != bk) totalMismatchSky++;
        }
    }

    std::cout << "  Total sections compared: " << refSnapshot.size() << "\n";
    if (totalMismatchBlock > 0)
        std::cout << "  Block light mismatches: " << totalMismatchBlock << "\n";
    if (totalMismatchSky > 0)
        std::cout << "  Sky light mismatches:   " << totalMismatchSky << "\n";

    EXPECT_EQ(totalMismatchBlock, 0) << "Block light differs between batch and single";
    EXPECT_EQ(totalMismatchSky, 0) << "Sky light differs between batch and single";
}

// ============================================================================
// Test 3: 批量初始化后移除所有光源 — 幽灵光检测
// ============================================================================

TEST_F(ParallelLightTest, GhostLightAfterRemoval) {
    if (!envLoaded) GTEST_SKIP() << "Test data not available";

    auto coords = getChunkCoords();
    ASSERT_GT(coords.size(), 0u);

    // --- 批量初始化光照 ---
    rebuildChunksBlocksOnly();
    ensureSurroundingSections();
    lightEngine->lightChunkBatch(world, coords.data(),
                                  static_cast<int>(coords.size()), nullptr);

    // --- 收集所有光源 ---
    auto& pool = world->getContext().getSectionDataPool();
    const auto& testChunks = testEnv.loader.getChunks();

    struct BlockPos { int x, y, z; uint16_t blockId; };
    std::vector<BlockPos> lightSources;

    for (const auto& tc : testChunks) {
        int baseX = tc.chunkX << 4;
        int baseZ = tc.chunkZ << 4;
        for (const auto& ts : tc.sections) {
            int baseY = static_cast<int>(ts.sectionY) << 4;
            for (int y = 0; y < 16; y++) {
                for (int z = 0; z < 16; z++) {
                    for (int x = 0; x < 16; x++) {
                        int idx = (y << 8) | (z << 4) | x;
                        uint16_t blockId = ts.blocks[idx];
                        if (BlockStateRegistry::instance().getEmission(blockId) > 0) {
                            lightSources.push_back({
                                baseX + x, baseY + y, baseZ + z, blockId
                            });
                        }
                    }
                }
            }
        }
    }
    std::cout << "  Found " << lightSources.size() << " light sources to remove\n";

    // --- 通过 checkBlock 移除所有光源 (oldId=发光, newId=air) ---
    for (const auto& ls : lightSources) {
        lightEngine->checkBlock(world, ls.x, ls.y, ls.z, ls.blockId, 0);
    }

    // --- 执行光照更新直到完成 ---
    int totalUpdated = lightEngine->runLightUpdates(world, 0);
    std::cout << "  runLightUpdates processed: " << totalUpdated << " blocks\n";

    // --- 验证: 所有 block_light 应该为 0 ---
    int ghostCount = 0;
    int maxGhost = 0;
    int ghostSections = 0;

    for (const auto& tc : testChunks) {
        for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
            Section* s = world->getSection(tc.chunkX, sy, tc.chunkZ);
            if (!s) continue;
            SectionData* d = s->getSectionData(pool);
            if (!d) continue;

            bool sectionHasGhost = false;
            for (int idx = 0; idx < 4096; idx++) {
                uint8_t bl = getNibble(d->block_light, idx);
                if (bl > 0) {
                    ghostCount++;
                    if (bl > maxGhost) maxGhost = bl;
                    sectionHasGhost = true;
                }
            }
            if (sectionHasGhost) ghostSections++;
        }
    }

    std::cout << "  Ghost light blocks: " << ghostCount
              << " (max level " << maxGhost << ")"
              << " in " << ghostSections << " sections\n";

    EXPECT_EQ(ghostCount, 0) << "Ghost block light detected after removing all sources";
}

} // namespace test
} // namespace crust

