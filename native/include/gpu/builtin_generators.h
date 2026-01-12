/**
 * @file builtin_generators.h
 * @brief 内置节点生成器 - 用于插件化测试
 * 
 * 这些生成器与原始 visitXxx 函数逻辑完全一致，
 * 用于验证插件系统的正确性。
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "gpu/ir_plugin.h"
#include "generator/density_ir.h"
#include <sstream>
#include <iomanip>

namespace crust {
namespace gpu {
namespace builtin {

// ============================================================================
// AddGenerator - 加法节点生成器
// ============================================================================

/**
 * @brief 加法节点代码生成器
 * 
 * 生成: float vN = left + right;
 */
class AddGenerator : public INodeCodeGenerator {
public:
    std::string generate(const generator::IRNode& node, CodeGenContext& ctx) override {
        // 先递归处理两个子节点
        std::string leftVar = ctx.visitChild(node.child1);
        std::string rightVar = ctx.visitChild(node.child2);
        std::string var = ctx.newTempVar();
        
        ctx.emit("    float " + var + " = " + leftVar + " + " + rightVar + ";");
        return var;
    }
    
    std::string getName() const override {
        return "AddGenerator";
    }
};

// ============================================================================
// MulGenerator - 乘法节点生成器
// ============================================================================

class MulGenerator : public INodeCodeGenerator {
public:
    std::string generate(const generator::IRNode& node, CodeGenContext& ctx) override {
        std::string leftVar = ctx.visitChild(node.child1);
        std::string rightVar = ctx.visitChild(node.child2);
        std::string var = ctx.newTempVar();
        
        ctx.emit("    float " + var + " = " + leftVar + " * " + rightVar + ";");
        return var;
    }
    
    std::string getName() const override {
        return "MulGenerator";
    }
};

// ============================================================================
// MinGenerator - 最小值节点生成器
// ============================================================================

class MinGenerator : public INodeCodeGenerator {
public:
    std::string generate(const generator::IRNode& node, CodeGenContext& ctx) override {
        std::string leftVar = ctx.visitChild(node.child1);
        std::string rightVar = ctx.visitChild(node.child2);
        std::string var = ctx.newTempVar();
        
        ctx.emit("    float " + var + " = min(" + leftVar + ", " + rightVar + ");");
        return var;
    }
    
    std::string getName() const override {
        return "MinGenerator";
    }
};

// ============================================================================
// MaxGenerator - 最大值节点生成器
// ============================================================================

class MaxGenerator : public INodeCodeGenerator {
public:
    std::string generate(const generator::IRNode& node, CodeGenContext& ctx) override {
        std::string leftVar = ctx.visitChild(node.child1);
        std::string rightVar = ctx.visitChild(node.child2);
        std::string var = ctx.newTempVar();
        
        ctx.emit("    float " + var + " = max(" + leftVar + ", " + rightVar + ");");
        return var;
    }
    
    std::string getName() const override {
        return "MaxGenerator";
    }
};

// ============================================================================
// ConstantGenerator - 常量节点生成器
// ============================================================================

class ConstantGenerator : public INodeCodeGenerator {
public:
    std::string generate(const generator::IRNode& node, CodeGenContext& ctx) override {
        std::string var = ctx.newTempVar();
        
        // 使用 std::setprecision 保证浮点精度
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(8) << node.data.constant.value;
        
        ctx.emit("    float " + var + " = " + oss.str() + ";");
        return var;
    }
    
    std::string getName() const override {
        return "ConstantGenerator";
    }
};

// ============================================================================
// 辅助函数：注册所有内置生成器
// ============================================================================

/**
 * @brief 注册指定的内置生成器
 * 
 * 用于测试：可以选择性地将某些节点类型切换到插件模式
 * 
 * @param types 要注册的节点类型列表
 */
inline void registerBuiltinGenerators(std::initializer_list<generator::IRNodeType> types) {
    auto& reg = NodeGeneratorRegistry::instance();
    
    for (auto type : types) {
        switch (type) {
            case generator::IRNodeType::Add:
                reg.registerGenerator(static_cast<uint8_t>(type), 
                    std::make_shared<AddGenerator>(), true);
                break;
            case generator::IRNodeType::Mul:
                reg.registerGenerator(static_cast<uint8_t>(type), 
                    std::make_shared<MulGenerator>(), true);
                break;
            case generator::IRNodeType::Min:
                reg.registerGenerator(static_cast<uint8_t>(type), 
                    std::make_shared<MinGenerator>(), true);
                break;
            case generator::IRNodeType::Max:
                reg.registerGenerator(static_cast<uint8_t>(type), 
                    std::make_shared<MaxGenerator>(), true);
                break;
            case generator::IRNodeType::Constant:
                reg.registerGenerator(static_cast<uint8_t>(type), 
                    std::make_shared<ConstantGenerator>(), true);
                break;
            default:
                // 其他类型暂不支持
                break;
        }
    }
}

} // namespace builtin
} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
