/**
 * BlockEntity 扩展测试
 * 
 * 覆盖场景：
 * 1. Scratchpad 完整流程 - 分配 → 写入 → 提交 → 验证
 * 2. 大 NBT 数据 - 超过默认缓冲区
 * 3. 边界坐标 - localX/Y/Z = 0 或 15
 * 4. Section 不存在时的 BlockEntity 操作
 * 5. Section 卸载后 BlockEntity 的状态
 */

#include <gtest/gtest.h>
#include <vector>
#include <cstring>
#include "memory/SectionComplexData.h"
#include "crust_api.h"

using namespace crust;

// ============================================================================
// 测试夹具
// ============================================================================

class BlockEntityExtendedTest : public ::testing::Test {
protected:
    void SetUp() override {
        crust_destroyAllWorlds();
        crust_createWorld(1, 0);
    }
    
    void TearDown() override {
        crust_destroyAllWorlds();
    }
    
    // 生成指定大小的模拟 NBT 数据
    static std::vector<uint8_t> generateNbt(size_t size) {
        std::vector<uint8_t> nbt(size);
        // TAG_COMPOUND 开头
        nbt[0] = 0x0A;  // TAG_COMPOUND
        nbt[1] = 0x00;  // name length high
        nbt[2] = 0x00;  // name length low
        // 填充模式数据
        for (size_t i = 3; i < size - 1; ++i) {
            nbt[i] = static_cast<uint8_t>(i & 0xFF);
        }
        // TAG_END
        nbt[size - 1] = 0x00;
        return nbt;
    }
};

// ============================================================================
// Scratchpad 完整流程测试
// ============================================================================

TEST_F(BlockEntityExtendedTest, ScratchpadFullWorkflow) {
    // 1. 加载 Section
    crust_loadSection(1, 0, 0, 0);
    
    // 2. 分配 scratchpad
    const int bufferSize = 1024;
    void* scratch = crust_allocBlockEntityScratchpad(1, 0, 0, 0, bufferSize);
    ASSERT_NE(scratch, nullptr) << "Scratchpad allocation failed";
    
    // 3. 写入 NBT 数据
    std::vector<uint8_t> nbt = generateNbt(256);
    std::memcpy(scratch, nbt.data(), nbt.size());
    
    // 4. 提交
    int result = crust_commitBlockEntity(1, 0, 0, 0, 5, 5, 5, static_cast<int>(nbt.size()));
    EXPECT_EQ(result, 1) << "Commit failed";
    
    // 5. 验证
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, &outSize);
    ASSERT_NE(retrieved, nullptr) << "Retrieved NBT is null";
    EXPECT_EQ(outSize, static_cast<int>(nbt.size()));
    EXPECT_EQ(std::memcmp(retrieved, nbt.data(), nbt.size()), 0) << "NBT data mismatch";
}

TEST_F(BlockEntityExtendedTest, ScratchpadDiscardWorkflow) {
    crust_loadSection(1, 0, 0, 0);
    
    // 分配 scratchpad
    void* scratch = crust_allocBlockEntityScratchpad(1, 0, 0, 0, 512);
    ASSERT_NE(scratch, nullptr);
    
    // 写入数据但放弃
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    std::memcpy(scratch, nbt.data(), nbt.size());
    
    // 放弃 scratchpad
    crust_discardBlockEntityScratchpad(1, 0, 0, 0);
    
    // 验证 BlockEntity 不存在
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 5, 5, 5), 0);
}

TEST_F(BlockEntityExtendedTest, ScratchpadMultipleAllocations) {
    crust_loadSection(1, 0, 0, 0);
    
    // 连续分配多次（后者应覆盖前者）
    void* scratch1 = crust_allocBlockEntityScratchpad(1, 0, 0, 0, 256);
    ASSERT_NE(scratch1, nullptr);
    
    void* scratch2 = crust_allocBlockEntityScratchpad(1, 0, 0, 0, 512);
    ASSERT_NE(scratch2, nullptr);
    
    // 写入并提交第二个
    std::vector<uint8_t> nbt = generateNbt(128);
    std::memcpy(scratch2, nbt.data(), nbt.size());
    
    int result = crust_commitBlockEntity(1, 0, 0, 0, 1, 1, 1, static_cast<int>(nbt.size()));
    EXPECT_EQ(result, 1);
    
    // 验证
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 1, 1, 1), 1);
}

// ============================================================================
// 大 NBT 数据测试
// ============================================================================

