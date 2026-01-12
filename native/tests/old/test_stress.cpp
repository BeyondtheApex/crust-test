/**
 * 压力测试 - 大规模操作和性能测试
 */

#include <gtest/gtest.h>
#include "world/World.h"
#include "memory/MemoryPool.h"
#include <chrono>
#include <random>

using namespace crust;
using namespace std::chrono;

class StressTest : public ::testing::Test {
protected:
    World* world;
    
    void SetUp() override {
        WorldManager::getInstance().destroyAll();
        world = WorldManager::getInstance().createWorld(0, false);
    }
    
    void TearDown() override {
        WorldManager::getInstance().destroyAll();
    }
};

// 大量 Section 分配测试
TEST_F(StressTest, MassiveSectionAllocation) {
    const int COUNT = 1000;
    
    auto start = high_resolution_clock::now();
    
    for (int i = 0; i < COUNT; ++i) {
        int sx = i % 100;
        int sy = i / 100;
        int sz = 0;
        world->loadSection(sx, sy, sz);
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    
    EXPECT_EQ(world->getSectionCount(), COUNT);
    std::cout << "Allocated " << COUNT << " sections in " << duration << "ms\n";
}

// 高频方块读写测试
TEST_F(StressTest, HighFrequencyBlockAccess) {
    const int OPERATIONS = 100000;
    std::mt19937 rng(42);
    std::uniform_int_distribution<int> coordDist(-1000, 1000);
    std::uniform_int_distribution<uint16_t> blockDist(0, 1000);
    
    auto start = high_resolution_clock::now();
    
    for (int i = 0; i < OPERATIONS; ++i) {
        int x = coordDist(rng);
        int y = coordDist(rng);
        int z = coordDist(rng);
        uint16_t block = blockDist(rng);
        
        world->setBlock(x, y, z, block);
        uint16_t read = world->getBlock(x, y, z);
        EXPECT_EQ(read, block);
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    
    double opsPerSec = OPERATIONS * 1000.0 / duration;
    std::cout << "Performed " << OPERATIONS << " block ops in " << duration << "ms\n";
    std::cout << "Throughput: " << opsPerSec << " ops/sec\n";
}

// 批量操作测试
TEST_F(StressTest, BulkBlockOperations) {
    const int COUNT = 10000;
    std::vector<int64_t> positions(COUNT);
    std::vector<uint16_t> blocks(COUNT);
    std::vector<uint16_t> results(COUNT);
    
    // 准备数据
    for (int i = 0; i < COUNT; ++i) {
        int x = i % 100;
        int y = (i / 100) % 100;
        int z = i / 10000;
        // 打包坐标
        uint64_t ux = static_cast<uint64_t>(x + (1 << 20));
        uint64_t uy = static_cast<uint64_t>(y + (1 << 21));
        uint64_t uz = static_cast<uint64_t>(z + (1 << 20));
        positions[i] = static_cast<int64_t>((ux << 43) | (uy << 21) | uz);
        blocks[i] = static_cast<uint16_t>(i % 1000);
    }
    
    auto start = high_resolution_clock::now();
    
    world->setBlocksBulk(positions.data(), blocks.data(), COUNT);
    world->getBlocksBulk(positions.data(), COUNT, results.data());
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<microseconds>(end - start).count();
    
    // 验证
    for (int i = 0; i < COUNT; ++i) {
        EXPECT_EQ(results[i], blocks[i]);
    }
    
    std::cout << "Bulk " << COUNT << " blocks in " << duration << "us\n";
}

// 内存池效率测试
TEST_F(StressTest, MemoryPoolEfficiency) {
    SectionPool pool(64);
    const int CYCLES = 1000;
    
    std::vector<Section*> sections;
    sections.reserve(100);
    
    auto start = high_resolution_clock::now();
    
    for (int cycle = 0; cycle < CYCLES; ++cycle) {
        // 分配
        for (int i = 0; i < 100; ++i) {
            sections.push_back(pool.allocate());
        }
        
        // 回收
        for (Section* s : sections) {
            pool.release(s);
        }
        sections.clear();
    }
    
    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    
    std::cout << "Pool: " << CYCLES * 100 * 2 << " alloc/free in " << duration << "ms\n";
    std::cout << "Free count: " << pool.getFreeCount() << "\n";
}

// 去重效率测试
TEST_F(StressTest, DeduplicationEfficiency) {
    SectionPool pool(64);
    
    // 创建多个相同内容的 Section
    std::vector<Section*> sections;
    for (int i = 0; i < 100; ++i) {
        Section* s = pool.allocate();
        s->fill(42);  // 全部填充相同内容
        sections.push_back(pool.deduplicate(s));
    }
    
    // 所有 Section 应该指向同一个
    Section* first = sections[0];
    for (Section* s : sections) {
        EXPECT_EQ(s, first);
    }
    
    size_t deduped = pool.getDeduplicatedCount();
    std::cout << "Deduplicated: " << deduped << " sections\n";
    EXPECT_EQ(deduped, 99);  // 第一个不算去重
}
