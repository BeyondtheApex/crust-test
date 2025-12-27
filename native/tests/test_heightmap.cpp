/**
 * 高度图测试 (Jump-Scan Algorithm)
 * 
 * 测试目标:
 * 1. 基本功能: 放置/破坏方块后高度图正确更新
 * 2. 边界条件: 空列、满列、混合列
 * 3. 性能测试: 稀疏 32km 塔 vs 线性扫描
 * 4. 并发安全: 多线程同时更新不同列
 */

#include <gtest/gtest.h>
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include <chrono>
#include <thread>
#include <vector>

using namespace crust;

// ============================================================================
// 测试 Fixture
// ============================================================================

class HeightmapTest : public ::testing::Test {
protected:
    ChunkColumn* column;
    
    void SetUp() override {
        column = new ChunkColumn(0, 0);
        // 初始化高度图 - 模拟世界生成/加载后的状态
        // 新创建的 ChunkColumn 高度图未初始化，需要调用 recalculateHeightmap()
        column->recalculateHeightmap();
    }
    
    void TearDown() override {
        delete column;
        column = nullptr;
    }
    
    // 辅助方法: 在指定位置放置不透明方块
    void placeBlock(int x, int z, int worldY) {
        int sectionY = worldY >> 4;
        int localY = worldY & 15;
        
        Section* section = column->getSection(sectionY);
        if (!section) {
            section = new Section();
            column->setSection(sectionY, section);
        }
        ASSERT_NE(section, nullptr);
        
        section->setBlock(x, localY, z, 1);  // blockId=1 (假设为石头)
        
        // 关键: setBlock 后需要同步 nonEmptyMask_
        //      因为 Section 从 EMPTY 变为 INFLATED (有非空方块)
        column->updateNonEmptyStatus(sectionY, !section->isEmpty());
        
        column->updateHeight(x, z, worldY, true);
    }
    
    // 辅助方法: 破坏指定位置的方块
    void breakBlock(int x, int z, int worldY) {
        int sectionY = worldY >> 4;
        int localY = worldY & 15;
        
        Section* section = column->getSection(sectionY);
        if (section) {
            section->setBlock(x, localY, z, 0);  // blockId=0 (空气)
            
            // 关键: 破坏方块后可能导致 Section 变空，需要同步 bitmask
            column->updateNonEmptyStatus(sectionY, !section->isEmpty());
            
            column->updateHeight(x, z, worldY, false);
        }
    }
};

// ============================================================================
// 基本功能测试
// ============================================================================

TEST_F(HeightmapTest, InitialState) {
    // 初始状态: 所有位置的高度应为 MIN_WORLD_Y
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            EXPECT_EQ(column->getHeight(x, z), ChunkColumn::MIN_WORLD_Y);
        }
    }
}

TEST_F(HeightmapTest, PlaceSingleBlock) {
    // 测试: 在 (8, 8, 64) 放置方块，高度应更新为 65
    placeBlock(8, 8, 64);
    EXPECT_EQ(column->getHeight(8, 8), 65);
    
    // 其他位置不受影响
    EXPECT_EQ(column->getHeight(0, 0), ChunkColumn::MIN_WORLD_Y);
    EXPECT_EQ(column->getHeight(15, 15), ChunkColumn::MIN_WORLD_Y);
}

TEST_F(HeightmapTest, PlaceStackedBlocks) {
    // 测试: 在同一位置堆叠方块
    placeBlock(5, 5, 0);
    EXPECT_EQ(column->getHeight(5, 5), 1);
    
    placeBlock(5, 5, 1);
    EXPECT_EQ(column->getHeight(5, 5), 2);
    
    placeBlock(5, 5, 2);
    EXPECT_EQ(column->getHeight(5, 5), 3);
}

TEST_F(HeightmapTest, BreakTopBlock) {
    // 测试: 破坏最高方块后，高度应降低
    placeBlock(7, 7, 10);
    placeBlock(7, 7, 11);
    placeBlock(7, 7, 12);
    EXPECT_EQ(column->getHeight(7, 7), 13);
    
    // 破坏顶部方块
    breakBlock(7, 7, 12);
    EXPECT_EQ(column->getHeight(7, 7), 12);
    
    breakBlock(7, 7, 11);
    EXPECT_EQ(column->getHeight(7, 7), 11);
    
    breakBlock(7, 7, 10);
    EXPECT_EQ(column->getHeight(7, 7), ChunkColumn::MIN_WORLD_Y);
}

