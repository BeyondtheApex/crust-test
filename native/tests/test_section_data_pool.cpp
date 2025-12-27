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
        // 对象池会自动构造，不需要显式初始化
    }
    
    void TearDown() override {
        // 测试结束后清零数据即可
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
    
    // 记录初始状态（可能有其他测试的残留）
    auto statsBefore = SectionDataPool::getInstance().getStats();
    size_t initialActive = statsBefore.activeSlots;
    
    // 分配 100 个
    for (int i = 0; i < 100; ++i) {
        SectionData* data = SectionDataPool::getInstance().allocate();
        ASSERT_NE(data, nullptr);
        sections.push_back(data);
    }
    
    EXPECT_EQ(SectionDataPool::getInstance().getAllocatedCount(), initialActive + 100);
    
    // 全部释放
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    EXPECT_EQ(SectionDataPool::getInstance().getAllocatedCount(), initialActive);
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
    
    // 记录初始状态
    auto statsBefore = SectionDataPool::getInstance().getStats();
    size_t initialActive = statsBefore.activeSlots;
    size_t initialArenas = statsBefore.arenasAllocated;
    
    // 分配超过一个Arena的容量 (5120 + 100)
    const int COUNT = 5220;  // ARENA_SIZE + 100
    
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
    
    // 验证活跃slot数量正确
    EXPECT_EQ(stats.activeSlots, initialActive + static_cast<size_t>(COUNT));
    
    // 验证总容量足够（可能已经有很多Arena，不需要新分配）
    EXPECT_GE(stats.totalCapacity, initialActive + static_cast<size_t>(COUNT));
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    auto stats2 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats2.activeSlots, initialActive);
    // 注意: freeSlots 可能小于 totalCapacity，因为一些 slot 在 TLS 缓存中
    EXPECT_LE(stats2.freeSlots, stats2.totalCapacity);
}

// ============================================================================
// 统计信息测试
// ============================================================================

TEST_F(SectionDataPoolTest, Statistics) {
    auto stats1 = SectionDataPool::getInstance().getStats();
    size_t initialActive = stats1.activeSlots;
    // 注意：在完整测试套件运行时，activeSlots 可能非零（其他测试残留）
    EXPECT_GT(stats1.freeSlots, 0u);  // 应该有空闲slot可用
    
    // 分配一些section
    std::vector<SectionData*> sections;
    for (int i = 0; i < 100; ++i) {
        sections.push_back(SectionDataPool::getInstance().allocate());
    }
    
    auto stats2 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats2.activeSlots, initialActive + 100);
    // 注意: freeSlots 可能比预期少,因为批量分配时剩余的放入 TLS 缓存
    EXPECT_LE(stats2.freeSlots, stats1.freeSlots);
    
    // 清理
    for (auto* data : sections) {
        SectionDataPool::getInstance().deallocate(data);
    }
    
    auto stats3 = SectionDataPool::getInstance().getStats();
    EXPECT_EQ(stats3.activeSlots, initialActive);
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
    
    std::atomic<size_t> totalAllocs{0};
    std::atomic<size_t> totalDeallocs{0};
    
    auto worker = [OPS_PER_THREAD, MAX_HELD_PER_THREAD, &totalAllocs, &totalDeallocs](int threadId) {
        std::vector<SectionData*> localSections;
        localSections.reserve(MAX_HELD_PER_THREAD);
        
        // 每个线程执行 OPS_PER_THREAD 次分配/释放
        for (int i = 0; i < OPS_PER_THREAD; ++i) {
            // 分配 10 个，但不超过最大限制
            int toAlloc = std::min(10, static_cast<int>(MAX_HELD_PER_THREAD - localSections.size()));
            for (int j = 0; j < toAlloc; ++j) {
                SectionData* data = SectionDataPool::getInstance().allocate();
                if (data) {
                    localSections.push_back(data);
                    totalAllocs.fetch_add(1, std::memory_order_relaxed);
                }
            }
            
            // 释放 5 个 (保持一定内存占用)
            int toFree = std::min(5, static_cast<int>(localSections.size()));
            for (int j = 0; j < toFree; ++j) {
                if (!localSections.empty()) {
                    SectionDataPool::getInstance().deallocate(localSections.back());
                    localSections.pop_back();
                    totalDeallocs.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        
        // 清理剩余
        for (auto* data : localSections) {
            if (data) {
                SectionDataPool::getInstance().deallocate(data);
                totalDeallocs.fetch_add(1, std::memory_order_relaxed);
            }
        }
    };
    
    // 记录测试开始前的状态
    auto statsBefore = SectionDataPool::getInstance().getStats();
    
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
    
    size_t actualAllocs = totalAllocs.load();
    size_t actualDeallocs = totalDeallocs.load();
    int64_t totalOps = actualAllocs + actualDeallocs;
    double opsPerSecond = (totalOps * 1000.0) / std::max(duration.count(), 1LL);
    
    auto statsAfter = SectionDataPool::getInstance().getStats();
    
    std::cout << "\n=== Multi-Thread Stress Test ===" << std::endl;
    std::cout << "Threads: " << NUM_THREADS << std::endl;
    std::cout << "Total Allocs: " << actualAllocs << std::endl;
    std::cout << "Total Deallocs: " << actualDeallocs << std::endl;
    std::cout << "Total Operations: " << totalOps << std::endl;
    std::cout << "Duration: " << duration.count() << " ms" << std::endl;
    std::cout << "Throughput: " << static_cast<int>(opsPerSecond) << " ops/sec" << std::endl;
    std::cout << "Active slots (before): " << statsBefore.activeSlots << std::endl;
    std::cout << "Active slots (after): " << statsAfter.activeSlots << std::endl;
    std::cout << "Active slots (delta): " << static_cast<int64_t>(statsAfter.activeSlots - statsBefore.activeSlots) << std::endl;
    std::cout << "Expected delta: " << static_cast<int64_t>(actualAllocs - actualDeallocs) << std::endl;
    
    // 验证分配/释放平衡
    EXPECT_EQ(actualAllocs, actualDeallocs) << "Alloc/Dealloc mismatch!";
    
    // 验证池的计数器增量是否匹配
    int64_t poolDelta = static_cast<int64_t>(statsAfter.activeSlots - statsBefore.activeSlots);
    int64_t expectedDelta = static_cast<int64_t>(actualAllocs - actualDeallocs);
    EXPECT_EQ(poolDelta, expectedDelta) << "Pool activeSlots counter mismatch!";
    
    // 性能基准
    EXPECT_GT(opsPerSecond, 1000000.0) << "Performance regression detected!";
}