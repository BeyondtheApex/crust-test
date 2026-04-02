/**
 * test_light_throughput.cpp - 光照引擎流水线吞吐量基准测试
 *
 * 比较串行 (scheduler=nullptr) vs 并行 (ServiceScheduler) 光照初始化性能。
 *
 * 设计思路:
 *   1. 将转储的 63 个区块平铺 N 次 (TILE_COUNT) 到不同世界坐标,
 *      构建一个巨大的工作池 (63 × 16 = 1008 个区块)
 *   2. 9-color 棋盘格每种颜色 ~112 个区块, 16 workers 始终有活干
 *   3. 每轮: 清除光照标记 → lightChunkBatch(全部 1008 个区块) → 计时
 *   4. 只计算纯光照时间, 数据准备完全分离
 *   5. CPU 始终处于满载状态, 测量持续吞吐量
 *
 * 运行: light_throughput_bench
 */

#include <gtest/gtest.h>
#include "../old/TestRegionLoader.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "lighting/LightEngine.h"
#include "scheduler/ServiceScheduler.h"
#include "BlockStateRegistry.h"
#include <filesystem>
#include <iostream>
#include <cstring>
#include <vector>
#include <chrono>
#include <thread>

namespace crust {
namespace test {

static const char* REGION_PATH =
    "F:/code/mc/crust/run/crust_dumps/region_-90_-95_to_-82_-89.crust3";
static const char* REGISTRY_PATH =
    "F:/code/mc/crust/run/crust_dumps/block_registry.crustregistry";

static constexpr int MIN_SECTION_Y = -4;
static constexpr int MAX_SECTION_Y = 19;

// ---- 流水线配置 ----
static constexpr int TILE_SPACING   = 64;  // 平铺间距 (区块), 远大于光照传播范围
static constexpr int TILES_PER_SIDE = 4;   // 4×4 网格
static constexpr int TILE_COUNT     = TILES_PER_SIDE * TILES_PER_SIDE; // 16 份
static constexpr int WARMUP_ITERS   = 2;
static constexpr int MEASURE_ITERS  = 5;

// ============================================================================
// 辅助函数
// ============================================================================

// 将一个转储区块的方块数据写入 World (带坐标偏移)
static void loadChunkAtOffset(World* world, const TestChunk& tc,
                               int offsetX, int offsetZ) {
    int cx = tc.chunkX + offsetX;
    int cz = tc.chunkZ + offsetZ;
    auto& pool = world->getContext().getSectionDataPool();
    ChunkColumn* col = world->getOrCreateColumn(cx, cz);
    if (col && tc.worldSurface.size() == 256) {
        int16_t* hm = col->getHeightmapArray(HeightmapType::WORLD_SURFACE);
        std::memcpy(hm, tc.worldSurface.data(), 256 * sizeof(int16_t));
    }
    for (const auto& ts : tc.sections) {
        Section* section = world->getOrCreateSection(cx, ts.sectionY, cz);
        if (!section) continue;
        section->inflate(pool);
        SectionData* data = section->getSectionData(pool);
        if (!data) continue;
        std::memcpy(data->blocks, ts.blocks.data(),
                    ts.blocks.size() * sizeof(uint16_t));
        std::memset(data->block_light, 0, 2048);
        std::memset(data->sky_light, 0, 2048);
        section->clearFlag(Section::FLAG_LIGHT_INITIALIZED);
    }
}

static void ensureNeighbours(World* world, int cx, int cz) {
    for (int dx = -1; dx <= 1; dx++) {
        for (int dz = -1; dz <= 1; dz++) {
            if (dx == 0 && dz == 0) continue;
            if (!world->getColumn(cx + dx, cz + dz)) {
                for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy)
                    world->getOrCreateSection(cx + dx, sy, cz + dz);
            }
        }
    }
}

// 清除所有区块的光照初始化标记, 使 lightChunkIsolated 重新计算
static void resetLightFlags(World* world,
                            const std::vector<ChunkCoord>& coords) {
    for (const auto& c : coords) {
        for (int sy = MIN_SECTION_Y; sy <= MAX_SECTION_Y; ++sy) {
            Section* s = world->getSection(c.x, sy, c.z);
            if (s) s->clearFlag(Section::FLAG_LIGHT_INITIALIZED);
        }
    }
}

// ============================================================================
// 流水线吞吐量测试
// ============================================================================

TEST(LightThroughput, PipelineBench) {
    if (!std::filesystem::exists(REGION_PATH) ||
        !std::filesystem::exists(REGISTRY_PATH))
        GTEST_SKIP() << "Dump files not found";

    // ---- 加载转储数据 ----
    TestLightEnvironment env;
    ASSERT_TRUE(env.setup(REGION_PATH, REGISTRY_PATH));
    const auto& dumpChunks = env.loader.getChunks();
    ASSERT_GT(dumpChunks.size(), 0u);

    // ---- 方块注册表 ----
    auto& registry = BlockStateRegistry::instance();
    registry.initialize(65536);
    const auto& testReg = env.loader.getRegistry();
    for (int i = 0; i < 65536; i++) {
        if (testReg.emission[i] > 0 || testReg.opacity[i] > 0)
            registry.setLightProperties(i, testReg.emission[i], testReg.opacity[i]);
        if (testReg.faceOcclusion[i] > 0)
            registry.setFaceOcclusion(i, testReg.faceOcclusion[i]);
    }

    // ---- 创建 World, 平铺加载全部区块 ----
    World world(500, false);
    LightEngine* engine = world.getLightEngine();
    ASSERT_NE(engine, nullptr);

    std::vector<ChunkCoord> allCoords;
    const int poolSize = static_cast<int>(dumpChunks.size()) * TILE_COUNT;
    allCoords.reserve(poolSize);

    std::cout << "Loading " << dumpChunks.size() << " dump chunks x "
              << TILE_COUNT << " tiles = " << poolSize << " total...\n";

    for (int ty = 0; ty < TILES_PER_SIDE; ++ty) {
        for (int tx = 0; tx < TILES_PER_SIDE; ++tx) {
            int ox = tx * TILE_SPACING;
            int oz = ty * TILE_SPACING;
            for (const auto& tc : dumpChunks) {
                loadChunkAtOffset(&world, tc, ox, oz);
                int cx = tc.chunkX + ox, cz = tc.chunkZ + oz;
                ensureNeighbours(&world, cx, cz);
                allCoords.push_back({cx, cz});
            }
        }
    }

    std::cout << "Pool ready: " << allCoords.size()
              << " chunks, ~" << allCoords.size() / 9
              << " per 9-color bucket\n";

    // ---- benchmark lambda (只计时 lightChunkBatch) ----
    using Clock = std::chrono::high_resolution_clock;
    auto runBench = [&](int iters,
                        scheduler::ServiceScheduler* sched) -> double {
        double totalMs = 0;
        for (int i = 0; i < iters; ++i) {
            resetLightFlags(&world, allCoords);
            auto t0 = Clock::now();
            engine->lightChunkBatch(&world, allCoords.data(),
                                     static_cast<int>(allCoords.size()),
                                     sched);
            auto t1 = Clock::now();
            totalMs += std::chrono::duration<double, std::milli>(
                           t1 - t0).count();
        }
        return totalMs / iters;
    };

    // ---- 串行 ----
    runBench(WARMUP_ITERS, nullptr);
    double serialMs = runBench(MEASURE_ITERS, nullptr);

    // ---- 并行 ----
    unsigned int nWorkers = std::thread::hardware_concurrency();
    if (nWorkers < 2) nWorkers = 2;
    scheduler::ServiceScheduler sched(nWorkers);
    sched.start();

    runBench(WARMUP_ITERS, &sched);
    double parallelMs = runBench(MEASURE_ITERS, &sched);
    sched.shutdown();

    // ---- 输出 ----
    double speedup     = serialMs / parallelMs;
    double serialCps   = poolSize / (serialMs * 1e-3);
    double parallelCps = poolSize / (parallelMs * 1e-3);

    std::cout << "\n========== Pipeline Throughput Benchmark ==========\n";
    std::cout << "  Pool:         " << poolSize << " chunks ("
              << dumpChunks.size() << " x " << TILE_COUNT << " tiles)\n";
    std::cout << "  Iters:        " << MEASURE_ITERS << "\n\n";
    std::cout << "  Serial:\n";
    std::cout << "    Avg time:   " << serialMs << " ms\n";
    std::cout << "    Throughput: " << serialCps << " chunks/s\n";
    std::cout << "    Per chunk:  " << (serialMs / poolSize) << " ms\n\n";
    std::cout << "  Parallel (" << nWorkers << " workers):\n";
    std::cout << "    Avg time:   " << parallelMs << " ms\n";
    std::cout << "    Throughput: " << parallelCps << " chunks/s\n";
    std::cout << "    Per chunk:  " << (parallelMs / poolSize) << " ms\n\n";
    std::cout << "  Speedup:      " << speedup << "x\n";
    std::cout << "===================================================\n";
}

} // namespace test
} // namespace crust