/**
 * 压力测试 - 测试系统在高负载下的行为
 */

#include <gtest/gtest.h>
#include "world/World.h"
#include "memory/GlobalStats.h"
#include <chrono>
#include <thread>
#include <random>

using namespace crust;

class StressTest : public ::testing::Test {
protected:
    void SetUp() override {
        GlobalStats::getInstance().reset();
    }
};

// ============================================================================
// Section 大量创建/销毁
// ============================================================================

TEST_F(StressTest, MassiveSectionCreation) {
    {
        World world(0, true);
        
        auto start = std::chrono::high_resolution_clock::now();
        
        // 创建 10000 个 Section
        for (int x = 0; x < 100; ++x) {
            for (int z = 0; z < 100; ++z) {
                world.getOrCreateSection(x, 0, z);
            }
        }
        
        auto end = std::chrono::high_resolution_clock::now();
        auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
        
        EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 10000);
        EXPECT_EQ(world.getSectionCount(), 10000);
        
        std::cout << "Created 10000 sections in " << duration.count() << " ms\n";
        
        // unloadSection 只释放 SectionData，不删除 Section 句柄
        auto startDeflate = std::chrono::high_resolution_clock::now();
        for (int x = 0; x < 100; ++x) {
            for (int z = 0; z < 100; ++z) {
                world.unloadSection(x, 0, z);
            }
        }
        auto endDeflate = std::chrono::high_resolution_clock::now();
        auto deflateDuration = std::chrono::duration_cast<std::chrono::milliseconds>(endDeflate - startDeflate);
        
        // Section 句柄仍然存在
        EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 10000);
        std::cout << "Deflated 10000 sections in " << deflateDuration.count() << " ms\n";
        
        // 使用 unloadChunk 删除 Section 句柄
        auto startCleanup = std::chrono::high_resolution_clock::now();
        for (int x = 0; x < 100; ++x) {
            for (int z = 0; z < 100; ++z) {
                world.unloadChunk(x, z);
            }
        }
        auto endCleanup = std::chrono::high_resolution_clock::now();
        auto cleanupDuration = std::chrono::duration_cast<std::chrono::milliseconds>(endCleanup - startCleanup);
        
        EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
        std::cout << "Cleaned 10000 sections in " << cleanupDuration.count() << " ms\n";
    }
    // World 析构时也会清理
    EXPECT_EQ(GlobalStats::getInstance().getTotalSectionsAllocated(), 0);
}

// ============================================================================
// 方块大量写入
// ============================================================================