TEST_F(BlockEntityExtendedTest, LargeNbtData) {
    crust_loadSection(1, 0, 0, 0);
    
    // 生成 32KB 的大 NBT 数据
    const size_t largeSize = 32 * 1024;
    std::vector<uint8_t> largeNbt = generateNbt(largeSize);
    
    // 设置 BlockEntity
    int result = crust_setBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, 
                                          largeNbt.data(), static_cast<int>(largeNbt.size()));
    EXPECT_EQ(result, 1) << "Setting large NBT failed";
    
    // 验证
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, static_cast<int>(largeSize));
    EXPECT_EQ(std::memcmp(retrieved, largeNbt.data(), largeSize), 0);
}

TEST_F(BlockEntityExtendedTest, VeryLargeNbtData) {
    crust_loadSection(1, 0, 0, 0);
    
    // 生成 64KB（接近 uint16_t 最大值）的 NBT 数据
    const size_t veryLargeSize = 64 * 1024 - 1;  // 65535 bytes
    std::vector<uint8_t> veryLargeNbt = generateNbt(veryLargeSize);
    
    int result = crust_setBlockEntityNbt(1, 0, 0, 0, 7, 7, 7, 
                                          veryLargeNbt.data(), static_cast<int>(veryLargeNbt.size()));
    EXPECT_EQ(result, 1);
    
    // 验证
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 7, 7, 7, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, static_cast<int>(veryLargeSize));
}

TEST_F(BlockEntityExtendedTest, LargeNbtViaScratchpad) {
    crust_loadSection(1, 0, 0, 0);
    
    // 通过 Scratchpad 写入大数据
    const size_t largeSize = 48 * 1024;
    void* scratch = crust_allocBlockEntityScratchpad(1, 0, 0, 0, static_cast<int>(largeSize));
    ASSERT_NE(scratch, nullptr);
    
    std::vector<uint8_t> largeNbt = generateNbt(largeSize);
    std::memcpy(scratch, largeNbt.data(), largeNbt.size());
    
    int result = crust_commitBlockEntity(1, 0, 0, 0, 3, 3, 3, static_cast<int>(largeNbt.size()));
    EXPECT_EQ(result, 1);
    
    // 验证
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 3, 3, 3, &outSize);
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(outSize, static_cast<int>(largeSize));
}

// ============================================================================
// 边界坐标测试
// ============================================================================

TEST_F(BlockEntityExtendedTest, BoundaryCoordinates_AllCorners) {
    crust_loadSection(1, 0, 0, 0);
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    // 测试所有 8 个角落
    struct Corner { int x, y, z; };
    Corner corners[] = {
        {0, 0, 0},    // 原点
        {15, 0, 0},   // X 边界
        {0, 15, 0},   // Y 边界
        {0, 0, 15},   // Z 边界
        {15, 15, 0},  // XY 边界
        {15, 0, 15},  // XZ 边界
        {0, 15, 15},  // YZ 边界
        {15, 15, 15}  // 所有边界
    };
    
    for (const auto& c : corners) {
        int result = crust_setBlockEntityNbt(1, 0, 0, 0, c.x, c.y, c.z,
                                              nbt.data(), static_cast<int>(nbt.size()));
        EXPECT_EQ(result, 1) << "Failed at (" << c.x << "," << c.y << "," << c.z << ")";
    }
    
    // 验证所有角落
    for (const auto& c : corners) {
        EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, c.x, c.y, c.z), 1)
            << "Missing at (" << c.x << "," << c.y << "," << c.z << ")";
    }
    
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 8);
}

TEST_F(BlockEntityExtendedTest, BoundaryCoordinates_Edges) {
    crust_loadSection(1, 0, 0, 0);
    std::vector<uint8_t> nbt = generateNbt(64);
    
    // 测试边缘中点
    struct Edge { int x, y, z; };
    Edge edges[] = {
        {0, 0, 7},    // Z 轴中点，X=0, Y=0
        {15, 0, 7},   // Z 轴中点，X=15, Y=0
        {0, 15, 7},   // Z 轴中点，X=0, Y=15
        {7, 0, 0},    // X 轴中点，Y=0, Z=0
        {7, 15, 0},   // X 轴中点，Y=15, Z=0
        {0, 7, 0},    // Y 轴中点，X=0, Z=0
        {15, 7, 0},   // Y 轴中点，X=15, Z=0
    };
    
    for (const auto& e : edges) {
        int result = crust_setBlockEntityNbt(1, 0, 0, 0, e.x, e.y, e.z,
                                              nbt.data(), static_cast<int>(nbt.size()));
        EXPECT_EQ(result, 1) << "Failed at edge (" << e.x << "," << e.y << "," << e.z << ")";
        
        // 立即验证
        int outSize = 0;
        const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, e.x, e.y, e.z, &outSize);
        ASSERT_NE(retrieved, nullptr) << "Null at edge (" << e.x << "," << e.y << "," << e.z << ")";
        EXPECT_EQ(outSize, static_cast<int>(nbt.size()));
    }
}

