/**
 * @file ir_compiler.h
 * @brief DensityIR → GLSL 编译器
 * 
 * 将 Java 端的 DensityIR 编译为 GLSL Compute Shader。
 * 采用专用 Shader 策略，为每个 IR 生成专门的线性代码。
 * 
 * 设计原则：
 * 1. SSA 风格：每个节点生成唯一的临时变量 (v0, v1, v2...)
 * 2. 常量内联：NoiseParams 等参数直接编译为 GLSL 字面量
 * 3. 噪声表分离：Permutation Table 通过 SSBO 传入
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "generator/density_ir.h"
#include "gpu/GpuCommon.h"
#include <string>
#include <sstream>
#include <vector>
#include <unordered_map>

namespace crust {
namespace gpu {

// ============================================================================
// 编译选项
// ============================================================================

/**
 * @brief IR 编译配置
 */
struct IRCompilerConfig {
    uint32_t workGroupSizeX = 8;    // 工作组 X 大小
    uint32_t workGroupSizeY = 8;    // 工作组 Y 大小
    uint32_t workGroupSizeZ = 8;    // 工作组 Z 大小
    bool emitDebugComments = true;  // 生成调试注释
    bool optimizeConstants = true;  // 常量折叠优化
    bool inlineNoise = false;       // 内联噪声函数（目前暂不支持）
};

// ============================================================================
// 编译结果
// ============================================================================

/**
 * @brief IR 编译结果
 */
struct IRCompileResult {
    bool success = false;               // 是否成功
    std::string glslCode;               // 生成的 GLSL 代码
    std::string errorMessage;           // 错误信息
    
    // 资源需求
    uint32_t noiseBindingCount = 0;     // 需要的噪声 binding 数量
    uint32_t splineDataSize = 0;        // 需要的 Spline 数据大小
    bool needsPermutationTable = false; // 是否需要 permutation 表
    
    // 统计信息
    uint32_t nodeCount = 0;             // 处理的节点数量
    uint32_t tempVarCount = 0;          // 生成的临时变量数量
};

// ============================================================================
// 编译器主类
// ============================================================================

/**
 * @brief DensityIR → GLSL 编译器
 * 
 * 使用方法：
 * 1. 创建编译器实例
 * 2. 调用 compile() 传入 DensityIR
 * 3. 获取生成的 GLSL 代码
 */
class DensityIRCompiler {
public:
    DensityIRCompiler() = default;
    explicit DensityIRCompiler(const IRCompilerConfig& config) : m_config(config) {}
    
    /**
     * @brief 编译 DensityIR 到 GLSL
     * @param ir DensityIR 对象
     * @return 编译结果
     */
    IRCompileResult compile(const generator::DensityIR& ir);
    
    /**
     * @brief 获取/设置配置
     */
    const IRCompilerConfig& getConfig() const { return m_config; }
    void setConfig(const IRCompilerConfig& config) { m_config = config; }
    
    /**
     * @brief 获取节点数量
     */
    uint32_t getNodeCount() const { 
        return m_currentIR ? static_cast<uint32_t>(m_currentIR->nodes.size()) : 0; 
    }
    
    /**
     * @brief 获取节点
     */
    const generator::IRNode& getNode(uint32_t idx) const { 
        return m_currentIR->nodes[idx]; 
    }
    
private:
    IRCompilerConfig m_config;
    
    // 编译状态
    std::stringstream m_code;           // 当前生成的代码
    uint32_t m_tempVarCounter = 0;      // 临时变量计数器
    std::unordered_map<uint32_t, std::string> m_nodeVarMap; // 节点 -> 变量名映射
    const generator::DensityIR* m_currentIR = nullptr;
    
    // 代码生成
    void emitHeader();
    void emitBindings();
    void emitNoiseLibrary();
    void emitMainFunction();
    void emitFooter();
    
    /**
     * @brief 访问并编译一个节点
     * @param nodeIdx 节点索引
     * @return 该节点结果的变量名 (如 "v3")
     */
    std::string visitNode(uint32_t nodeIdx);
    
    // 各类型节点的访问者
    std::string visitConstant(const generator::IRNode& node);
    std::string visitYClampedGradient(const generator::IRNode& node);
    std::string visitUnaryOp(const generator::IRNode& node);
    std::string visitBinaryOp(const generator::IRNode& node);
    std::string visitClamp(const generator::IRNode& node);
    std::string visitNoise(const generator::IRNode& node);
    std::string visitRangeChoice(const generator::IRNode& node);
    std::string visitSpline(const generator::IRNode& node);
    std::string visitCache(const generator::IRNode& node);
    
    // 新增访问者
    std::string visitBlendAlpha(const generator::IRNode& node);
    std::string visitBlendOffset(const generator::IRNode& node);
    std::string visitShift(const generator::IRNode& node);
    std::string visitWeirdScaled(const generator::IRNode& node);
    std::string visitEndIsland(const generator::IRNode& node);
    std::string visitReference(const generator::IRNode& node);
    std::string visitBlendDensity(const generator::IRNode& node);
    
    // 辅助方法
    std::string newTempVar();
    void emit(const std::string& line);
    void emitComment(const std::string& comment);
    std::string nodeTypeToString(generator::IRNodeType type);
};

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 获取噪声公共库 GLSL 代码
 * 包含 hash, grad, lerp, perlinNoise 等基础函数
 */
std::string getNoiseLibraryGLSL();

/**
 * @brief 获取 BlendedNoise 专用采样函数 GLSL 代码
 * 依赖于 uBlendedNoise SSBO，只在有 BlendedNoise 节点时添加
 */
std::string getBlendedNoiseLibraryGLSL();

/**
 * @brief 获取 EndIsland 专用函数 GLSL 代码
 * 包含 SimplexNoise2D 和 getEndIslandHeight
 * 依赖于 uEndIsland SSBO，只在有 EndIsland 节点时添加
 */
std::string getEndIslandLibraryGLSL();

/**
 * @brief 生成 Perlin 噪声查找的 GLSL 代码
 * 使用 SSBO 中的 permutation 表
 */
std::string getPerlinNoiseGLSL();

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
