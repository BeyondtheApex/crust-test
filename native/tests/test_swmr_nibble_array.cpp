/**
 * @file test_swmr_nibble_array.cpp
 * @brief SWMRNibbleArray 单元测试
 * 
 * 测试范围：
 * - 基本读写操作
 * - 双缓冲机制
 * - 状态管理
 * - 并发安全性
 */

#include <gtest/gtest.h>
#include <thread>
#include <vector>
#include <atomic>

#include "memory/SWMRNibbleArray.h"
#include "memory/Allocator.h"

using namespace crust;

// ============================================================================
// 基本构造与状态测试
// ============================================================================

TEST(SWMRNibbleArrayTest, DefaultConstruction) {
    SWMRNibbleArray arr;
    
    // 默认状态应该是 UNINIT
    EXPECT_FALSE(arr.isInitialised());
    EXPECT_FALSE(arr.isInitialisedUpdating());
    EXPECT_TRUE(arr.isNullNibbleVisible());
    EXPECT_FALSE(arr.isDirty());
}

TEST(SWMRNibbleArrayTest, ConstructFromData) {
    uint8_t data[2048];
    std::memset(data, 0, sizeof(data));
    
    // 设置一些测试值
    data[0] = 0x12;  // nibble[0]=2, nibble[1]=1
    data[1] = 0x34;  // nibble[2]=4, nibble[3]=3
    
    SWMRNibbleArray arr(data);
    
    EXPECT_TRUE(arr.isInitialised());
    EXPECT_EQ(arr.getVisible(0), 2);
    EXPECT_EQ(arr.getVisible(1), 1);
    EXPECT_EQ(arr.getVisible(2), 4);
    EXPECT_EQ(arr.getVisible(3), 3);
}

TEST(SWMRNibbleArrayTest, ConstructFromNullData) {
    SWMRNibbleArray arr(nullptr, true);
    
    // nullNibble=true 时，应该将 null 视为全 0
    EXPECT_TRUE(arr.isNullNibbleVisible());
    EXPECT_EQ(arr.getVisible(0), 0);
    EXPECT_EQ(arr.getVisible(100), 0);
}

// ============================================================================
// 基本读写测试
// ============================================================================

TEST(SWMRNibbleArrayTest, SetAndGetUpdating) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 写入更新缓冲区
    arr.set(0, 5);
    arr.set(100, 10);
    arr.set(4095, 15);
    
    // 从更新缓冲区读取
    EXPECT_EQ(arr.getUpdating(0), 5);
    EXPECT_EQ(arr.getUpdating(100), 10);
    EXPECT_EQ(arr.getUpdating(4095), 15);
    
    // 可见缓冲区应该仍为 0 (未更新)
    EXPECT_EQ(arr.getVisible(0), 0);
    EXPECT_EQ(arr.getVisible(100), 0);
}

TEST(SWMRNibbleArrayTest, SetWithCoordinates) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 使用 xyz 坐标写入
    arr.set(5, 10, 3, 7);  // index = (10 << 8) | (3 << 4) | 5 = 2613
    
    EXPECT_EQ(arr.getUpdating(5, 10, 3), 7);
    EXPECT_EQ(arr.getUpdating(2613), 7);
}

TEST(SWMRNibbleArrayTest, UpdateVisible) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 写入更新缓冲区
    arr.set(50, 8);
    arr.set(100, 12);
    
    // 更新前可见缓冲区为 0
    EXPECT_EQ(arr.getVisible(50), 0);
    EXPECT_EQ(arr.getVisible(100), 0);
    
    // 更新可见缓冲区
    bool changed = arr.updateVisible();
    EXPECT_TRUE(changed);
    
    // 更新后可见缓冲区应该有值
    EXPECT_EQ(arr.getVisible(50), 8);
    EXPECT_EQ(arr.getVisible(100), 12);
}

TEST(SWMRNibbleArrayTest, DirtyFlag) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 初始不脏
    EXPECT_FALSE(arr.isDirty());
    
    // 写入后变脏
    arr.set(0, 5);
    EXPECT_TRUE(arr.isDirty());
    
    // 更新后不脏
    arr.updateVisible();
    EXPECT_FALSE(arr.isDirty());
}

// ============================================================================
// 状态管理测试
// ============================================================================

TEST(SWMRNibbleArrayTest, HiddenState) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 设置为隐藏
    arr.setHidden();
    EXPECT_TRUE(arr.isNullNibbleVisible());
    
    // 设置为非 null
    arr.setNonNull();
    EXPECT_FALSE(arr.isNullNibbleVisible());
}

