/**
 * @file ir_plugin.h
 * @brief IR 编译器插件系统
 * 
 * 提供可扩展的代码生成器接口，允许开发者：
 * 1. 注册自定义节点类型的 GLSL 代码生成器
 * 2. 注入自定义 GLSL 库函数
 * 3. 覆盖内置节点的代码生成逻辑
 * 
 * 设计原则：
 * - 不修改现有逻辑，只在外层包装
 * - 向后兼容：不注册任何插件时行为与原来完全一致
 * - 运行时扩展：可以在编译前动态添加生成器
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "generator/density_ir.h"
#include <string>
#include <functional>
#include <unordered_map>
#include <vector>
#include <memory>

namespace crust {
namespace gpu {

// 前向声明
class DensityIRCompiler;

// ============================================================================
// 代码生成上下文
// ============================================================================

/**
 * @brief 代码生成上下文
 * 
 * 提供给自定义生成器的工具接口，用于：
 * - 生成临时变量名
 * - 输出 GLSL 代码行
 * - 递归访问子节点
 * - 访问 IR 数据
 */
class CodeGenContext {
public:
    explicit CodeGenContext(DensityIRCompiler* compiler, uint32_t nodeIndex)
        : m_compiler(compiler), m_nodeIndex(nodeIndex) {}
    
    /**
     * @brief 生成唯一临时变量名 (v0, v1, v2...)
     */
    std::string newTempVar();
    
    /**
     * @brief 输出一行 GLSL 代码
     */
    void emit(const std::string& line);
    
    /**
     * @brief 输出注释
     */
    void emitComment(const std::string& comment);
    
    /**
     * @brief 递归访问子节点，返回其结果变量名
     * @param nodeIdx 子节点索引
     * @return 该节点计算结果的变量名
     */
    std::string visitChild(uint32_t nodeIdx);
    
    /**
     * @brief 获取当前 IR 数据
     */
    const generator::DensityIR& getIR() const;
    
    /**
     * @brief 获取节点
     */
    const generator::IRNode& getNode(uint32_t idx) const;

    /**
     * @brief 当前正在生成的节点索引
     */
    uint32_t currentNodeIndex() const { return m_nodeIndex; }

    /**
     * @brief 访问底层编译器服务。
     *
     * 内置生成器用它复用经过验证的复杂节点生成逻辑；外部插件通常只
     * 需要 newTempVar/emit/visitChild/getIR。
     */
    DensityIRCompiler& compiler() { return *m_compiler; }
    const DensityIRCompiler& compiler() const { return *m_compiler; }

    bool isInPhase2() const;
    bool isInPhase1Interp() const;
    bool isInBiomePhase() const;
    bool isStandaloneBody() const;
    bool isBeardifierEnabled() const;
    uint32_t noiseIndexOffset() const;

    std::string emitCache2DNode(const generator::IRNode& node);
    std::string emitInterpolatedNode(const generator::IRNode& node);
    std::string emitCacheAllInCellNode(const generator::IRNode& node);
    std::string emitCacheOnceNode(const generator::IRNode& node);

    using NodeVarMapSnapshot = std::unordered_map<uint32_t, std::string>;
    NodeVarMapSnapshot snapshotNodeCache() const;
    void clearNodeCache();
    void restoreNodeCache(NodeVarMapSnapshot snapshot);
    
private:
    DensityIRCompiler* m_compiler;
    uint32_t m_nodeIndex;
};

// ============================================================================
// 代码生成器接口
// ============================================================================

/**
 * @brief 节点代码生成器接口
 * 
 * 实现此接口以支持自定义节点类型的 GLSL 代码生成。
 * 
 * 示例:
 * @code
 * class MyCustomNodeGenerator : public INodeCodeGenerator {
 * public:
 *     std::string generate(const IRNode& node, CodeGenContext& ctx) override {
 *         std::string var = ctx.newTempVar();
 *         std::string input = ctx.visitChild(node.child1);
 *         ctx.emit("    float " + var + " = myCustomFunc(" + input + ");");
 *         return var;
 *     }
 *     
 *     std::string getRequiredGLSL() override {
 *         return "float myCustomFunc(float x) { return x * 2.0; }";
 *     }
 * };
 * @endcode
 */
class INodeCodeGenerator {
public:
    virtual ~INodeCodeGenerator() = default;
    
    /**
     * @brief 生成节点的 GLSL 代码
     * @param node 要处理的 IR 节点
     * @param ctx 代码生成上下文
     * @return 存储节点计算结果的变量名
     */
    virtual std::string generate(const generator::IRNode& node, CodeGenContext& ctx) = 0;
    
