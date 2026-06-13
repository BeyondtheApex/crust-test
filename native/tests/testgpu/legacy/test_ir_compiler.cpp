/**
 * @file test_ir_compiler.cpp
 * @brief DensityIR → GLSL 编译器测试
 * 
 * 测试目标：验证编译器能正确生成 GLSL 代码
 */

#ifdef CRUST_USE_VULKAN

#include <gtest/gtest.h>
#include "gpu/ir_compiler.h"
#include "gpu/GpuModule.h"
#include "generator/density_ir.h"
#include <shaderc/shaderc.hpp>
#include <iostream>
#include <vector>

using namespace crust;
using namespace crust::gpu;
using namespace crust::generator;

// ============================================================================
// 测试夹具
// ============================================================================

class IRCompilerTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 编译器不需要 GPU 初始化，只做代码生成
        compiler = std::make_unique<DensityIRCompiler>();
    }
    
    void TearDown() override {
        compiler.reset();
    }
    
    // 辅助方法：创建一个简单的 IR
    std::unique_ptr<DensityIR> createSimpleIR() {
        auto ir = std::make_unique<DensityIR>();
        
        // 创建: Add(Constant(10), Constant(20)) = 30
        // 节点 0: Constant(10)
        IRNode node0{};
        node0.type = IRNodeType::Constant;
        node0.data.constant.value = 10.0;
        node0.child1 = UINT32_MAX;
        node0.child2 = UINT32_MAX;
        node0.child3 = UINT32_MAX;
        node0.child4 = UINT32_MAX;
        ir->nodes.push_back(node0);
        
        // 节点 1: Constant(20)
        IRNode node1{};
        node1.type = IRNodeType::Constant;
        node1.data.constant.value = 20.0;
        node1.child1 = UINT32_MAX;
        node1.child2 = UINT32_MAX;
        node1.child3 = UINT32_MAX;
        node1.child4 = UINT32_MAX;
        ir->nodes.push_back(node1);
        
        // 节点 2: Add(node0, node1)
        IRNode node2{};
        node2.type = IRNodeType::Add;
        node2.child1 = 0;
        node2.child2 = 1;
        node2.child3 = UINT32_MAX;
        node2.child4 = UINT32_MAX;
        ir->nodes.push_back(node2);
        
        ir->rootIndex = 2;
        return ir;
    }
    
    // 辅助方法：创建带有运算符的 IR
    std::unique_ptr<DensityIR> createMathIR() {
        auto ir = std::make_unique<DensityIR>();
        
        // 创建: Mul(Add(1.0, 2.0), 3.0) = 9.0
        
        // 节点 0: Constant(1.0)
        IRNode n0{};
        n0.type = IRNodeType::Constant;
        n0.data.constant.value = 1.0;
        n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
        ir->nodes.push_back(n0);
        
        // 节点 1: Constant(2.0)
        IRNode n1{};
        n1.type = IRNodeType::Constant;
        n1.data.constant.value = 2.0;
        n1.child1 = n1.child2 = n1.child3 = n1.child4 = UINT32_MAX;
        ir->nodes.push_back(n1);
        
        // 节点 2: Add(n0, n1)
        IRNode n2{};
        n2.type = IRNodeType::Add;
        n2.child1 = 0;
        n2.child2 = 1;
        n2.child3 = n2.child4 = UINT32_MAX;
        ir->nodes.push_back(n2);
        
        // 节点 3: Constant(3.0)
        IRNode n3{};
        n3.type = IRNodeType::Constant;
        n3.data.constant.value = 3.0;
        n3.child1 = n3.child2 = n3.child3 = n3.child4 = UINT32_MAX;
        ir->nodes.push_back(n3);
        
        // 节点 4: Mul(n2, n3)
        IRNode n4{};
        n4.type = IRNodeType::Mul;
        n4.child1 = 2;
        n4.child2 = 3;
        n4.child3 = n4.child4 = UINT32_MAX;
        ir->nodes.push_back(n4);
        
        ir->rootIndex = 4;
        return ir;
    }
    
    std::unique_ptr<DensityIRCompiler> compiler;
};

// ============================================================================
// 基础编译测试
// ============================================================================

TEST_F(IRCompilerTest, CompileEmptyIR_ShouldFail) {
    DensityIR emptyIR;
    
    auto result = compiler->compile(emptyIR);
    
    EXPECT_FALSE(result.success);
    EXPECT_FALSE(result.errorMessage.empty());
}