TEST_F(StressTest, MassiveBlockWrites) {
    World world(0, true);
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // 写入 100万个方块
    for (int i = 0; i < 1000000; ++i) {
        int x = i % 100;
        int y = (i / 100) % 100;
        int z = (i / 10000) % 100;
        world.setBlock(x, y, z, (i % 10) + 1);
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    
    std::cout << "Wrote 1M blocks in " << duration.count() << " ms ("
              << (1000000.0 / duration.count()) << " blocks/ms)\n";
    
    // 验证数据正确性
    EXPECT_EQ(world.getBlock(0, 0, 0), 1);
    EXPECT_EQ(world.getBlock(99, 99, 99), (999999 % 10) + 1);
}

// ============================================================================
// inflate/deflate 循环
// ============================================================================

TEST_F(StressTest, InflateDeflateCycle) {
    World world(0, true);
    
    // 创建 100 个 Section
    for (int i = 0; i < 100; ++i) {
        world.getOrCreateSection(i, 0, 0);
    }
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // 每个 Section 进行 10 次 inflate/deflate 循环
    for (int cycle = 0; cycle < 10; ++cycle) {
        for (int i = 0; i < 100; ++i) {
            Section* section = world.getSection(i, 0, 0);
            
            // Inflate (通过写入不同于当前状态的值)
            // EMPTY/UNIFORM(0) → 写入1触发inflate
            // UNIFORM(1) → 写入2触发inflate
            uint16_t currentBlock = section->getBlock(0, 0, 0);
            uint16_t newBlock = (currentBlock == 0) ? 1 : (currentBlock + 1);
            section->setBlock(0, 0, 0, newBlock);
            EXPECT_EQ(section->getState(), SectionState::INFLATED);
            
            // 填充全1
            for (int x = 0; x < 16; ++x) {
                for (int y = 0; y < 16; ++y) {
                    for (int z = 0; z < 16; ++z) {
                        section->setBlock(x, y, z, 1);
                    }
                }
            }
            
            // Deflate 到 UNIFORM
            section->deflate();
            EXPECT_EQ(section->getState(), SectionState::UNIFORM);
        }
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    
    EXPECT_EQ(GlobalStats::getInstance().getTotalInflates(), 1000);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 1000);
    
    std::cout << "1000 inflate/deflate cycles in " << duration.count() << " ms\n";
}

// ============================================================================
// 内存效率测试
// ============================================================================

TEST_F(StressTest, MemoryEfficiency) {
    World world(0, true);
    
    // 创建 1000 个 EMPTY Section（在同一个 Column 中，垂直分布）
    for (int i = 0; i < 1000; ++i) {
        world.getOrCreateSection(0, i - 500, 0);  // Y: -500 到 499
    }
    
    size_t emptyMem = world.getEstimatedMemoryUsage();
    std::cout << "1000 EMPTY sections: " << emptyMem << " bytes ("
              << (emptyMem / 1000) << " bytes/section)\n";
    // 注：1 个 ChunkColumn (~540B) + 1000 个 Section 句柄 (32B each)
    // = 540 + 32000 = 32540B ≈ 33B/section
    EXPECT_LT(emptyMem, 1000 * 50);  // <50 bytes/section
    
    // 创建 1000 个 UNIFORM Section（在同一个 Column 中）
    World world2(1, true);
    for (int i = 0; i < 1000; ++i) {
        Section* section = world2.getOrCreateSection(0, i - 500, 0);
        section->fill(1);
    }
    
    size_t uniformMem = world2.getEstimatedMemoryUsage();
    std::cout << "1000 UNIFORM sections: " << uniformMem << " bytes ("
              << (uniformMem / 1000) << " bytes/section)\n";
    // UNIFORM Section 与 EMPTY 类似，主要是 Column + Section 句柄
    EXPECT_LT(uniformMem, 1000 * 50);  // <50 bytes/section
    
    // 创建 100 个 INFLATED Section
    World world3(2, true);
    for (int i = 0; i < 100; ++i) {
        world3.setBlock(i * 16, 0, 0, 1);  // 触发 inflate
    }
    
    size_t inflatedMem = world3.getEstimatedMemoryUsage();
    std::cout << "100 INFLATED sections: " << inflatedMem << " bytes ("
              << (inflatedMem / 100) << " bytes/section)\n";
    EXPECT_GT(inflatedMem, 100 * 8000);  // 应该 >8KB/section
}

// ============================================================================
// 随机操作混合
// ============================================================================

TEST_F(StressTest, RandomOperationsMix) {
    World world(0, false);  // 服务端 (有 DirtyTracker)
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> coordDist(-50, 50);
    std::uniform_int_distribution<int> blockDist(0, 10);
    std::uniform_int_distribution<int> opDist(0, 9);
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // 100000 次随机操作
    for (int i = 0; i < 100000; ++i) {
        int op = opDist(rng);
        int x = coordDist(rng);
        int y = coordDist(rng) & 0x1F;  // 限制在 0-31
        int z = coordDist(rng);
        
        if (op < 7) {
            // 70% 概率: setBlock
            uint16_t blockId = blockDist(rng);
            world.setBlock(x, y, z, blockId);
        } else if (op < 9) {
            // 20% 概率: getBlock
            world.getBlock(x, y, z);
        } else {
            // 10% 概率: 卸载 Section
            int sx = x >> 4;
            int sy = y >> 4;
            int sz = z >> 4;
            if (world.hasSection(sx, sy, sz)) {
                world.unloadSection(sx, sy, sz);
            }
        }
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    
    std::cout << "100K random operations in " << duration.count() << " ms\n";
    std::cout << "Final sections: " << world.getSectionCount() << "\n";
    std::cout << "Memory usage: " << world.getEstimatedMemoryUsage() << " bytes\n";
}

// ============================================================================
// 多线程压力测试 (简单版)
// ============================================================================

TEST_F(StressTest, MultiThreadedWrites) {
    World world(0, true);
    
    // 预创建 Section 避免竞态
    for (int x = 0; x < 10; ++x) {
        for (int z = 0; z < 10; ++z) {
            world.getOrCreateSection(x, 0, z);
        }
    }
    
    auto start = std::chrono::high_resolution_clock::now();
    
    // 4 个线程各写入 10000 个方块
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&world, t]() {
            for (int i = 0; i < 10000; ++i) {
                int x = (t * 40) + (i % 40);
                int y = (i / 40) % 16;
                int z = (i / 640) % 16;
                world.setBlock(x, y, z, t + 1);
            }
        });
    }
    
    for (auto& thread : threads) {
        thread.join();
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);
    
    std::cout << "4 threads wrote 40K blocks in " << duration.count() << " ms\n";
}

