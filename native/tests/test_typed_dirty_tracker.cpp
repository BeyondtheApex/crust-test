/**
 * TypedDirtyTracker 单元测试
 */

#include <gtest/gtest.h>
#include "sync/TypedDirtyTracker.h"
#include "crust_core.h"
#include <thread>
#include <vector>
#include <atomic>

using namespace crust;

class TypedDirtyTrackerTest : public ::testing::Test {
protected:
    TypedDirtyTracker tracker;
};

// ============================================================================
// 基本功能测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, InitiallyEmpty) {
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 0);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 0);
    EXPECT_EQ(tracker.getTotalDirtyCount(), 0);
}

TEST_F(TypedDirtyTrackerTest, MarkDirtyPersistence) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_FALSE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3));
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 1);
}

TEST_F(TypedDirtyTrackerTest, MarkDirtyLightAffected) {
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 4, 5, 6);
    
    // 默认触发器：LIGHT_AFFECTED 会自动触发 PERSISTENCE
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 4, 5, 6));
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 4, 5, 6));
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 1);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 1);
}

TEST_F(TypedDirtyTrackerTest, MarkBothTypes) {
    // 同一个位置可以同时标记多种类型
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3);
    
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3));
    EXPECT_TRUE(tracker.isAnyDirty(packSectionPos(1, 2, 3)));
    EXPECT_EQ(tracker.getTotalDirtyCount(), 2);
}

TEST_F(TypedDirtyTrackerTest, MarkCleanSingleType) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3);
    
    // 只清除一种类型
    tracker.markClean(DirtyType::PERSISTENCE, 1, 2, 3);
    
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3));
}

TEST_F(TypedDirtyTrackerTest, MarkCleanAll) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3);
    
    // 清除所有类型
    tracker.markCleanAll(packSectionPos(1, 2, 3));
    
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_FALSE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3));
    EXPECT_FALSE(tracker.isAnyDirty(packSectionPos(1, 2, 3)));
}

// ============================================================================
// Consume 测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, ConsumeDirtySections) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::PERSISTENCE, 4, 5, 6);
    
    int64_t buffer[10];
    int count = tracker.consumeDirtySections(DirtyType::PERSISTENCE, buffer, 10);
    
    EXPECT_EQ(count, 2);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 0);
}

TEST_F(TypedDirtyTrackerTest, ConsumeWithLimit) {
    for (int i = 0; i < 10; ++i) {
        tracker.markDirty(DirtyType::LIGHT_AFFECTED, i, 0, 0);
    }
    
    int64_t buffer[5];
    int count = tracker.consumeDirtySections(DirtyType::LIGHT_AFFECTED, buffer, 5);
    
    EXPECT_EQ(count, 5);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 5);
}

// ============================================================================
// 批量操作测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, MarkDirtyBulk) {
    int64_t positions[] = {
        packSectionPos(1, 2, 3),
        packSectionPos(4, 5, 6),
        packSectionPos(7, 8, 9)
    };
    
    tracker.markDirtyBulk(DirtyType::PERSISTENCE, positions, 3);
    
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 3);
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 4, 5, 6));
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 7, 8, 9));
}

TEST_F(TypedDirtyTrackerTest, MarkCleanBulk) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::PERSISTENCE, 4, 5, 6);
    tracker.markDirty(DirtyType::PERSISTENCE, 7, 8, 9);
    
    int64_t positions[] = {
        packSectionPos(1, 2, 3),
        packSectionPos(7, 8, 9)
    };
    
    tracker.markCleanBulk(DirtyType::PERSISTENCE, positions, 2);
    
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 1);
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 4, 5, 6));
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 7, 8, 9));
}

// ============================================================================
// 清空测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, ClearSingleType) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 4, 5, 6);
    
    tracker.clear(DirtyType::PERSISTENCE);
    
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 0);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 1);
}

TEST_F(TypedDirtyTrackerTest, ClearAll) {
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 4, 5, 6);
    
    tracker.clearAll();
    
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 0);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 0);
    EXPECT_EQ(tracker.getTotalDirtyCount(), 0);
}

// ============================================================================
// 并发测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, ConcurrentMarkDirty) {
    const int NUM_THREADS = 8;
    const int OPS_PER_THREAD = 1000;
    
    std::vector<std::thread> threads;
    std::atomic<int> completedOps{0};
    
    for (int t = 0; t < NUM_THREADS; ++t) {
        threads.emplace_back([this, t, &completedOps]() {
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                DirtyType type = (i % 2 == 0) ? DirtyType::PERSISTENCE : DirtyType::LIGHT_AFFECTED;
                int x = t * OPS_PER_THREAD + i;
                tracker.markDirty(type, x, 0, 0);
                completedOps++;
            }
        });
    }
    
    for (auto& t : threads) {
        t.join();
    }
    
    EXPECT_EQ(completedOps.load(), NUM_THREADS * OPS_PER_THREAD);
    EXPECT_GT(tracker.getTotalDirtyCount(), 0);
}