TEST_F(IRCompilerTest, CompileSimpleAdd) {
    auto ir = createSimpleIR();
    
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success) << "Error: " << result.errorMessage;
    EXPECT_FALSE(result.glslCode.empty());
    EXPECT_EQ(result.nodeCount, 3u);
    
    // 验证生成的代码包含关键元素
    EXPECT_NE(result.glslCode.find("#version 450"), std::string::npos);
    EXPECT_NE(result.glslCode.find("void main()"), std::string::npos);
    EXPECT_NE(result.glslCode.find("10.00000000"), std::string::npos);
    EXPECT_NE(result.glslCode.find("20.00000000"), std::string::npos);
    
    std::cout << "=== Generated GLSL (Add) ===" << std::endl;
    std::cout << result.glslCode << std::endl;
}

TEST_F(IRCompilerTest, CompileMathExpression) {
    auto ir = createMathIR();
    
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success) << "Error: " << result.errorMessage;
    EXPECT_EQ(result.nodeCount, 5u);
    
    // 验证包含加法和乘法
    const auto& code = result.glslCode;
    EXPECT_NE(code.find("+"), std::string::npos);
    EXPECT_NE(code.find("*"), std::string::npos);
    
    std::cout << "=== Generated GLSL (Math) ===" << std::endl;
    std::cout << result.glslCode << std::endl;
}

TEST_F(IRCompilerTest, CompileUnaryOps) {
    auto ir = std::make_unique<DensityIR>();
    
    // 节点 0: Constant(5.0)
    IRNode n0{};
    n0.type = IRNodeType::Constant;
    n0.data.constant.value = 5.0;
    n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
    ir->nodes.push_back(n0);
    
    // 节点 1: Square(n0) = 25.0
    IRNode n1{};
    n1.type = IRNodeType::Square;
    n1.child1 = 0;
    n1.child2 = n1.child3 = n1.child4 = UINT32_MAX;
    ir->nodes.push_back(n1);
    
    ir->rootIndex = 1;
    
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success) << "Error: " << result.errorMessage;
    
    // 验证生成平方运算
    const auto& code = result.glslCode;
    EXPECT_NE(code.find("*"), std::string::npos); // v * v
    
    std::cout << "=== Generated GLSL (Square) ===" << std::endl;
    std::cout << result.glslCode << std::endl;
}

TEST_F(IRCompilerTest, CompileMinMax) {
    auto ir = std::make_unique<DensityIR>();
    
    // 节点 0: Constant(10.0)
    IRNode n0{};
    n0.type = IRNodeType::Constant;
    n0.data.constant.value = 10.0;
    n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
    ir->nodes.push_back(n0);
    
    // 节点 1: Constant(5.0)
    IRNode n1{};
    n1.type = IRNodeType::Constant;
    n1.data.constant.value = 5.0;
    n1.child1 = n1.child2 = n1.child3 = n1.child4 = UINT32_MAX;
    ir->nodes.push_back(n1);
    
    // 节点 2: Min(n0, n1) = 5.0
    IRNode n2{};
    n2.type = IRNodeType::Min;
    n2.child1 = 0;
    n2.child2 = 1;
    n2.child3 = n2.child4 = UINT32_MAX;
    ir->nodes.push_back(n2);
    
    ir->rootIndex = 2;
    
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success) << "Error: " << result.errorMessage;
    EXPECT_NE(result.glslCode.find("min("), std::string::npos);
    
    std::cout << "=== Generated GLSL (Min) ===" << std::endl;
    std::cout << result.glslCode << std::endl;
}

// ============================================================================
// Shader 编译验证测试
// ============================================================================

TEST_F(IRCompilerTest, GeneratedCodeCompilesWithShaderc) {
    // 生成 GLSL
    auto ir = createMathIR();
    auto compileResult = compiler->compile(*ir);
    ASSERT_TRUE(compileResult.success) << compileResult.errorMessage;
    
    // 使用 shaderc 编译（不需要 GPU 初始化）
    shaderc::Compiler shadercCompiler;
    shaderc::CompileOptions options;
    options.SetOptimizationLevel(shaderc_optimization_level_zero);
    
    auto spirvResult = shadercCompiler.CompileGlslToSpv(
        compileResult.glslCode,
        shaderc_compute_shader,
        "ir_compiled.comp",
        options
    );
    
    if (spirvResult.GetCompilationStatus() != shaderc_compilation_status_success) {
        std::cout << "=== GLSL Code ===" << std::endl;
        std::cout << compileResult.glslCode << std::endl;
        std::cout << "=== Shader Compile Error ===" << std::endl;
        std::cout << spirvResult.GetErrorMessage() << std::endl;
    }
    
    EXPECT_EQ(spirvResult.GetCompilationStatus(), shaderc_compilation_status_success)
        << "Shader compilation failed: " << spirvResult.GetErrorMessage();
}

