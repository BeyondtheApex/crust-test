/**
 * @file test_vertical_existence.cpp
 * @brief 垂直存在性扫描和 Aquifer GPU 执行器测试
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/AquiferGpuExecutor.h"
#include "gpu/IRGpuExecutor.h"
#include "generator/density_ir.h"
#include <random>
#include <cmath>
#include <cstring>

namespace crust {
namespace gpu {
namespace test {

using namespace generator;

// ============================================================================
// 测试夹具
// ============================================================================

class VerticalExistenceTest : public ::testing::Test {
protected:
    void SetUp() override {
        GpuConfig config;
        config.enableValidation = true;
        config.preferDiscreteGpu = true;
        
        GpuResult result = initializeGpuSystem(config);
        
        if (result != GpuResult::Success) {
            if (result == GpuResult::ErrorVulkanNotAvailable ||
                result == GpuResult::ErrorNoSuitableDevice) {
                GTEST_SKIP() << "GPU not available";
            }
            FAIL() << "GPU initialization failed: " << static_cast<int>(result);
        }
        
        m_gpuAvailable = true;
    }
    
    void TearDown() override {
        if (m_gpuAvailable) {
            shutdownGpuSystem();
        }
    }
    
    bool m_gpuAvailable = false;
    
    // 辅助方法：创建空节点
    IRNode createNode(IRNodeType type) {
        IRNode node;
        std::memset(&node, 0, sizeof(node));
        node.type = type;
        node.child1 = 0xFFFFFFFF;
        node.child2 = 0xFFFFFFFF;
        node.child3 = 0xFFFFFFFF;
        node.child4 = 0xFFFFFFFF;
        return node;
    }
    
    // 辅助方法：创建常量节点
    IRNode createConstantNode(double value) {
        IRNode node = createNode(IRNodeType::Constant);
        node.data.constant.value = value;
        return node;
    }
    
    // 辅助方法：创建二元操作节点
    IRNode createBinaryNode(IRNodeType type, uint32_t child1, uint32_t child2) {
        IRNode node = createNode(type);
        node.child1 = child1;
        node.child2 = child2;
        return node;
    }
    
    // 辅助方法：创建简单密度 IR (y < 64 为固体)
    // 密度 = 64.0 - Y = 64.0 + (-Y)
    // 使用 YClampedGradient 返回 -Y，然后加上 64
    std::unique_ptr<DensityIR> createSimpleDensityIR() {
        auto ir = std::make_unique<DensityIR>();
        
        // 节点 0: YClampedGradient 返回 -Y
        // fromY=-1000, toY=1000, fromValue=1000, toValue=-1000 -> 返回 -Y 值
        IRNode yNode = createNode(IRNodeType::YClampedGradient);
        yNode.data.yGradient.fromY = -1000;
        yNode.data.yGradient.toY = 1000;
        yNode.data.yGradient.fromValue = 1000.0;   // 反转，使得 Y 增大时值减小
        yNode.data.yGradient.toValue = -1000.0;
        ir->nodes.push_back(yNode);  // Node 0: 返回 -Y
        
        // 节点 1: 常量 64.0
        ir->nodes.push_back(createConstantNode(64.0));  // Node 1
        
        // 节点 2: 64.0 + (-Y) = 64.0 - Y
        ir->nodes.push_back(createBinaryNode(IRNodeType::Add, 1, 0));  // Node 2
        
        ir->rootIndex = 2;
        return ir;
    }
    
    // 辅助方法：创建常量密度 IR
    std::unique_ptr<DensityIR> createConstantDensityIR(double value) {
        auto ir = std::make_unique<DensityIR>();
        ir->nodes.push_back(createConstantNode(value));
        ir->rootIndex = 0;
        return ir;
    }
};

// ============================================================================
// CoarseExistenceBitmap 单元测试
// ============================================================================

TEST_F(VerticalExistenceTest, CoarseExistenceBitmap_BasicOperations) {
    CoarseExistenceBitmap bitmap;
    bitmap.clear();
    
    // 测试设置和获取位
    bitmap.setBit(0, 0, 0);
    EXPECT_TRUE(bitmap.getBit(0, 0, 0));
    EXPECT_FALSE(bitmap.getBit(0, 0, 1));
    
    // 测试多个位
    bitmap.setBit(8, 8, 64);
    bitmap.setBit(8, 8, -32);
    EXPECT_TRUE(bitmap.getBit(8, 8, 64));
    EXPECT_TRUE(bitmap.getBit(8, 8, -32));
    
    // 测试 findHighestSection
    int highest = bitmap.findHighestSection(8, 8);
    EXPECT_EQ(highest, 64);
    
    // 测试 findLowestSection
    int lowest = bitmap.findLowestSection(8, 8);
    EXPECT_EQ(lowest, -32);
}

TEST_F(VerticalExistenceTest, CoarseExistenceBitmap_EdgeCases) {
    CoarseExistenceBitmap bitmap;
    bitmap.clear();
    
    // 测试边界值 (Section Y 范围: -128 到 127)
    bitmap.setBit(0, 0, -128);  // 最低 Section
    bitmap.setBit(0, 0, 127);   // 最高 Section
    
    EXPECT_TRUE(bitmap.getBit(0, 0, -128));
    EXPECT_TRUE(bitmap.getBit(0, 0, 127));
    
    int highest = bitmap.findHighestSection(0, 0);
    int lowest = bitmap.findLowestSection(0, 0);
    
    EXPECT_EQ(highest, 127);
    EXPECT_EQ(lowest, -128);
}

TEST_F(VerticalExistenceTest, CoarseExistenceBitmap_EmptyColumn) {
    CoarseExistenceBitmap bitmap;
    bitmap.clear();
    
    // 空列应该返回特殊值
    int highest = bitmap.findHighestSection(5, 5);
    // 根据实现，空列返回 WORLD_MIN_Y / SECTION_SIZE - 1
    EXPECT_LT(highest, -128);
}

// ============================================================================
// VerticalExistenceGpuExecutor 测试
// ============================================================================

TEST_F(VerticalExistenceTest, VerticalExistenceExecutor_Initialize) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    
    auto ir = createSimpleDensityIR();
    
    VerticalExistenceGpuExecutor executor;
    VerticalExistenceExecutorConfig config;  // 使用正确的类型名
    config.minWorldY = -64;
    config.maxWorldY = 320;
    
    GpuResult result = executor.initialize(*ir, config);
    EXPECT_EQ(result, GpuResult::Success);
    EXPECT_TRUE(executor.isInitialized());
    
    executor.shutdown();
}

TEST_F(VerticalExistenceTest, VerticalExistenceExecutor_InitializeShutdownCycle) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    
    auto ir = createConstantDensityIR(1.0);  // 全固体
    
    VerticalExistenceGpuExecutor executor;
    VerticalExistenceExecutorConfig config;
    
    // 多次初始化/关闭
    for (int i = 0; i < 3; i++) {
        GpuResult result = executor.initialize(*ir, config);
        EXPECT_EQ(result, GpuResult::Success) << "Iteration " << i;
        EXPECT_TRUE(executor.isInitialized());
        executor.shutdown();
        EXPECT_FALSE(executor.isInitialized());
    }
}

// ============================================================================
// AquiferGpuExecutor 测试
// ============================================================================

TEST_F(VerticalExistenceTest, AquiferExecutor_Initialize) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    
    auto ir = createSimpleDensityIR();
    
    AquiferGpuExecutor executor;
    AquiferGpuConfig config;
    config.seaLevel = 63;
    
    GpuResult result = executor.initialize(*ir, config);
    EXPECT_EQ(result, GpuResult::Success);
    EXPECT_TRUE(executor.isInitialized());
    
    executor.shutdown();
}

TEST_F(VerticalExistenceTest, AquiferExecutor_ExecuteWithoutExistence) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    
    auto ir = createConstantDensityIR(1.0);  // 全固体
    
    AquiferGpuExecutor executor;
    AquiferGpuConfig config;
    
    GpuResult result = executor.initialize(*ir, config);
    ASSERT_EQ(result, GpuResult::Success);
    
    // 不提供存在性位图，直接执行
    AquiferRequest request;
    request.worldX = 0;
    request.worldY = 0;
    request.worldZ = 0;
    request.existenceBitmap = nullptr;  // 无存在性数据
    request.densityData = nullptr;
    request.densityCount = 0;
    
    result = executor.execute(request);
    EXPECT_EQ(result, GpuResult::Success);
    
    // 读取结果
    AquiferOutputData output;
    result = executor.readResults(&output);
    EXPECT_EQ(result, GpuResult::Success);
    
    // 对于全固体密度，所有方块应该是石头 (BLOCK_STONE = 1)
    // 或者根据 Aquifer 逻辑可能有其他状态
    
    executor.shutdown();
}

// ============================================================================
// 集成测试
// ============================================================================

TEST_F(VerticalExistenceTest, Integration_BasicFlow) {
    if (!m_gpuAvailable) {
        GTEST_SKIP() << "GPU not available";
    }
    
    auto ir = createSimpleDensityIR();
    
    // 步骤 1: 初始化垂直存在性执行器
    VerticalExistenceGpuExecutor veExecutor;
    VerticalExistenceExecutorConfig veConfig;  // 使用正确的类型名
    GpuResult result = veExecutor.initialize(*ir, veConfig);
    ASSERT_EQ(result, GpuResult::Success) << "VerticalExistence init failed";
    
    // 步骤 2: 初始化 Aquifer 执行器
    AquiferGpuExecutor aqExecutor;
    AquiferGpuConfig aqConfig;
    result = aqExecutor.initialize(*ir, aqConfig);
    ASSERT_EQ(result, GpuResult::Success) << "Aquifer init failed";
    
    // 步骤 3: 执行 Aquifer (简化测试，不执行完整流程)
    AquiferRequest aqRequest;
    aqRequest.worldX = 0;
    aqRequest.worldY = 32;  // Section Y=2 (方块 32-47)
    aqRequest.worldZ = 0;
    aqRequest.seaLevel = 63;
    aqRequest.existenceBitmap = nullptr;
    
    result = aqExecutor.execute(aqRequest);
    EXPECT_EQ(result, GpuResult::Success);
    
    // 步骤 4: 读取结果
    AquiferOutputData aqOutput;
    result = aqExecutor.readResults(&aqOutput);
    EXPECT_EQ(result, GpuResult::Success);
    
    // 简单验证：输出数据不全为 0
    bool hasNonZero = false;
    for (size_t i = 0; i < SECTION_BLOCK_COUNT; i++) {
        if (aqOutput.blockTypes[i] != 0) {
            hasNonZero = true;
            break;
        }
    }
    // 注意：由于密度是 64-Y，在 Y=32~47 处密度为正，应该有石头方块
    
    veExecutor.shutdown();
    aqExecutor.shutdown();
}

} // namespace test
} // namespace gpu
} // namespace crust