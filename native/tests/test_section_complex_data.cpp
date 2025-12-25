/**
 * SectionComplexData 测试
 * 
 * 测试 BlockEntity NBT 存储和分片锁优化
 */

#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include <atomic>
#include "memory/SectionComplexData.h"
#include "crust_api.h"

using namespace crust;

// ============================================================================
// SectionComplexData 基本功能测试
// ============================================================================

class SectionComplexDataTest : public ::testing::Test {
protected:
    void SetUp() override {
        data_ = std::make_unique<SectionComplexData>();
    }
    
    void TearDown() override {
        data_.reset();
    }
    
    std::unique_ptr<SectionComplexData> data_;
};

TEST_F(SectionComplexDataTest, InitialState) {
    EXPECT_TRUE(data_->isEmpty());
    EXPECT_EQ(data_->getCount(), 0);
}

TEST_F(SectionComplexDataTest, SetAndGetBlockEntity) {
    // 创建模拟 NBT 数据
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};  // 简单的 TAG_COMPOUND
    
    // 设置 BlockEntity
    bool success = data_->setBlockEntity(5, 10, 3, nbt.data(), static_cast<uint32_t>(nbt.size()));
    EXPECT_TRUE(success);
    EXPECT_EQ(data_->getCount(), 1);
    
    // 获取 BlockEntity
    uint32_t outSize = 0;
    const void* retrieved = data_->getBlockEntity(5, 10, 3, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, nbt.size());
    EXPECT_EQ(memcmp(retrieved, nbt.data(), nbt.size()), 0);
}

TEST_F(SectionComplexDataTest, HasBlockEntity) {
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    EXPECT_FALSE(data_->hasBlockEntity(0, 0, 0));
    
    data_->setBlockEntity(0, 0, 0, nbt.data(), static_cast<uint32_t>(nbt.size()));
    EXPECT_TRUE(data_->hasBlockEntity(0, 0, 0));
    EXPECT_FALSE(data_->hasBlockEntity(0, 0, 1));
}

TEST_F(SectionComplexDataTest, RemoveBlockEntity) {
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    data_->setBlockEntity(7, 8, 9, nbt.data(), static_cast<uint32_t>(nbt.size()));
    EXPECT_TRUE(data_->hasBlockEntity(7, 8, 9));
    
    bool removed = data_->removeBlockEntity(7, 8, 9);
    EXPECT_TRUE(removed);
    EXPECT_FALSE(data_->hasBlockEntity(7, 8, 9));
    
    // 再次删除应该返回 false
    removed = data_->removeBlockEntity(7, 8, 9);
    EXPECT_FALSE(removed);
}

TEST_F(SectionComplexDataTest, UpdateExisting) {
    std::vector<uint8_t> nbt1 = {0x0A, 0x00, 0x00, 0x00};
    std::vector<uint8_t> nbt2 = {0x0A, 0x00, 0x00, 0x01, 0x02, 0x03};
    
    data_->setBlockEntity(1, 1, 1, nbt1.data(), static_cast<uint32_t>(nbt1.size()));
    EXPECT_EQ(data_->getCount(), 1);
    
    // 更新为更大的数据
    data_->setBlockEntity(1, 1, 1, nbt2.data(), static_cast<uint32_t>(nbt2.size()));
    EXPECT_EQ(data_->getCount(), 1);  // 仍然只有一个
    
    uint32_t outSize = 0;
    const void* retrieved = data_->getBlockEntity(1, 1, 1, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, nbt2.size());
    EXPECT_EQ(memcmp(retrieved, nbt2.data(), nbt2.size()), 0);
}

TEST_F(SectionComplexDataTest, MultipleBlockEntities) {
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    // 添加多个 BlockEntity
    for (int i = 0; i < 10; ++i) {
        data_->setBlockEntity(i, 0, 0, nbt.data(), static_cast<uint32_t>(nbt.size()));
    }
    
    EXPECT_EQ(data_->getCount(), 10);
    
    // 验证所有都存在
    for (int i = 0; i < 10; ++i) {
        EXPECT_TRUE(data_->hasBlockEntity(i, 0, 0));
    }
}