// ============================================================================
// 插件系统测试
// ============================================================================

#include "gpu/ir_plugin.h"
#include "gpu/BuiltinIRNodeGenerators.h"

class IRPluginTest : public ::testing::Test {
protected:
    void SetUp() override {
        compiler = std::make_unique<DensityIRCompiler>();
        // 清除之前测试可能注册的生成器
        NodeGeneratorRegistry::instance().clear();
        GLSLLibraryExtension::instance().clear();
    }
    
    void TearDown() override {
        compiler.reset();
        // 清理注册表
        NodeGeneratorRegistry::instance().clear();
        GLSLLibraryExtension::instance().clear();
    }
    
    std::unique_ptr<DensityIRCompiler> compiler;
};

class TestAddGenerator : public INodeCodeGenerator {
public:
    std::string generate(const IRNode& node, CodeGenContext& ctx) override {
        std::string leftVar = ctx.visitChild(node.child1);
        std::string rightVar = ctx.visitChild(node.child2);
        std::string var = ctx.newTempVar();
        ctx.emit("    float " + var + " = " + leftVar + " + " + rightVar + ";");
        return var;
    }

    std::string getName() const override {
        return "TestAddGenerator";
    }
};

// 测试：使用插件生成器处理 Add 节点
TEST_F(IRPluginTest, AddGeneratorPlugin) {
    // 使用生产默认注册入口，覆盖 Constant/Add 等默认节点。
    registerDefaultIRNodeGenerators();
    
    // 创建简单 IR: Add(10, 20)
    auto ir = std::make_unique<DensityIR>();
    
    IRNode n0{};
    n0.type = IRNodeType::Constant;
    n0.data.constant.value = 10.0;
    n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
    ir->nodes.push_back(n0);
    
    IRNode n1{};
    n1.type = IRNodeType::Constant;
    n1.data.constant.value = 20.0;
    n1.child1 = n1.child2 = n1.child3 = n1.child4 = UINT32_MAX;
    ir->nodes.push_back(n1);
    
    IRNode n2{};
    n2.type = IRNodeType::Add;
    n2.child1 = 0;
    n2.child2 = 1;
    n2.child3 = n2.child4 = UINT32_MAX;
    ir->nodes.push_back(n2);
    
    ir->rootIndex = 2;
    
    // 编译
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success) << "Compilation failed: " << result.errorMessage;
    EXPECT_FALSE(result.glslCode.empty());
    
    // 验证生成的代码包含加法操作
    EXPECT_NE(result.glslCode.find(" + "), std::string::npos) 
        << "Generated code should contain addition";
    
    std::cout << "=== Plugin-generated GLSL (Add) ===" << std::endl;
    std::cout << result.glslCode.substr(0, 500) << "..." << std::endl;
}

// 测试：自定义 GLSL 库注入
TEST_F(IRPluginTest, CustomGLSLLibrary) {
    // 注入自定义库
    GLSLLibraryExtension::instance().addLibrary("test_lib", 
        "// Custom test function\n"
        "float customTestFunc(float x) { return x * 2.0; }\n"
    );
    
    // 创建简单 IR
    auto ir = std::make_unique<DensityIR>();
    IRNode n0{};
    n0.type = IRNodeType::Constant;
    n0.data.constant.value = 42.0;
    n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
    ir->nodes.push_back(n0);
    ir->rootIndex = 0;
    
    // 编译
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success);
    
    // 验证自定义库被注入
    EXPECT_NE(result.glslCode.find("customTestFunc"), std::string::npos)
        << "Custom library should be injected";
    EXPECT_NE(result.glslCode.find("Custom test function"), std::string::npos);
    
    std::cout << "=== Custom library injection test passed ===" << std::endl;
}

