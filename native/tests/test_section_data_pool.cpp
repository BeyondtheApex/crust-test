/**
 * SectionDataPool 性能测试
 * 
 * 对比对象池前后的性能和内存碎片化
 */

#include <gtest/gtest.h>
#include "memory/SectionDataPool.h"

#include <chrono>
#include <vector>
#include <random>
#include <thread>

using namespace crust;

class SectionDataPoolTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 初始化对象池
        SectionDataPool::getInstance().initialize();
    }
    
    void TearDown() override {
        // 清理对象池
        SectionDataPool::getInstance().cleanup();
    }
};

// ============================================================================
// 基础功能测试
// ============================================================================

TEST_F(SectionDataPoolTest, SingleAllocation) {
    SectionData* data = SectionDataPool::getInstance().allocate();
    ASSERT_NE(data, nullptr);
    
    // 验证对齐
    EXPECT_EQ(reinterpret_cast<uintptr_t>(data) % 128, 0);
    
    SectionDataPool::getInstance().deallocate(data);
}

TEST_F(SectionDataPoolTest, MultipleAllocations) {
    std::vector<SectionData*> sections;
    
    // 分配 100 个
    for (int i = 0; i < 100; ++i) {
        SectionData* data = SectionDataPool::getInstance().allocate();
        ASSERT_NE(data, nullptr);
        sections.push_back(data);
    }
    
    EXPECT_EQ(SectionDataPool::getInstance().getAllocatedCount(), 100);
    
    // 全部释放
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    EXPECT_EQ(SectionDataPool::getInstance().getAllocatedCount(), 0);
}

TEST_F(SectionDataPoolTest, ReuseAfterFree) {
    SectionData* first = SectionDataPool::getInstance().allocate();
    void* firstAddr = first;
    
    SectionDataPool::getInstance().deallocate(first);
    
    SectionData* second = SectionDataPool::getInstance().allocate();
    void* secondAddr = second;
    
    // 应该复用相同的slot
    EXPECT_EQ(firstAddr, secondAddr);
    
    SectionDataPool::getInstance().deallocate(second);
}

// ============================================================================
// 性能测试
// ============================================================================

TEST_F(SectionDataPoolTest, Performance_AllocationSpeed) {
    const int COUNT = 10000;
    std::vector<SectionData*> sections;
    sections.reserve(COUNT);
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < COUNT; ++i) {
        sections.push_back(SectionDataPool::getInstance().allocate());
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "Allocated " << COUNT << " sections in " << duration.count() << " μs\n";
    std::cout << "Average: " << (duration.count() / (double)COUNT) << " μs per allocation\n";
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    // 性能要求: 平均分配时间 < 1μs
    EXPECT_LT(duration.count() / (double)COUNT, 1.0);
}

TEST_F(SectionDataPoolTest, Performance_DeallocationSpeed) {
    const int COUNT = 10000;
    std::vector<SectionData*> sections;
    
    // 先分配
    for (int i = 0; i < COUNT; ++i) {
        sections.push_back(SectionDataPool::getInstance().allocate());
    }
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "Deallocated " << COUNT << " sections in " << duration.count() << " μs\n";
    std::cout << "Average: " << (duration.count() / (double)COUNT) << " μs per deallocation\n";
    
    // 性能要求: 平均释放时间 < 0.5μs
    EXPECT_LT(duration.count() / (double)COUNT, 0.5);
}

TEST_F(SectionDataPoolTest, Performance_AllocDeallocMixed) {
    const int ITERATIONS = 1000;
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<> dis(0, 1);
    
    std::vector<SectionData*> sections;
    
    auto start = std::chrono::high_resolution_clock::now();
    
    for (int i = 0; i < ITERATIONS; ++i) {
        if (dis(gen) == 0 || sections.empty()) {
            // 分配
            sections.push_back(SectionDataPool::getInstance().allocate());
        } else {
            // 释放
            size_t idx = gen() % sections.size();
            SectionDataPool::getInstance().deallocate(sections[idx]);
            sections.erase(sections.begin() + idx);
        }
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(end - start);
    
    std::cout << "Mixed " << ITERATIONS << " operations in " << duration.count() << " μs\n";
    std::cout << "Remaining sections: " << sections.size() << "\n";
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
}

// ============================================================================
// Arena 扩展测试
// ============================================================================

TEST_F(SectionDataPoolTest, ArenaExpansion) {
    std::vector<SectionData*> sections;
    
    // 分配超过一个Arena的容量 (5120 + 100)
    const int COUNT = SectionDataPool::SLOTS_PER_ARENA + 100;
    
    for (int i = 0; i < COUNT; ++i) {
        sections.push_back(SectionDataPool::getInstance().allocate());
    }
    
    auto stats = SectionDataPool::getInstance().getStats();
    
    std::cout << "=== Pool Stats after " << COUNT << " allocations ===\n";
    std::cout << "Arenas allocated: " << stats.arenasAllocated << "\n";
    std::cout << "Total capacity: " << stats.totalCapacity << " slots\n";
    std::cout << "Active slots: " << stats.activeSlots << "\n";
    std::cout << "Free slots: " << stats.freeSlots << "\n";
    std::cout << "Memory used: " << (stats.memoryUsed / 1024.0 / 1024.0) << " MB\n";
    std::cout << "Fragmentation: " << (stats.fragmentation * 100.0) << "%\n";
    
    // 应该分配了至少2个Arena
    EXPECT_GE(stats.arenasAllocated, 2);
    EXPECT_EQ(stats.activeSlots, COUNT);
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    auto stats2 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats2.activeSlots, 0);
    // 注意: freeSlots 可能小于 totalCapacity，因为一些 slot 在 TLS 缓存中
    EXPECT_LE(stats2.freeSlots, stats2.totalCapacity);
    EXPECT_GE(stats2.freeSlots + 64, stats2.totalCapacity);  // 最多 64 个在 TLS
}

