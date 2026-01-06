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

#else // !CRUST_USE_VULKAN

#include <gtest/gtest.h>

TEST(IRCompilerTest, VulkanDisabled) {
    std::cout << "[INFO] IR Compiler tests skipped - Vulkan not enabled" << std::endl;
    SUCCEED();
}

#endif // CRUST_USE_VULKAN