// 测试：生成器注册和覆盖
TEST_F(IRPluginTest, GeneratorRegistration) {
    auto& reg = NodeGeneratorRegistry::instance();
    
    // 初始状态：没有注册
    EXPECT_FALSE(reg.hasGenerator(static_cast<uint8_t>(IRNodeType::Add)));
    
    // 注册
    reg.registerGenerator(static_cast<uint8_t>(IRNodeType::Add), 
        std::make_shared<TestAddGenerator>());
    
    EXPECT_TRUE(reg.hasGenerator(static_cast<uint8_t>(IRNodeType::Add)));
    
    // 获取生成器
    auto gen = reg.getGenerator(static_cast<uint8_t>(IRNodeType::Add));
    EXPECT_NE(gen, nullptr);
    EXPECT_EQ(gen->getName(), "TestAddGenerator");
}

// ============================================================================
// 动态采样配置测试
// ============================================================================

#include "gpu/sampling_config.h"

class DynamicSamplingTest : public ::testing::Test {
protected:
    void SetUp() override {
        compiler = std::make_unique<DensityIRCompiler>();
    }
    
    void TearDown() override {
        compiler.reset();
    }
    
    std::unique_ptr<DensityIRCompiler> compiler;
    
    // 创建简单 IR
    std::unique_ptr<DensityIR> createConstantIR() {
        auto ir = std::make_unique<DensityIR>();
        IRNode n0{};
        n0.type = IRNodeType::Constant;
        n0.data.constant.value = 1.5;
        n0.child1 = n0.child2 = n0.child3 = n0.child4 = UINT32_MAX;
        ir->nodes.push_back(n0);
        ir->rootIndex = 0;
        return ir;
    }
};

// 测试：DensitySamplingConfig 计算
TEST_F(DynamicSamplingTest, SamplingConfigCalculation) {
    // 原版配置：4x8 → 5×3×5 = 75
    auto vanilla = SamplingConfigHelper::getVanillaConfig();
    EXPECT_EQ(vanilla.cellWidth, 4u);
    EXPECT_EQ(vanilla.cellHeight, 8u);
    EXPECT_EQ(vanilla.pointsX, 5u);
    EXPECT_EQ(vanilla.pointsY, 3u);
    EXPECT_EQ(vanilla.pointsZ, 5u);
    EXPECT_EQ(vanilla.totalPoints, 75u);
    EXPECT_EQ(vanilla.sectionsPerBatch, 1u);  // 128/75 = 1
    
    // 高精度配置：2x2 → 9×9×9 = 729
    auto highPrec = SamplingConfigHelper::getHighPrecisionConfig();
    EXPECT_EQ(highPrec.cellWidth, 2u);
    EXPECT_EQ(highPrec.cellHeight, 2u);
    EXPECT_EQ(highPrec.pointsX, 9u);
    EXPECT_EQ(highPrec.pointsY, 9u);
    EXPECT_EQ(highPrec.pointsZ, 9u);
    EXPECT_EQ(highPrec.totalPoints, 729u);
    
    // 低精度配置：8x8 → 3×3×3 = 27
    auto lowPrec = SamplingConfigHelper::getLowPrecisionConfig();
    EXPECT_EQ(lowPrec.cellWidth, 8u);
    EXPECT_EQ(lowPrec.cellHeight, 8u);
    EXPECT_EQ(lowPrec.pointsX, 3u);
    EXPECT_EQ(lowPrec.pointsY, 3u);
    EXPECT_EQ(lowPrec.pointsZ, 3u);
    EXPECT_EQ(lowPrec.totalPoints, 27u);
    EXPECT_EQ(lowPrec.sectionsPerBatch, 4u);  // 128/27 = 4
    
    std::cout << "Vanilla: " << vanilla.pointsX << "x" << vanilla.pointsY << "x" 
              << vanilla.pointsZ << " = " << vanilla.totalPoints << " points" << std::endl;
    std::cout << "HighPrec: " << highPrec.pointsX << "x" << highPrec.pointsY << "x" 
              << highPrec.pointsZ << " = " << highPrec.totalPoints << " points" << std::endl;
    std::cout << "LowPrec: " << lowPrec.pointsX << "x" << lowPrec.pointsY << "x" 
              << lowPrec.pointsZ << " = " << lowPrec.totalPoints 
              << " points, batch=" << lowPrec.sectionsPerBatch << std::endl;
}