TEST_F(BlockEntityExtendedTest, BoundaryCoordinates_AdjacentSections) {
    // 加载两个相邻的 Section
    crust_loadSection(1, 0, 0, 0);
    crust_loadSection(1, 1, 0, 0);  // X 方向相邻
    
    std::vector<uint8_t> nbt1 = {0x0A, 0x01, 0x01, 0x00};  // 标识数据 1
    std::vector<uint8_t> nbt2 = {0x0A, 0x02, 0x02, 0x00};  // 标识数据 2
    
    // Section (0,0,0) 的 X=15 边界
    crust_setBlockEntityNbt(1, 0, 0, 0, 15, 8, 8, nbt1.data(), static_cast<int>(nbt1.size()));
    
    // Section (1,0,0) 的 X=0 边界（与上面相邻）
    crust_setBlockEntityNbt(1, 1, 0, 0, 0, 8, 8, nbt2.data(), static_cast<int>(nbt2.size()));
    
    // 验证两个 BlockEntity 独立存在
    int size1 = 0, size2 = 0;
    const void* data1 = crust_getBlockEntityNbt(1, 0, 0, 0, 15, 8, 8, &size1);
    const void* data2 = crust_getBlockEntityNbt(1, 1, 0, 0, 0, 8, 8, &size2);
    
    ASSERT_NE(data1, nullptr);
    ASSERT_NE(data2, nullptr);
    
    // 验证数据正确（不会混淆）
    EXPECT_EQ(static_cast<const uint8_t*>(data1)[1], 0x01);
    EXPECT_EQ(static_cast<const uint8_t*>(data2)[1], 0x02);
}

// ============================================================================
// Section 不存在时的 BlockEntity 操作
// ============================================================================

TEST_F(BlockEntityExtendedTest, SectionNotExists_SetBlockEntity) {
    // 不加载 Section 就尝试设置 BlockEntity
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    // 应该能自动创建 Section 或安全失败
    int result = crust_setBlockEntityNbt(1, 99, 99, 99, 0, 0, 0,
                                          nbt.data(), static_cast<int>(nbt.size()));
    
    // 预期行为：要么成功（自动创建），要么安全失败
    // 不应该崩溃
    if (result == 1) {
        // 如果成功，验证可以读取
        EXPECT_EQ(crust_hasBlockEntity(1, 99, 99, 99, 0, 0, 0), 1);
    } else {
        // 如果失败，验证不存在
        EXPECT_EQ(crust_hasBlockEntity(1, 99, 99, 99, 0, 0, 0), 0);
    }
}

TEST_F(BlockEntityExtendedTest, SectionNotExists_GetBlockEntity) {
    // 不加载 Section 就尝试获取 BlockEntity
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 88, 88, 88, 5, 5, 5, &outSize);
    
    // 应该返回 null，不应该崩溃
    EXPECT_EQ(retrieved, nullptr);
    EXPECT_EQ(outSize, 0);
}

TEST_F(BlockEntityExtendedTest, SectionNotExists_HasBlockEntity) {
    // 不加载 Section 就检查 BlockEntity
    int has = crust_hasBlockEntity(1, 77, 77, 77, 5, 5, 5);
    EXPECT_EQ(has, 0);
}

TEST_F(BlockEntityExtendedTest, SectionNotExists_RemoveBlockEntity) {
    // 不加载 Section 就尝试删除 BlockEntity
    int result = crust_removeBlockEntity(1, 66, 66, 66, 5, 5, 5);
    
    // 应该返回失败，不应该崩溃
    EXPECT_EQ(result, 0);
}

TEST_F(BlockEntityExtendedTest, SectionNotExists_GetCount) {
    // 不加载 Section 就获取 BlockEntity 数量
    int count = crust_getBlockEntityCount(1, 55, 55, 55);
    EXPECT_EQ(count, 0);
}