TEST(SWMRNibbleArrayTest, EnsureInitialised) {
    SWMRNibbleArray arr;
    
    EXPECT_FALSE(arr.isInitialised());
    
    arr.ensureInitialised();
    
    EXPECT_TRUE(arr.isInitialisedUpdating());
}

TEST(SWMRNibbleArrayTest, GetDataPointers) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 写入数据
    arr.set(0, 15);
    arr.updateVisible();
    
    // 获取指针
    const uint8_t* visible = arr.getVisibleData();
    const uint8_t* updating = arr.getUpdatingData();
    
    EXPECT_NE(visible, nullptr);
    EXPECT_NE(updating, nullptr);
    
    // 验证数据
    EXPECT_EQ(visible[0] & 0x0F, 15);
}

// ============================================================================
// 边界测试
// ============================================================================

TEST(SWMRNibbleArrayTest, BoundaryIndices) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 测试边界索引
    arr.set(0, 1);
    arr.set(4095, 15);
    
    EXPECT_EQ(arr.getUpdating(0), 1);
    EXPECT_EQ(arr.getUpdating(4095), 15);
}

TEST(SWMRNibbleArrayTest, AllNibbleValues) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 测试所有可能的 nibble 值 (0-15)
    for (int i = 0; i < 16; ++i) {
        arr.set(i, i);
    }
    
    for (int i = 0; i < 16; ++i) {
        EXPECT_EQ(arr.getUpdating(i), i);
    }
}

// ============================================================================
// 并发读取测试
// ============================================================================

TEST(SWMRNibbleArrayTest, ConcurrentReads) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    // 写入一些数据
    for (int i = 0; i < 1000; ++i) {
        arr.set(i, i % 16);
    }
    arr.updateVisible();
    
    // 多线程并发读取
    std::atomic<int> errors{0};
    std::vector<std::thread> threads;
    
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&arr, &errors, t]() {
            for (int i = 0; i < 1000; ++i) {
                int expected = i % 16;
                int actual = arr.getVisible(i);
                if (actual != expected) {
                    errors.fetch_add(1);
                }
            }
        });
    }
    
    for (auto& th : threads) {
        th.join();
    }
    
    EXPECT_EQ(errors.load(), 0);
}

// ============================================================================
// 转换测试
// ============================================================================

TEST(SWMRNibbleArrayTest, FromVanilla) {
    uint8_t vanillaData[2048];
    std::memset(vanillaData, 0, sizeof(vanillaData));
    vanillaData[0] = 0xAB;  // nibble[0]=0xB, nibble[1]=0xA
    
    SWMRNibbleArray arr = SWMRNibbleArray::fromVanilla(vanillaData);
    
    EXPECT_TRUE(arr.isInitialised());
    EXPECT_EQ(arr.getVisible(0), 0xB);
    EXPECT_EQ(arr.getVisible(1), 0xA);
}

TEST(SWMRNibbleArrayTest, ToVanillaNibble) {
    SWMRNibbleArray arr;
    arr.ensureInitialised();
    
    arr.set(0, 5);
    arr.set(1, 10);
    arr.updateVisible();
    
    uint8_t* vanilla = arr.toVanillaNibble();
    ASSERT_NE(vanilla, nullptr);
    
    // nibble[0]=5 在低位，nibble[1]=10 在高位
    EXPECT_EQ(vanilla[0], (10 << 4) | 5);
    
    memory::deallocate(vanilla);
}

// ============================================================================
// 移动语义测试
// ============================================================================

TEST(SWMRNibbleArrayTest, MoveConstruction) {
    SWMRNibbleArray arr1;
    arr1.ensureInitialised();
    arr1.set(100, 7);
    arr1.updateVisible();
    
    // 移动构造
    SWMRNibbleArray arr2(std::move(arr1));
    
    EXPECT_EQ(arr2.getVisible(100), 7);
    EXPECT_TRUE(arr2.isInitialised());
}

TEST(SWMRNibbleArrayTest, MoveAssignment) {
    SWMRNibbleArray arr1;
    arr1.ensureInitialised();
    arr1.set(200, 12);
    arr1.updateVisible();
    
    SWMRNibbleArray arr2;
    arr2 = std::move(arr1);
    
    EXPECT_EQ(arr2.getVisible(200), 12);
    EXPECT_TRUE(arr2.isInitialised());
}

