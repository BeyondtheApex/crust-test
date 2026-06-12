/**
 * @file test_ir_gpu_executor.cpp
 * @brief GPU IR 执行器测试
 * 
 * 测试 IRGpuExecutor 的基本功能：
 * - 初始化与关闭
 * - 单点执行
 * - 批量执行
 * - CPU/GPU 结果对比验证
 */

#include <gtest/gtest.h>

#ifndef CRUST_USE_VULKAN
#define CRUST_USE_VULKAN
#endif

#include "gpu/GpuModule.h"
#include "gpu/legacy/IRGpuExecutor.h"
#include "generator/density_ir.h"
#include <random>
#include <cmath>

namespace crust {
namespace gpu {
namespace test {

using namespace generator;

// ============================================================================
// 测试夹具
// ============================================================================

class IRGpuExecutorTest : public ::testing::Test {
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
    
    // 辅助方法：创建简单的常量 IR
    std::unique_ptr<DensityIR> createConstantIR(double value) {
        auto ir = std::make_unique<DensityIR>();
        ir->rootIndex = 0;
        ir->nodes.push_back(createConstantNode(value));
        return ir;
    }
    
    // 辅助方法：创建坐标 IR (返回 Y 坐标)
    std::unique_ptr<DensityIR> createYCoordIR() {
        auto ir = std::make_unique<DensityIR>();
        ir->rootIndex = 0;
        ir->nodes.push_back(createNode(IRNodeType::YClampedGradient));
        // 设置梯度：从 Y=0 到 Y=256，值从 0 到 256 (即返回 Y 坐标)
        ir->nodes[0].data.yGradient.fromY = -1000;
        ir->nodes[0].data.yGradient.toY = 1000;
        ir->nodes[0].data.yGradient.fromValue = -1000.0;
        ir->nodes[0].data.yGradient.toValue = 1000.0;
        return ir;
    }
    
    // 辅助方法：创建加法 IR (Y + 常量)
    std::unique_ptr<DensityIR> createAddIR(double constant) {
        auto ir = std::make_unique<DensityIR>();
        // Node 0: Y gradient (returns Y value)
        ir->nodes.push_back(createNode(IRNodeType::YClampedGradient));
        ir->nodes[0].data.yGradient.fromY = -1000;
        ir->nodes[0].data.yGradient.toY = 1000;
        ir->nodes[0].data.yGradient.fromValue = -1000.0;
        ir->nodes[0].data.yGradient.toValue = 1000.0;
        // Node 1: constant
        ir->nodes.push_back(createConstantNode(constant));
        // Node 2: add
        ir->nodes.push_back(createBinaryNode(IRNodeType::Add, 0, 1));
        ir->rootIndex = 2;
        return ir;
    }
    
    // 辅助方法：创建乘法 IR (X * Y) - 使用两个 YGradient 近似
    // 注意：实际上我们没有单独的 CoordX/CoordY，需要使用常量测试
    std::unique_ptr<DensityIR> createMulIR() {
        auto ir = std::make_unique<DensityIR>();
        // 使用两个常量做乘法测试
        ir->nodes.push_back(createConstantNode(3.0));  // Node 0
        ir->nodes.push_back(createConstantNode(7.0));  // Node 1
        ir->nodes.push_back(createBinaryNode(IRNodeType::Mul, 0, 1));  // Node 2
        ir->rootIndex = 2;
        return ir;
    }
    
    // 辅助方法：比较浮点数
    bool nearlyEqual(float a, float b, float epsilon = 1e-4f) {
        return std::abs(a - b) < epsilon;
    }
};

// ============================================================================
// 基本初始化测试
// ============================================================================

TEST_F(IRGpuExecutorTest, InitializeWithConstantIR) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    auto ir = createConstantIR(42.0f);
    
    IRGpuExecutor executor;
    IRGpuExecutorConfig config;
    
    GpuResult result = executor.initialize(*ir, config);
    EXPECT_EQ(result, GpuResult::Success);
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, InitializeWithCoordIR) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    auto ir = createYCoordIR();
    
    IRGpuExecutor executor;
    GpuResult result = executor.initialize(*ir);
    EXPECT_EQ(result, GpuResult::Success);
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, InitializeShutdownMultipleTimes) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    auto ir = createConstantIR(1.0f);
    
    IRGpuExecutor executor;
    
    for (int i = 0; i < 3; i++) {
        GpuResult result = executor.initialize(*ir);
        EXPECT_EQ(result, GpuResult::Success) << "Iteration " << i;
        executor.shutdown();
    }
}

// ============================================================================
// 单点执行测试
// ============================================================================