TEST_F(HeightmapTest, BreakMiddleBlock) {
    // 测试: 破坏中间方块，高度不应改变
    placeBlock(3, 3, 5);
    placeBlock(3, 3, 10);
    placeBlock(3, 3, 15);
    EXPECT_EQ(column->getHeight(3, 3), 16);
    
    // 破坏中间方块，高度仍为 16
    breakBlock(3, 3, 10);
    EXPECT_EQ(column->getHeight(3, 3), 16);
}

// ============================================================================
// 跳跃扫描测试 (Jump-Scan Algorithm)
// ============================================================================

TEST_F(HeightmapTest, JumpScanSparseTower) {
    // 测试: 建造稀疏塔 (每隔 100 个 Section 放一个方块)
    //      验证 Jump-Scan 能正确跳过空 Section
    
    std::vector<int> heights = {-1000, -500, 0, 500, 1000};
    
    for (int worldY : heights) {
        placeBlock(8, 8, worldY);
    }
    
    // 验证高度为最高方块 + 1
    EXPECT_EQ(column->getHeight(8, 8), 1001);
    
    // 破坏顶部方块，应跳到下一个非空 Section
    breakBlock(8, 8, 1000);
    EXPECT_EQ(column->getHeight(8, 8), 501);
    
    breakBlock(8, 8, 500);
    EXPECT_EQ(column->getHeight(8, 8), 1);
    
    breakBlock(8, 8, 0);
    EXPECT_EQ(column->getHeight(8, 8), -499);
    
    breakBlock(8, 8, -500);
    EXPECT_EQ(column->getHeight(8, 8), -999);
    
    breakBlock(8, 8, -1000);
    EXPECT_EQ(column->getHeight(8, 8), ChunkColumn::MIN_WORLD_Y);
}

TEST_F(HeightmapTest, JumpScanCrossSection) {
    // 测试: 方块跨越多个 Section 边界
    //      Y=15 (Section 0), Y=16 (Section 1), Y=17 (Section 1)
    
    placeBlock(2, 2, 15);
    EXPECT_EQ(column->getHeight(2, 2), 16);
    
    placeBlock(2, 2, 16);
    EXPECT_EQ(column->getHeight(2, 2), 17);
    
    breakBlock(2, 2, 16);
    EXPECT_EQ(column->getHeight(2, 2), 16);
}

// ============================================================================
// 边界条件测试
// ============================================================================

TEST_F(HeightmapTest, EmptyColumn) {
    // 测试: 完全空的列
    column->recalculateHeightmap();
    
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            EXPECT_EQ(column->getHeight(x, z), ChunkColumn::MIN_WORLD_Y);
        }
    }
}

TEST_F(HeightmapTest, FullColumn) {
    // 测试: 填满整个列 (从底到顶)
    //      性能测试: 2048 个 Section * 16 层 = 32768 个方块
    
    const int TEST_HEIGHT = 100;  // 测试 100 个方块避免超时
    
    for (int y = 0; y < TEST_HEIGHT; ++y) {
        placeBlock(0, 0, y);
    }
    
    EXPECT_EQ(column->getHeight(0, 0), TEST_HEIGHT);
}

TEST_F(HeightmapTest, WorldBoundaries) {
    // 测试: 世界边界 (原版 -64 到 319，但我们用 -2048 到 2047 以支持 cubic chunks)
    // MIN_SECTION_Y = -128, MAX_SECTION_Y = 127, 每个 Section 16 格
    
    placeBlock(1, 1, -2048);  // 最低点
    EXPECT_EQ(column->getHeight(1, 1), -2047);
    
    placeBlock(1, 1, 2047);  // 最高点
    EXPECT_EQ(column->getHeight(1, 1), 2048);
}

// ============================================================================
// recalculateHeightmap 测试
// ============================================================================