TEST_F(SectionComplexDataTest, ScratchpadAPI) {
    // 分配 scratchpad
    void* scratch = data_->allocateScratchpad(1024);
    ASSERT_NE(scratch, nullptr);
    
    // 写入数据
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x01, 0x02};
    memcpy(scratch, nbt.data(), nbt.size());
    
    // 提交
    bool success = data_->commitScratchpad(2, 3, 4, static_cast<uint32_t>(nbt.size()));
    EXPECT_TRUE(success);
    
    // 验证
    uint32_t outSize = 0;
    const void* retrieved = data_->getBlockEntity(2, 3, 4, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, nbt.size());
}

TEST_F(SectionComplexDataTest, Clear) {
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    data_->setBlockEntity(0, 0, 0, nbt.data(), static_cast<uint32_t>(nbt.size()));
    data_->setBlockEntity(1, 1, 1, nbt.data(), static_cast<uint32_t>(nbt.size()));
    EXPECT_EQ(data_->getCount(), 2);
    
    data_->clear();
    EXPECT_EQ(data_->getCount(), 0);
    EXPECT_TRUE(data_->isEmpty());
}

// ============================================================================
// UnifiedComplexDataStore 测试 (替代废弃的 SectionComplexDataPool)
// ============================================================================

#include "memory/UnifiedComplexDataStore.h"

class UnifiedComplexDataStoreTest : public ::testing::Test {
protected:
    void SetUp() override {
        UnifiedComplexDataStore::instance().clear();
    }
    
    void TearDown() override {
        UnifiedComplexDataStore::instance().clear();
    }
};

TEST_F(UnifiedComplexDataStoreTest, AllocateAndGet) {
    uint32_t id = UnifiedComplexDataStore::instance().allocate();
    EXPECT_NE(id, INVALID_COMPLEX_ID);
    
    UnifiedComplexData* data = UnifiedComplexDataStore::instance().get(id);
    ASSERT_NE(data, nullptr);
}

TEST_F(UnifiedComplexDataStoreTest, MultipleAllocations) {
    std::vector<uint32_t> ids;
    for (int i = 0; i < 100; ++i) {
        ids.push_back(UnifiedComplexDataStore::instance().allocate());
    }
    
    EXPECT_EQ(UnifiedComplexDataStore::instance().getUsedCount(), 100);
    
    // 验证所有 ID 不同且有效
    for (uint32_t id : ids) {
        EXPECT_NE(UnifiedComplexDataStore::instance().get(id), nullptr);
    }
}

TEST_F(UnifiedComplexDataStoreTest, ReleaseAndReuse) {
    uint32_t id1 = UnifiedComplexDataStore::instance().allocate();
    UnifiedComplexDataStore::instance().release(id1);
    
    uint32_t id2 = UnifiedComplexDataStore::instance().allocate();
    
    // 可能复用旧槽位
    EXPECT_NE(UnifiedComplexDataStore::instance().get(id2), nullptr);
    EXPECT_EQ(UnifiedComplexDataStore::instance().getUsedCount(), 1);
}

TEST_F(UnifiedComplexDataStoreTest, InvalidId) {
    EXPECT_EQ(UnifiedComplexDataStore::instance().get(INVALID_COMPLEX_ID), nullptr);
    EXPECT_EQ(UnifiedComplexDataStore::instance().get(9999999), nullptr);
}

// ============================================================================
// 分片锁并发测试
// ============================================================================