TEST_F(IRGpuExecutorTest, ExecuteConstant) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    const float expectedValue = 42.0f;
    auto ir = createConstantIR(expectedValue);
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    float result;
    ASSERT_EQ(executor.executePoint(0, 0, 0, &result), GpuResult::Success);
    
    EXPECT_TRUE(nearlyEqual(result, expectedValue))
        << "Expected " << expectedValue << ", got " << result;
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, ExecuteYCoord) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    auto ir = createYCoordIR();
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    // 测试不同 Y 坐标
    std::vector<int> testY = {0, 10, -5, 64, 128, 255};
    
    for (int y : testY) {
        float result;
        ASSERT_EQ(executor.executePoint(0, y, 0, &result), GpuResult::Success);
        EXPECT_TRUE(nearlyEqual(result, static_cast<float>(y)))
            << "Y=" << y << ", expected " << y << ", got " << result;
    }
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, ExecuteAdd) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    const float constant = 10.0f;
    auto ir = createAddIR(constant);
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    for (int y = -10; y <= 10; y += 5) {
        float result;
        ASSERT_EQ(executor.executePoint(0, y, 0, &result), GpuResult::Success);
        
        float expected = static_cast<float>(y) + constant;
        EXPECT_TRUE(nearlyEqual(result, expected))
            << "Y=" << y << ", expected " << expected << ", got " << result;
    }
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, ExecuteMul) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    // createMulIR 现在是 3.0 * 7.0 = 21.0
    auto ir = createMulIR();
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    // 结果应该始终是 21.0，与坐标无关
    std::vector<std::tuple<int, int, int>> testCoords = {
        {0, 0, 0}, {1, 2, 3}, {-5, 10, 0}, {7, -3, 15}
    };
    
    const float expected = 21.0f;  // 3.0 * 7.0
    for (const auto& [x, y, z] : testCoords) {
        float result;
        ASSERT_EQ(executor.executePoint(x, y, z, &result), GpuResult::Success);
        
        EXPECT_TRUE(nearlyEqual(result, expected))
            << "Coord(" << x << "," << y << "," << z << ")"
            << ", expected " << expected << ", got " << result;
    }
    
    executor.shutdown();
}

// ============================================================================
// 批量执行测试
// ============================================================================

TEST_F(IRGpuExecutorTest, ExecuteBatchConstant) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    const float expectedValue = 3.14159f;
    auto ir = createConstantIR(expectedValue);
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    const size_t count = 100;
    std::vector<int32_t> coords(count * 3);
    std::vector<float> results(count);
    
    // 随机坐标
    std::mt19937 rng(42);
    std::uniform_int_distribution<int> dist(-1000, 1000);
    for (size_t i = 0; i < count; i++) {
        coords[i * 3 + 0] = dist(rng);
        coords[i * 3 + 1] = dist(rng);
        coords[i * 3 + 2] = dist(rng);
    }
    
    ASSERT_EQ(executor.executeBatch(coords.data(), count, results.data()), GpuResult::Success);
    
    for (size_t i = 0; i < count; i++) {
        EXPECT_TRUE(nearlyEqual(results[i], expectedValue))
            << "Index " << i << ", expected " << expectedValue << ", got " << results[i];
    }
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, ExecuteBatchYCoord) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    auto ir = createYCoordIR();
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    const size_t count = 256;
    std::vector<int32_t> coords(count * 3);
    std::vector<float> results(count);
    
    for (size_t i = 0; i < count; i++) {
        coords[i * 3 + 0] = static_cast<int>(i);      // X
        coords[i * 3 + 1] = static_cast<int>(i * 2);  // Y
        coords[i * 3 + 2] = static_cast<int>(i * 3);  // Z
    }
    
    ASSERT_EQ(executor.executeBatch(coords.data(), count, results.data()), GpuResult::Success);
    
    for (size_t i = 0; i < count; i++) {
        float expected = static_cast<float>(i * 2);
        EXPECT_TRUE(nearlyEqual(results[i], expected))
            << "Index " << i << ", expected " << expected << ", got " << results[i];
    }
    
    executor.shutdown();
}

// ============================================================================
// CPU/GPU 对比验证测试
// ============================================================================

