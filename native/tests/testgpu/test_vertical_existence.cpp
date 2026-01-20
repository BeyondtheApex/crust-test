/**
 * @file test_vertical_existence.cpp
 * @brief 轻量化 VE GPU 执行器测试
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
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
// LightweightVEResult 测试
// ============================================================================

TEST_F(VerticalExistenceTest, LightweightVEResult_BasicOperations) {
    LightweightVEResult result;
    result.clear();
    
    // 测试初始状态
    EXPECT_FALSE(result.isValid());
    EXPECT_EQ(result.surfaceY, 0);
    EXPECT_EQ(result.flags, 0);
    
    // 设置有效结果
    result.surfaceY = 64;
    result.surfaceSectionY = 4;
    result.flags = LightweightVEResult::VE_FLAG_VALID | LightweightVEResult::VE_FLAG_HAS_SURFACE;
    result.cache2dSlot = 0;
    
    EXPECT_TRUE(result.isValid());
    EXPECT_EQ(result.surfaceY, 64);
    EXPECT_EQ(result.surfaceSectionY, 4);
    EXPECT_EQ(result.cache2dSlot, 0);
}

TEST_F(VerticalExistenceTest, LightweightVEResult_DeepDarkFlag) {
    LightweightVEResult result;
    result.clear();
    
    // 设置 Deep Dark 标志
    result.flags = LightweightVEResult::VE_FLAG_VALID | LightweightVEResult::VE_FLAG_DEEP_DARK;
    
    EXPECT_TRUE(result.isValid());
    EXPECT_TRUE((result.flags & LightweightVEResult::VE_FLAG_DEEP_DARK) != 0);
}

} // namespace test
} // namespace gpu
} // namespace crust