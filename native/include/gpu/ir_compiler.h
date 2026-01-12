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
 * @brief 密度采样网格配置
 * 
 * 用于参数化采样点的 3D 网格布局，支持数据包动态配置。
 * 默认配置对应 Minecraft 原版的 4x8x4 单元格 (5×3×5 采样点)。
 */
struct DensitySamplingConfig {
    // === 基础配置 (来自 Data Pack) ===
    uint32_t cellWidth = 4;     // 单元格 X/Z 宽度 (必须是 2 的幂: 1,2,4,8,16)
    uint32_t cellHeight = 8;    // 单元格 Y 高度 (必须是 2 的幂: 1,2,4,8,16)
    
    // === 派生数据 (自动计算) ===
    uint32_t pointsX = 5;       // X 方向采样点数 (16/cellWidth + 1)
    uint32_t pointsY = 3;       // Y 方向采样点数 (16/cellHeight + 1)
    uint32_t pointsZ = 5;       // Z 方向采样点数 (16/cellWidth + 1)
    uint32_t strideY = 5;       // Y 方向步长 (pointsX)
    uint32_t strideZ = 15;      // Z 方向步长 (pointsX * pointsY)
    uint32_t totalPoints = 75;  // 总采样点数 (pointsX * pointsY * pointsZ)
    
    // === 批处理配置 ===
    uint32_t sectionsPerBatch = 1;  // 每个 WorkGroup 处理的 Section 数量
    uint32_t workGroupSize = 128;   // WorkGroup 大小 (1D 线性)
    
    /**
     * @brief 从 cellWidth/cellHeight 重新计算所有派生数据
     */
    void recalculate() {
        // 验证 2 的幂约束
        // 假设 cellWidth/Height 已经是 2 的幂 (1,2,4,8,16)
        pointsX = (16 / cellWidth) + 1;
        pointsY = (16 / cellHeight) + 1;
        pointsZ = (16 / cellWidth) + 1;  // 假设 X/Z 对称
        
        strideY = pointsX;
        strideZ = pointsX * pointsY;
        totalPoints = strideZ * pointsZ;
        
        // 计算批处理大小
        sectionsPerBatch = workGroupSize / totalPoints;
        if (sectionsPerBatch < 1) sectionsPerBatch = 1;
    }
    
    /**
     * @brief 检查配置是否有效
     */
    bool isValid() const {
        // 检查 2 的幂
        auto isPowerOf2 = [](uint32_t n) { return n > 0 && (n & (n - 1)) == 0; };
        if (!isPowerOf2(cellWidth) || !isPowerOf2(cellHeight)) return false;
        if (cellWidth > 16 || cellHeight > 16) return false;
        if (cellWidth < 1 || cellHeight < 1) return false;
        return true;
    }
};

/**
 * @brief IR 编译配置
 */
struct IRCompilerConfig {
    // === 采样配置 ===
    DensitySamplingConfig sampling;  // 动态采样网格配置
    
    // === 编译选项 ===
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
 * 
 * 扩展方法：
 * 使用 NodeGeneratorRegistry 注册自定义节点生成器
 * 使用 GLSLLibraryExtension 注入自定义 GLSL 库
 */
/**
 * @brief Y-invariant 缓存节点信息
 * 
 * 用于跟踪 FlatCache/Cache2D 节点，这些节点的子树只依赖 (x,z) 而不依赖 y。
 * 可以在 y=0 时预计算并存储到共享内存，供所有 y 层复用。
 */
struct Cache2DNodeInfo {
    uint32_t nodeIndex;       // 节点在 IR 中的索引
    uint32_t sharedMemSlot;   // 共享内存槽位索引
    generator::IRNodeType cacheType;  // FlatCache 或 Cache2D
};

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
    
    // 友元声明：允许 CodeGenContext 访问私有成员
    friend class CodeGenContext;

private:
    IRCompilerConfig m_config;
    
    // 编译状态
    std::stringstream m_code;           // 当前生成的代码
    uint32_t m_tempVarCounter = 0;      // 临时变量计数器
    std::unordered_map<uint32_t, std::string> m_nodeVarMap; // 节点 -> 变量名映射
    const generator::DensityIR* m_currentIR = nullptr;
    
    // Y-invariant 优化状态
    std::vector<Cache2DNodeInfo> m_cache2dNodes;  // 所有 FlatCache/Cache2D 节点
    bool m_inPhase2 = false;  // 当前是否在 Phase 2 (3D 计算阶段)
    
    // Beardifier 状态
    bool m_hasBeardifier = false;  // IR 中是否包含 Beardifier 节点
    
    // 代码生成
    void emitHeader();
    void emitBindings();
    void emitSharedMemoryDecls();  // 新增：生成共享内存声明
    void emitNoiseLibrary();
    void emitMainFunction();
    void emitFooter();
    
    // Y-invariant 分析
    void analyzeCache2DNodes();   // 新增：分析并收集 Cache2D 节点
    void emitPhase1Code();        // 新增：生成 Phase 1 (2D 预计算) 代码
    void emitPhase2Code();        // 新增：生成 Phase 2 (3D 计算) 代码
    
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
    std::string visitBeardifier(const generator::IRNode& node);  // Beardifier 支持
    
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
 * @brief 获取 PerlinSimplexNoise 专用函数 GLSL 代码
 * 包含多八度 2D Simplex Noise
 * 依赖于 uPerlinSimplex SSBO，只在有 PerlinSimplexNoise 节点时添加
 */
std::string getPerlinSimplexNoiseLibraryGLSL();

/**
 * @brief 获取 Beardifier 专用函数 GLSL 代码
 * 实现结构地形平滑算法 (Gaussian 衰减)
 * 依赖于 uBeardifier SSBO，只在有 Beardifier 节点时添加
 */
std::string getBeardifierLibraryGLSL();

/**
 * @brief 生成 Perlin 噪声查找的 GLSL 代码
 * 使用 SSBO 中的 permutation 表
 */
std::string getPerlinNoiseGLSL();

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