TEST_F(IRGpuExecutorTest, CpuGpuComparisonAdd) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    // 创建 Add IR: Y + 5.0
    auto ir = createAddIR(5.0f);
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    // 生成随机测试点
    const size_t count = 1000;
    std::vector<int32_t> coords(count * 3);
    std::vector<float> gpuResults(count);
    std::vector<float> cpuResults(count);
    
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> dist(-500, 500);
    
    for (size_t i = 0; i < count; i++) {
        coords[i * 3 + 0] = dist(rng);  // X
        coords[i * 3 + 1] = dist(rng);  // Y
        coords[i * 3 + 2] = dist(rng);  // Z
    }
    
    // GPU 执行
    ASSERT_EQ(executor.executeBatch(coords.data(), count, gpuResults.data()), GpuResult::Success);
    
    // CPU 计算预期值
    for (size_t i = 0; i < count; i++) {
        cpuResults[i] = static_cast<float>(coords[i * 3 + 1]) + 5.0f;  // Y + 5
    }
    
    // 对比
    size_t mismatchCount = 0;
    for (size_t i = 0; i < count; i++) {
        if (!nearlyEqual(gpuResults[i], cpuResults[i])) {
            mismatchCount++;
            if (mismatchCount <= 5) {  // 只打印前 5 个不匹配
                std::cout << "Mismatch at " << i 
                          << ": CPU=" << cpuResults[i] 
                          << ", GPU=" << gpuResults[i] << std::endl;
            }
        }
    }
    
    EXPECT_EQ(mismatchCount, 0) << "Found " << mismatchCount << " mismatches out of " << count;
    
    executor.shutdown();
}

TEST_F(IRGpuExecutorTest, CpuGpuComparisonMul) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    // 创建 Mul IR: 3.0 * 7.0 = 21.0
    auto ir = createMulIR();
    
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    const size_t count = 1000;
    std::vector<int32_t> coords(count * 3);
    std::vector<float> gpuResults(count);
    
    std::mt19937 rng(67890);
    std::uniform_int_distribution<int> dist(-100, 100);
    
    for (size_t i = 0; i < count; i++) {
        coords[i * 3 + 0] = dist(rng);
        coords[i * 3 + 1] = dist(rng);
        coords[i * 3 + 2] = dist(rng);
    }
    
    ASSERT_EQ(executor.executeBatch(coords.data(), count, gpuResults.data()), GpuResult::Success);
    
    // CPU 预期值: 3.0 * 7.0 = 21.0
    const float expected = 21.0f;
    
    size_t mismatchCount = 0;
    for (size_t i = 0; i < count; i++) {
        if (!nearlyEqual(gpuResults[i], expected)) {
            mismatchCount++;
        }
    }
    
    EXPECT_EQ(mismatchCount, 0) << "Found " << mismatchCount << " mismatches";
    
    executor.shutdown();
}

// ============================================================================
// PerlinSimplexNoise CPU/GPU 对比测试
// ============================================================================

TEST_F(IRGpuExecutorTest, PerlinSimplexNoiseDataPacking) {
    if (!m_gpuAvailable) GTEST_SKIP();
    
    // 创建一个包含 PerlinSimplexNoise 数据的 IR
    auto ir = createConstantIR(0.0f);  // 基础 IR
    
    // 手动创建一个 PerlinSimplexNoise 实例
    PerlinSimplexNoiseData psData;
    psData.octaveCount = 4;
    psData.highestFreqInputFactor = 8.0;  // pow(2, 3) = 8
    psData.highestFreqValueFactor = 1.0 / 15.0;  // 1 / (pow(2, 4) - 1)
    
    // 初始化所有八度为有效
    for (int i = 0; i < psData.octaveCount; i++) {
        psData.octaveValid[i] = true;
        // 初始化 permutation 表
        for (int j = 0; j < 512; j++) {
            psData.octaves[i].permutation[j] = (j * 37 + i * 17) % 256;
        }
        psData.octaves[i].xo = i * 0.5;
        psData.octaves[i].yo = i * 0.3;
        psData.octaves[i].zo = 0.0;
    }
    
    ir->perlinSimplexData.push_back(psData);
    
    // 初始化 executor
    IRGpuExecutor executor;
    ASSERT_EQ(executor.initialize(*ir), GpuResult::Success);
    
    // 获取生成的 GLSL 代码，验证包含 PerlinSimplex 相关代码
    const auto& glsl = executor.getGeneratedGLSL();
    EXPECT_NE(glsl.find("uPerlinSimplex"), std::string::npos)
        << "GLSL should contain uPerlinSimplex SSBO";
    EXPECT_NE(glsl.find("computePerlinSimplexNoise"), std::string::npos)
        << "GLSL should contain computePerlinSimplexNoise function";
    
    std::cout << "PerlinSimplexNoise GLSL generation verified" << std::endl;
    
    executor.shutdown();
}

} // namespace test
} // namespace gpu
} // namespace crust