    /**
     * @brief 返回此生成器需要的 GLSL 库代码
     * 
     * 如果此生成器需要自定义函数，在这里返回。
     * 会被添加到 shader 的函数库区域。
     * 
     * @return GLSL 代码字符串，如果不需要则返回空字符串
     */
    virtual std::string getRequiredGLSL() { return ""; }
    
    /**
     * @brief 获取生成器名称（用于调试）
     */
    virtual std::string getName() const { return "UnnamedGenerator"; }
};

// ============================================================================
// 代码生成器注册表
// ============================================================================

/**
 * @brief 节点代码生成器注册表
 * 
 * 管理节点类型到代码生成器的映射。
 * 支持：
 * - 注册自定义节点类型的生成器
 * - 覆盖内置节点类型的生成器
 * - 查询已注册的生成器
 */
class NodeGeneratorRegistry {
public:
    using GeneratorPtr = std::shared_ptr<INodeCodeGenerator>;
    using GeneratorFactory = std::function<GeneratorPtr()>;
    
    /**
     * @brief 获取全局单例
     */
    static NodeGeneratorRegistry& instance();
    
    /**
     * @brief 注册节点类型的代码生成器
     * @param typeId 节点类型 ID (可以是现有类型或自定义类型)
     * @param generator 代码生成器实例
     * @param override 是否覆盖已有生成器
     * @return 是否注册成功
     */
    bool registerGenerator(uint8_t typeId, GeneratorPtr generator, bool override = false);
    
    /**
     * @brief 注册节点类型的代码生成器工厂
     * @param typeId 节点类型 ID
     * @param factory 生成器工厂函数
     * @param override 是否覆盖已有
     */
    bool registerFactory(uint8_t typeId, GeneratorFactory factory, bool override = false);
    
    /**
     * @brief 获取节点类型的生成器
     * @param typeId 节点类型 ID
     * @return 生成器指针，如果未注册则返回 nullptr
     */
    GeneratorPtr getGenerator(uint8_t typeId);
    
    /**
     * @brief 检查是否有注册的生成器
     */
    bool hasGenerator(uint8_t typeId) const;
    
    /**
     * @brief 获取所有注册的自定义 GLSL 库代码
     */
    std::vector<std::string> getCustomGLSLLibraries();
    
    /**
     * @brief 清除所有注册（用于测试）
     */
    void clear();
    
private:
    NodeGeneratorRegistry() = default;
    
    std::unordered_map<uint8_t, GeneratorPtr> m_generators;
    std::unordered_map<uint8_t, GeneratorFactory> m_factories;
    mutable std::vector<GeneratorPtr> m_instantiatedGenerators;
};

// ============================================================================
// GLSL 库扩展点
// ============================================================================

/**
 * @brief GLSL 库扩展管理器
 * 
 * 允许注入自定义 GLSL 函数库代码。
 */
class GLSLLibraryExtension {
public:
    /**
     * @brief 获取全局单例
     */
    static GLSLLibraryExtension& instance();
    
    /**
     * @brief 添加自定义 GLSL 库代码
     * @param name 库名称（用于去重和调试）
     * @param glslCode GLSL 代码
     */
    void addLibrary(const std::string& name, const std::string& glslCode);
    
    /**
     * @brief 移除自定义库
     */
    void removeLibrary(const std::string& name);
    
    /**
     * @brief 获取所有自定义库代码（已合并）
     */
    std::string getAllCustomLibraries() const;
    
    /**
     * @brief 清除所有自定义库
     */
    void clear();
    
private:
    GLSLLibraryExtension() = default;
    
    std::unordered_map<std::string, std::string> m_libraries;
};

// ============================================================================
// 便捷宏
// ============================================================================

/**
 * @brief 注册自定义节点生成器
 * 
 * 使用示例:
 * @code
 * CRUST_REGISTER_NODE_GENERATOR(100, MyCustomGenerator);
 * @endcode
 */
#define CRUST_REGISTER_NODE_GENERATOR(typeId, GeneratorClass) \
    static bool _registered_##GeneratorClass = []() { \
        return crust::gpu::NodeGeneratorRegistry::instance().registerGenerator( \
            typeId, std::make_shared<GeneratorClass>()); \
    }()

/**
 * @brief 添加自定义 GLSL 库
 * 
 * 使用示例:
 * @code
 * CRUST_ADD_GLSL_LIBRARY("mylib", R"(
 *     float myFunc(float x) { return x * 2.0; }
 * )");
 * @endcode
 */
#define CRUST_ADD_GLSL_LIBRARY(name, code) \
    static bool _glsl_lib_##name = []() { \
        crust::gpu::GLSLLibraryExtension::instance().addLibrary(#name, code); \
        return true; \
    }()

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