TEST_F(TypedDirtyTrackerTest, ConcurrentReadWrite) {
    const int NUM_WRITERS = 4;
    const int NUM_READERS = 4;
    const int OPS_PER_THREAD = 500;
    
    std::atomic<bool> running{true};
    std::vector<std::thread> threads;
    
    // Writers
    for (int t = 0; t < NUM_WRITERS; ++t) {
        threads.emplace_back([this, t, OPS_PER_THREAD]() {
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                tracker.markDirty(DirtyType::PERSISTENCE, t * 1000 + i, 0, 0);
                if (i % 2 == 0) {
                    tracker.markClean(DirtyType::PERSISTENCE, t * 1000 + i, 0, 0);
                }
            }
        });
    }
    
    // Readers
    for (int t = 0; t < NUM_READERS; ++t) {
        threads.emplace_back([this, &running, OPS_PER_THREAD]() {
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                tracker.getDirtyCount(DirtyType::PERSISTENCE);
                tracker.isDirty(DirtyType::PERSISTENCE, i, 0, 0);
            }
        });
    }
    
    for (auto& t : threads) {
        t.join();
    }
    
    running = false;
    // 测试通过即表示没有死锁或崩溃
}

// ============================================================================
// 触发器测试
// ============================================================================

TEST_F(TypedDirtyTrackerTest, DefaultTriggerLightAffectedToPersistence) {
    // 默认触发器：LIGHT_AFFECTED -> PERSISTENCE
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30);
    
    // 两者都应该被标记
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30));
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 10, 20, 30));
}

TEST_F(TypedDirtyTrackerTest, DisableTriggers) {
    tracker.setTriggersEnabled(false);
    
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30);
    
    // 触发器禁用，只有 LIGHT_AFFECTED 被标记
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30));
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 10, 20, 30));
    
    tracker.setTriggersEnabled(true);
}

TEST_F(TypedDirtyTrackerTest, RemoveTrigger) {
    // 移除默认触发器
    tracker.removeTrigger(DirtyType::LIGHT_AFFECTED, DirtyType::PERSISTENCE);
    
    tracker.markDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30);
    
    // 触发器已移除，只有 LIGHT_AFFECTED 被标记
    EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 10, 20, 30));
    EXPECT_FALSE(tracker.isDirty(DirtyType::PERSISTENCE, 10, 20, 30));
    
    // 恢复默认触发器
    tracker.addTrigger(DirtyType::LIGHT_AFFECTED, DirtyType::PERSISTENCE);
}

TEST_F(TypedDirtyTrackerTest, MultipleTriggersDontDuplicate) {
    // 多次标记同一 Section 不会导致重复
    for (int i = 0; i < 10; ++i) {
        tracker.markDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3);
    }
    
    // 仍然只有一个条目
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 1);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 1);
}

TEST_F(TypedDirtyTrackerTest, BulkMarkWithTriggers) {
    int64_t positions[] = {
        packSectionPos(1, 0, 0),
        packSectionPos(2, 0, 0),
        packSectionPos(3, 0, 0)
    };
    
    tracker.markDirtyBulk(DirtyType::LIGHT_AFFECTED, positions, 3);
    
    // 所有位置都应该同时触发 PERSISTENCE
    for (int i = 1; i <= 3; ++i) {
        EXPECT_TRUE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, i, 0, 0));
        EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, i, 0, 0));
    }
    
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::LIGHT_AFFECTED), 3);
    EXPECT_EQ(tracker.getDirtyCount(DirtyType::PERSISTENCE), 3);
}

TEST_F(TypedDirtyTrackerTest, PersistenceDoesNotTriggerLightAffected) {
    // PERSISTENCE 不应该触发 LIGHT_AFFECTED（单向触发）
    tracker.markDirty(DirtyType::PERSISTENCE, 100, 200, 300);
    
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 100, 200, 300));
    EXPECT_FALSE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 100, 200, 300));
}

TEST_F(TypedDirtyTrackerTest, DeadlockDetectionDirectCycle) {
    // 测试直接环形依赖检测：A->B, B->A
    // 默认已有 LIGHT_AFFECTED->PERSISTENCE
    
    // 尝试添加反向触发：PERSISTENCE->LIGHT_AFFECTED
    // 这会形成环，应该被拒绝
    bool result = tracker.addTrigger(DirtyType::PERSISTENCE, DirtyType::LIGHT_AFFECTED);
    EXPECT_FALSE(result);  // 应该返回 false 表示添加失败
    
    // 验证 PERSISTENCE 不会触发 LIGHT_AFFECTED
    tracker.clearAll();
    tracker.markDirty(DirtyType::PERSISTENCE, 1, 2, 3);
    EXPECT_TRUE(tracker.isDirty(DirtyType::PERSISTENCE, 1, 2, 3));
    EXPECT_FALSE(tracker.isDirty(DirtyType::LIGHT_AFFECTED, 1, 2, 3));
}

TEST_F(TypedDirtyTrackerTest, SelfTriggerPrevented) {
    // 测试自触发被阻止
    bool result = tracker.addTrigger(DirtyType::PERSISTENCE, DirtyType::PERSISTENCE);
    EXPECT_FALSE(result);
}