// ============================================================================
// Counter 精度压力测试
// ============================================================================

TEST_F(StressTest, CounterAccuracyStress) {
    World world(0, true);
    Section* section = world.getOrCreateSection(0, 0, 0);
    
    // 随机写入 10000 个方块
    std::mt19937 rng(54321);
    std::uniform_int_distribution<int> coordDist(0, 15);
    std::uniform_int_distribution<int> blockDist(0, 3);
    
    std::unordered_map<int64_t, uint16_t> blockMap;
    
    for (int i = 0; i < 10000; ++i) {
        int x = coordDist(rng);
        int y = coordDist(rng);
        int z = coordDist(rng);
        uint16_t blockId = blockDist(rng);
        
        int64_t key = (static_cast<int64_t>(x) << 8) | (static_cast<int64_t>(y) << 4) | z;
        blockMap[key] = blockId;
        
        section->setBlock(x, y, z, blockId);
    }
    
    // 手动计算预期 counter
    int expectedNonEmpty = 0;
    for (const auto& pair : blockMap) {
        if (pair.second != 0) {
            expectedNonEmpty++;
        }
    }
    
    EXPECT_EQ(section->getNonEmptyCount(), expectedNonEmpty);
    std::cout << "Counter accuracy verified after 10K random writes\n";
}

// ============================================================================
// Deflate 效率测试
// ============================================================================

TEST_F(StressTest, DeflateEfficiency) {
    World world(0, true);
    
    int successfulDeflates = 0;
    
    // 创建 1000 个 Section 并尝试 deflate
    for (int i = 0; i < 1000; ++i) {
        Section* section = world.getOrCreateSection(i, 0, 0);
        
        // 填充全1
        for (int x = 0; x < 16; ++x) {
            for (int y = 0; y < 16; ++y) {
                for (int z = 0; z < 16; ++z) {
                    section->setBlock(x, y, z, 1);
                }
            }
        }
        
        EXPECT_EQ(section->getState(), SectionState::INFLATED);
        
        // Deflate 到 UNIFORM
        section->deflate();
        
        if (section->getState() == SectionState::UNIFORM) {
            successfulDeflates++;
        }
    }
    
    EXPECT_EQ(successfulDeflates, 1000);
    EXPECT_EQ(GlobalStats::getInstance().getTotalDeflates(), 1000);
    
    std::cout << "Successfully deflated " << successfulDeflates << "/1000 sections\n";
}