// 测试：坐标 LUT 生成
TEST_F(DynamicSamplingTest, CoordLUTGeneration) {
    auto config = SamplingConfigHelper::getVanillaConfig();
    auto lut = SamplingConfigHelper::generateCoordLUT(config);
    
    EXPECT_EQ(lut.size(), 75u);
    
    // 验证第一个点 (0,0,0)
    EXPECT_EQ(lut[0].x, 0u);
    EXPECT_EQ(lut[0].y, 0u);
    EXPECT_EQ(lut[0].z, 0u);
    
    // 验证 (1,0,0)
    EXPECT_EQ(lut[1].x, 1u);
    EXPECT_EQ(lut[1].y, 0u);
    EXPECT_EQ(lut[1].z, 0u);
    
    // 验证 (4,0,0) = 索引 4
    EXPECT_EQ(lut[4].x, 4u);
    EXPECT_EQ(lut[4].y, 0u);
    EXPECT_EQ(lut[4].z, 0u);
    
    // 验证 (0,1,0) = 索引 5 (strideY = 5)
    EXPECT_EQ(lut[5].x, 0u);
    EXPECT_EQ(lut[5].y, 1u);
    EXPECT_EQ(lut[5].z, 0u);
    
    // 验证 (0,0,1) = 索引 15 (strideZ = 15)
    EXPECT_EQ(lut[15].x, 0u);
    EXPECT_EQ(lut[15].y, 0u);
    EXPECT_EQ(lut[15].z, 1u);
    
    // 验证最后一个点 (4,2,4) = 索引 74
    EXPECT_EQ(lut[74].x, 4u);
    EXPECT_EQ(lut[74].y, 2u);
    EXPECT_EQ(lut[74].z, 4u);
    
    std::cout << "LUT size: " << lut.size() << " entries" << std::endl;
    std::cout << "First: (" << lut[0].x << "," << lut[0].y << "," << lut[0].z << ")" << std::endl;
    std::cout << "Last: (" << lut[74].x << "," << lut[74].y << "," << lut[74].z << ")" << std::endl;
}

// 测试：动态采样模式 shader 生成
TEST_F(DynamicSamplingTest, DynamicSamplingShaderGeneration) {
    // 配置采样网格
    IRCompilerConfig config;
    config.sampling = SamplingConfigHelper::getVanillaConfig();
    compiler->setConfig(config);
    
    auto ir = createConstantIR();
    auto result = compiler->compile(*ir);
    
    EXPECT_TRUE(result.success);
    
    // 验证生成了动态采样相关代码
    EXPECT_NE(result.glslCode.find("DensityConfig"), std::string::npos)
        << "Should have DensityConfig UBO";
    EXPECT_NE(result.glslCode.find("uDensityConfig"), std::string::npos)
        << "Should use uDensityConfig";
    EXPECT_NE(result.glslCode.find("uCoordLUT"), std::string::npos)
        << "Should have CoordLUT SSBO";
    EXPECT_NE(result.glslCode.find("batchSubIndex"), std::string::npos)
        << "Should have batch processing logic";
    EXPECT_NE(result.glslCode.find("local_size_x = 128"), std::string::npos)
        << "Should use 1D linear workgroup";
    
    std::cout << "=== Dynamic Sampling Mode GLSL (first 2000 chars) ===" << std::endl;
    std::cout << result.glslCode.substr(0, 2000) << std::endl;
}

// 测试：配置验证
TEST_F(DynamicSamplingTest, ConfigValidation) {
    std::string error;
    
    // 有效配置
    auto valid = SamplingConfigHelper::getVanillaConfig();
    EXPECT_TRUE(SamplingConfigHelper::validateConfig(valid, error));
    
    // 无效配置：非 2 的幂
    DensitySamplingConfig invalid1;
    invalid1.cellWidth = 3;  // 不是 2 的幂
    invalid1.cellHeight = 8;
    invalid1.recalculate();
    EXPECT_FALSE(SamplingConfigHelper::validateConfig(invalid1, error));
    EXPECT_NE(error.find("power of 2"), std::string::npos);
    
    // 无效配置：超出范围
    DensitySamplingConfig invalid2;
    invalid2.cellWidth = 32;  // 太大
    invalid2.cellHeight = 8;
    EXPECT_FALSE(SamplingConfigHelper::validateConfig(invalid2, error));
    
    std::cout << "Validation tests passed" << std::endl;
}

#else // !CRUST_USE_VULKAN

#include <gtest/gtest.h>

TEST(IRCompilerTest, VulkanDisabled) {
    std::cout << "[INFO] IR Compiler tests skipped - Vulkan not enabled" << std::endl;
    SUCCEED();
}

#endif // CRUST_USE_VULKAN