TEST_F(BlockEntityExtendedTest, SectionNotExists_AllocScratchpad) {
    // 不加载 Section 就分配 Scratchpad
    void* scratch = crust_allocBlockEntityScratchpad(1, 44, 44, 44, 512);
    
    // 预期行为：要么自动创建 Section，要么返回 nullptr
    // 不应该崩溃
    if (scratch != nullptr) {
        // 如果成功，清理
        crust_discardBlockEntityScratchpad(1, 44, 44, 44);
    }
}

TEST_F(BlockEntityExtendedTest, InvalidWorldId) {
    // 使用无效的世界 ID
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    
    int result = crust_setBlockEntityNbt(999, 0, 0, 0, 0, 0, 0,
                                          nbt.data(), static_cast<int>(nbt.size()));
    EXPECT_EQ(result, 0);
    
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(999, 0, 0, 0, 0, 0, 0, &outSize);
    EXPECT_EQ(retrieved, nullptr);
    
    EXPECT_EQ(crust_hasBlockEntity(999, 0, 0, 0, 0, 0, 0), 0);
    EXPECT_EQ(crust_getBlockEntityCount(999, 0, 0, 0), 0);
}

// ============================================================================
// Section 卸载后 BlockEntity 的状态
// ============================================================================

TEST_F(BlockEntityExtendedTest, SectionUnload_BlockEntityPreserved) {
    // 加载 Section 并添加 BlockEntity
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = generateNbt(128);
    crust_setBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, nbt.data(), static_cast<int>(nbt.size()));
    crust_setBlockEntityNbt(1, 0, 0, 0, 10, 10, 10, nbt.data(), static_cast<int>(nbt.size()));
    
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 2);
    
    // unloadSection 只释放 SectionData，BlockEntity 仍然存在
    crust_unloadSection(1, 0, 0, 0);
    
    // 验证 BlockEntity 仍然可访问（Section 句柄仍存在）
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 5, 5, 5), 1);
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 2);
    
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, &outSize);
    EXPECT_NE(retrieved, nullptr);
}

TEST_F(BlockEntityExtendedTest, ChunkUnload_BlockEntityCleanup) {
    // 加载 Section 并添加 BlockEntity
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = generateNbt(128);
    crust_setBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, nbt.data(), static_cast<int>(nbt.size()));
    crust_setBlockEntityNbt(1, 0, 0, 0, 10, 10, 10, nbt.data(), static_cast<int>(nbt.size()));
    
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 2);
    
    // 使用 unloadChunk 删除整个 Chunk（包括 Section 句柄和 BlockEntity）
    crust_unloadChunk(1, 0, 0);
    
    // 验证 BlockEntity 不再可访问（Section 句柄已删除）
    EXPECT_EQ(crust_hasBlockEntity(1, 0, 0, 0, 5, 5, 5), 0);
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 0);
    
    int outSize = 0;
    const void* retrieved = crust_getBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, &outSize);
    EXPECT_EQ(retrieved, nullptr);
}

TEST_F(BlockEntityExtendedTest, ChunkUnload_ReloadAndReuse) {
    // 加载 Section 并添加 BlockEntity
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt1 = {0x0A, 0x01, 0x00};
    crust_setBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, nbt1.data(), static_cast<int>(nbt1.size()));
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 1);
    
    // 使用 unloadChunk 删除 Chunk
    crust_unloadChunk(1, 0, 0);
    
    // 重新加载
    crust_loadSection(1, 0, 0, 0);
    
    // 新加载的 Section 应该是空的（内存中没有持久化）
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 0);
    
    // 可以重新添加 BlockEntity
    std::vector<uint8_t> nbt2 = {0x0A, 0x02, 0x00};
    int result = crust_setBlockEntityNbt(1, 0, 0, 0, 7, 7, 7, 
                                          nbt2.data(), static_cast<int>(nbt2.size()));
    EXPECT_EQ(result, 1);
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 1);
}

TEST_F(BlockEntityExtendedTest, WorldDestroy_BlockEntityCleanup) {
    // 创建第二个世界
    crust_createWorld(2, 0);
    crust_loadSection(2, 0, 0, 0);
    
    std::vector<uint8_t> nbt = generateNbt(256);
    crust_setBlockEntityNbt(2, 0, 0, 0, 5, 5, 5, nbt.data(), static_cast<int>(nbt.size()));
    EXPECT_EQ(crust_getBlockEntityCount(2, 0, 0, 0), 1);
    
    // 销毁世界
    crust_destroyWorld(2);
    
    // 验证无法访问（世界已不存在）
    EXPECT_EQ(crust_hasBlockEntity(2, 0, 0, 0, 5, 5, 5), 0);
    EXPECT_EQ(crust_getBlockEntityCount(2, 0, 0, 0), 0);
}