// ============================================================================
// 统计信息测试
// ============================================================================

TEST_F(SectionDataPoolTest, Statistics) {
    auto stats1 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats1.activeSlots, 0);
    EXPECT_GT(stats1.freeSlots, 0);  // 初始化时预分配了1个Arena
    
    // 分配一些section
    std::vector<SectionData*> sections;
    for (int i = 0; i < 100; ++i) {
        sections.push_back(SectionDataPool::getInstance().allocate());
    }
    
    auto stats2 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats2.activeSlots, 100);
    // 注意: freeSlots 可能比预期少,因为批量分配时剩余的放入 TLS 缓存
    EXPECT_LE(stats2.freeSlots, stats1.freeSlots - 100);
    EXPECT_GE(stats2.freeSlots + 64, stats1.freeSlots - 100);  // 误差不超过 64
    
    // 计算碎片化率
    double expectedFragmentation = (double)stats2.freeSlots / stats2.totalCapacity;
    EXPECT_NEAR(stats2.fragmentation, expectedFragmentation, 0.001);
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
}

// ============================================================================
// 内存对齐测试
// ============================================================================

TEST_F(SectionDataPoolTest, Alignment) {
    std::vector<SectionData*> sections;
    
    // 分配多个section,验证全部128字节对齐
    for (int i = 0; i < 100; ++i) {
        SectionData* data = SectionDataPool::getInstance().allocate();
        ASSERT_NE(data, nullptr);
        
        uintptr_t addr = reinterpret_cast<uintptr_t>(data);
        EXPECT_EQ(addr % 128, 0) << "Section " << i << " not 128-byte aligned";
        
        sections.push_back(data);
    }
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
}
// ============================================================================
// 多线程压力测试 (验证 TLS Cache 性能)
// ============================================================================

TEST_F(SectionDataPoolTest, MultiThreadedStressTest) {
    constexpr int NUM_THREADS = 16;
    constexpr int OPS_PER_THREAD = 10000;
    constexpr int MAX_HELD_PER_THREAD = 100;  // 限制每个线程最多持有的 SectionData 数量
    
    auto worker = [OPS_PER_THREAD, MAX_HELD_PER_THREAD](int threadId) {
        std::vector<SectionData*> localSections;
        localSections.reserve(MAX_HELD_PER_THREAD);
        
        // 每个线程执行 OPS_PER_THREAD 次分配/释放
        for (int i = 0; i < OPS_PER_THREAD; ++i) {
            // 分配 10 个，但不超过最大限制
            for (int j = 0; j < 10 && localSections.size() < MAX_HELD_PER_THREAD; ++j) {
                localSections.push_back(SectionDataPool::getInstance().allocate());
            }
            
            // 释放 5 个 (保持一定内存占用)
            for (int j = 0; j < 5 && !localSections.empty(); ++j) {
                SectionDataPool::getInstance().deallocate(localSections.back());
                localSections.pop_back();
            }
        }
        
        // 清理剩余
        for (auto* data : localSections) {
            SectionDataPool::getInstance().deallocate(data);
        }
    };
    
    auto startTime = std::chrono::high_resolution_clock::now();
    
    // 启动多个线程
    std::vector<std::thread> threads;
    for (int i = 0; i < NUM_THREADS; ++i) {
        threads.emplace_back(worker, i);
    }
    
    // 等待所有线程完成
    for (auto& thread : threads) {
        thread.join();
    }
    
    auto endTime = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime);
    
    // 计算总操作数和 OPS
    int64_t totalOps = NUM_THREADS * OPS_PER_THREAD * 15;  // 每次循环 10 次分配 + 5 次释放
    double opsPerSecond = (totalOps * 1000.0) / duration.count();
    
    std::cout << "\n=== Multi-Thread Stress Test ===" << std::endl;
    std::cout << "Threads: " << NUM_THREADS << std::endl;
    std::cout << "Operations: " << totalOps << std::endl;
    std::cout << "Duration: " << duration.count() << " ms" << std::endl;
    std::cout << "Throughput: " << static_cast<int>(opsPerSecond) << " ops/sec" << std::endl;
    std::cout << "Avg latency: " << (duration.count() * 1000000.0 / totalOps) << " ns/op" << std::endl;
    
    // 验证最终状态
    auto stats = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats.activeSlots, 0) << "Memory leak detected!";
    
    // 性能基准: 至少 100 万 ops/sec (原子操作应该非常快)
    EXPECT_GT(opsPerSecond, 1000000.0) << "Performance regression detected!";
}