TEST_F(UnifiedComplexDataStoreTest, ConcurrentAllocateRelease) {
    constexpr int NUM_THREADS = 8;
    constexpr int OPS_PER_THREAD = 100;
    
    std::atomic<int> totalAllocated{0};
    std::vector<std::thread> threads;
    
    for (int t = 0; t < NUM_THREADS; ++t) {
        threads.emplace_back([&]() {
            std::vector<uint32_t> myIds;
            for (int i = 0; i < OPS_PER_THREAD; ++i) {
                uint32_t id = UnifiedComplexDataStore::instance().allocate();
                myIds.push_back(id);
                totalAllocated.fetch_add(1);
            }
            
            // 释放一半
            for (size_t i = 0; i < myIds.size() / 2; ++i) {
                UnifiedComplexDataStore::instance().release(myIds[i]);
            }
        });
    }
    
    for (auto& t : threads) {
        t.join();
    }
    
    EXPECT_EQ(totalAllocated.load(), NUM_THREADS * OPS_PER_THREAD);
}

TEST_F(UnifiedComplexDataStoreTest, ConcurrentGetWhileAllocating) {
    constexpr int NUM_READERS = 4;
    constexpr int NUM_WRITERS = 2;
    constexpr int OPS = 50;
    
    std::atomic<bool> running{true};
    std::atomic<int> reads{0};
    std::vector<std::thread> threads;
    std::vector<uint32_t> allocatedIds;
    std::mutex idsMutex;
    
    // 写线程
    for (int w = 0; w < NUM_WRITERS; ++w) {
        threads.emplace_back([&]() {
            for (int i = 0; i < OPS; ++i) {
                uint32_t id = UnifiedComplexDataStore::instance().allocate();
                {
                    std::lock_guard<std::mutex> lock(idsMutex);
                    allocatedIds.push_back(id);
                }
                std::this_thread::yield();
            }
        });
    }
    
    // 读线程
    for (int r = 0; r < NUM_READERS; ++r) {
        threads.emplace_back([&]() {
            while (running.load()) {
                std::vector<uint32_t> snapshot;
                {
                    std::lock_guard<std::mutex> lock(idsMutex);
                    snapshot = allocatedIds;
                }
                
                for (uint32_t id : snapshot) {
                    UnifiedComplexDataStore::instance().get(id);
                    reads.fetch_add(1);
                }
                std::this_thread::yield();
            }
        });
    }
    
    // 等待写线程完成
    for (int i = 0; i < NUM_WRITERS; ++i) {
        threads[i].join();
    }
    
    running.store(false);
    
    // 等待读线程完成
    for (int i = NUM_WRITERS; i < static_cast<int>(threads.size()); ++i) {
        threads[i].join();
    }
    
    EXPECT_GT(reads.load(), 0);
}

// ============================================================================
// API 集成测试
// ============================================================================

class BlockEntityAPITest : public ::testing::Test {
protected:
    void SetUp() override {
        crust_destroyAllWorlds();
        crust_createWorld(1, 0);
    }
    
    void TearDown() override {
        crust_destroyAllWorlds();
    }
};

TEST_F(BlockEntityAPITest, SetAndGetBlockEntity) {
    // 先创建 Section
    crust_loadSection(1, 0, 0, 0);
    
    // 设置 BlockEntity
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    int result = crust_setBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, nbt.data(), static_cast<int>(nbt.size()));
    EXPECT_EQ(result, 1);
    
    // 获取 BlockEntity
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, static_cast<int>(nbt.size()));
}

TEST_F(BlockEntityAPITest, GetBlockEntityCount) {
    crust_loadSection(1, 0, 0, 0);
    
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 0);
    
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    crust_setBlockEntityNbt(1, 0, 0, 0, 0, 0, 0, nbt.data(), static_cast<int>(nbt.size()));
    crust_setBlockEntityNbt(1, 0, 0, 0, 1, 1, 1, nbt.data(), static_cast<int>(nbt.size()));
    
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 2);
}

TEST_F(BlockEntityAPITest, RemoveBlockEntity) {
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    crust_setBlockEntityNbt(1, 0, 0, 0, 3, 3, 3, nbt.data(), static_cast<int>(nbt.size()));
    
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 3, 3, 3), 1);
    
    int removed = crust_removeBlockEntity(1, 0, 0, 0, 3, 3, 3);
    EXPECT_EQ(removed, 1);
    
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 3, 3, 3), 0);
}