// ============================================================================
// 内存安全测试（ASan 重点检测）
// ============================================================================

TEST_F(BlockEntityExtendedTest, MemorySafety_DoubleRemove) {
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = {0x0A, 0x00, 0x00, 0x00};
    crust_setBlockEntityNbt(1, 0, 0, 0, 5, 5, 5, nbt.data(), static_cast<int>(nbt.size()));
    
    // 第一次删除
    int result1 = crust_removeBlockEntity(1, 0, 0, 0, 5, 5, 5);
    EXPECT_EQ(result1, 1);
    
    // 第二次删除（不应该崩溃）
    int result2 = crust_removeBlockEntity(1, 0, 0, 0, 5, 5, 5);
    EXPECT_EQ(result2, 0);
}

TEST_F(BlockEntityExtendedTest, MemorySafety_UseAfterUnload) {
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = generateNbt(512);
    crust_setBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, nbt.data(), static_cast<int>(nbt.size()));
    
    // 获取指针
    int outSize1 = 0;
    const void* ptr1 = crust_getBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, &outSize1);
    ASSERT_NE(ptr1, nullptr);
    
    // unloadSection 只释放 SectionData，BlockEntity 仍然存在
    crust_unloadSection(1, 0, 0, 0);
    
    // BlockEntity 仍然可访问（Section 句柄仍存在）
    int outSize2 = 0;
    const void* ptr2 = crust_getBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, &outSize2);
    EXPECT_NE(ptr2, nullptr);
    
    // 使用 unloadChunk 删除整个 Chunk
    crust_unloadChunk(1, 0, 0);
    
    // 现在 BlockEntity 应该不可访问
    int outSize3 = 0;
    const void* ptr3 = crust_getBlockEntityNbt(1, 0, 0, 0, 8, 8, 8, &outSize3);
    EXPECT_EQ(ptr3, nullptr);
}

TEST_F(BlockEntityExtendedTest, MemorySafety_RapidAllocFree) {
    crust_loadSection(1, 0, 0, 0);
    
    std::vector<uint8_t> nbt = generateNbt(128);
    
    // 快速分配/释放循环
    for (int i = 0; i < 100; ++i) {
        int x = i % 16;
        int y = (i / 16) % 16;
        int z = (i / 256) % 16;
        
        crust_setBlockEntityNbt(1, 0, 0, 0, x, y, z, 
                                 nbt.data(), static_cast<int>(nbt.size()));
        crust_removeBlockEntity(1, 0, 0, 0, x, y, z);
    }
    
    // 最终应该没有 BlockEntity
    EXPECT_EQ(crust_getBlockEntityCount(1, 0, 0, 0), 0);
}

TEST_F(BlockEntityExtendedTest, MemorySafety_ConcurrentSections) {
    // 加载多个 Section 并操作
    for (int i = 0; i < 8; ++i) {
        crust_loadSection(1, i, 0, 0);
        
        std::vector<uint8_t> nbt = generateNbt(64 + i * 32);
        crust_setBlockEntityNbt(1, i, 0, 0, 5, 5, 5, 
                                 nbt.data(), static_cast<int>(nbt.size()));
    }
    
    // 验证所有 Section
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(crust_hasBlockEntity(1, i, 0, 0, 5, 5, 5), 1);
    }
    
    // unloadSection 只释放 SectionData，BlockEntity 仍然存在
    for (int i = 0; i < 8; ++i) {
        crust_unloadSection(1, i, 0, 0);
    }
    
    // 验证 BlockEntity 仍然存在（Section 句柄仍存在）
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(crust_hasBlockEntity(1, i, 0, 0, 5, 5, 5), 1);
    }
    
    // 使用 unloadChunk 删除所有 Chunk
    for (int i = 0; i < 8; ++i) {
        crust_unloadChunk(1, i, 0);
    }
    
    // 现在验证清理完成
    for (int i = 0; i < 8; ++i) {
        EXPECT_EQ(crust_hasBlockEntity(1, i, 0, 0, 5, 5, 5), 0);
    }
}