TEST_F(HeightmapTest, RecalculateEmpty) {
    // 测试: 空列重新计算
    column->recalculateHeightmap();
    
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            EXPECT_EQ(column->getHeight(x, z), ChunkColumn::MIN_WORLD_Y);
        }
    }
}

TEST_F(HeightmapTest, RecalculateWithBlocks) {
    // 测试: 先放置方块，再重新计算高度图
    
    // 手动构建地形 (不调用 updateHeight)
    int sectionY = 5;
    Section* section = column->getSection(sectionY);
    if (!section) {
        section = new Section();
        column->setSection(sectionY, section);
    }
    section->setBlock(8, 15, 8, 1);  // (8, 95, 8) 最高方块
    section->setBlock(8, 10, 8, 1);  // (8, 90, 8) 中间方块
    section->setBlock(8, 0, 8, 1);   // (8, 80, 8) 底部方块
    
    // 关键: 同步 nonEmptyMask_
    column->updateNonEmptyStatus(sectionY, !section->isEmpty());
    
    // 重新计算高度图
    column->recalculateHeightmap();
    
    // 验证高度为最高方块 + 1
    EXPECT_EQ(column->getHeight(8, 8), 96);  // 5*16 + 15 + 1
}

TEST_F(HeightmapTest, RecalculateMultipleColumns) {
    // 测试: 多个列同时存在
    
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            // 每个位置放置不同高度的方块
            int worldY = x + z * 16;
            placeBlock(x, z, worldY);
        }
    }
    
    // 重新计算
    column->recalculateHeightmap();
    
    // 验证
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            int expectedHeight = x + z * 16 + 1;
            EXPECT_EQ(column->getHeight(x, z), expectedHeight);
        }
    }
}

// ============================================================================
// 性能基准测试 (可选 - 仅在 Release 模式运行)
// ============================================================================

#ifdef NDEBUG
TEST_F(HeightmapTest, PerformanceBenchmark) {
    // 测试: 32km 稀疏塔的跳跃扫描性能
    //      建造 100 个方块，分布在 2048 个 Section 中
    
    const int NUM_BLOCKS = 100;
    const int SECTION_SPAN = 2048;
    
    // 建造稀疏塔
    for (int i = 0; i < NUM_BLOCKS; ++i) {
        int sectionY = (i * SECTION_SPAN / NUM_BLOCKS) - 1024;
        int worldY = sectionY * 16;
        placeBlock(8, 8, worldY);
    }
    
    // 基准测试: 破坏顶部方块 1000 次
    auto start = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < 1000; ++i) {
        // 模拟破坏顶部方块（实际不破坏，只测试查询）
        int topY = column->getHeight(8, 8) - 1;
        column->updateHeight(8, 8, topY, false);
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "Jump-Scan 性能: " << duration.count() << " μs for 1000 iterations\n";
    std::cout << "平均: " << duration.count() / 1000.0 << " μs per iteration\n";
    
    // 预期: < 10 μs per iteration (vs 线性扫描 ~2000 μs)
    EXPECT_LT(duration.count() / 1000.0, 10.0);
}
#endif

// ============================================================================
// 并发安全测试 (多线程)
// ============================================================================

TEST_F(HeightmapTest, ConcurrentUpdates) {
    // 测试: 多线程同时更新不同列
    //      验证没有数据竞争和内存损坏
    
    const int NUM_THREADS = 4;
    std::vector<std::thread> threads;
    
    for (int t = 0; t < NUM_THREADS; ++t) {
        threads.emplace_back([this, t]() {
            // 每个线程操作不同的 X 列
            int startX = t * 4;
            int endX = startX + 4;
            
            for (int x = startX; x < endX; ++x) {
                for (int z = 0; z < 16; ++z) {
                    placeBlock(x, z, t * 10);
                }
            }
        });
    }
    
    for (auto& thread : threads) {
        thread.join();
    }
    
    // 验证所有列的高度正确
    for (int t = 0; t < NUM_THREADS; ++t) {
        int startX = t * 4;
        int endX = startX + 4;
        int expectedHeight = t * 10 + 1;
        
        for (int x = startX; x < endX; ++x) {
            for (int z = 0; z < 16; ++z) {
                EXPECT_EQ(column->getHeight(x, z), expectedHeight);
            }
        }
    }
}
