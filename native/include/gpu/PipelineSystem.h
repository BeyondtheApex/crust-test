/**
 * @file PipelineSystem.h
 * @brief 管线系统 - Shader 编译与 Pipeline 管理
 * 
 * PipelineSystem 负责：
 * 1. GLSL -> SPIR-V 运行时编译（通过 shaderc）
 * 2. Compute Pipeline 构建与缓存
 * 3. Pipeline Layout 管理
 * 4. 特化常量（Specialization Constants）支持
 */

#pragma once

#include "GpuCommon.h"
#include "VulkanCore.h"

#ifdef CRUST_USE_VULKAN

#include <unordered_map>
#include <mutex>

namespace crust {
namespace gpu {

// ============================================================================
// Shader 编译相关
// ============================================================================

/**
 * @brief Shader 类型
 */
enum class ShaderType {
    Compute,    // Compute Shader
    Vertex,     // Vertex Shader (未来可能需要)
    Fragment    // Fragment Shader (未来可能需要)
};

/**
 * @brief Shader 编译结果
 */
struct ShaderCompileResult {
    bool success = false;
    std::vector<uint32_t> spirvCode;    // SPIR-V 字节码
    std::string errorMessage;            // 错误信息（如果失败）
};

/**
 * @brief Shader 编译器
 * 
 * 封装 shaderc 库，提供运行时 GLSL 编译。
 */
class ShaderCompiler {
public:
    ShaderCompiler() = default;
    ~ShaderCompiler() = default;
    
    /**
     * @brief 编译 GLSL 代码为 SPIR-V
     * @param glslCode GLSL 源代码
     * @param shaderType Shader 类型
     * @param entryPoint 入口点名称（默认 "main"）
     * @return 编译结果
     */
    ShaderCompileResult compile(
        const std::string& glslCode,
        ShaderType shaderType,
        const std::string& entryPoint = "main");
    
    /**
     * @brief 使用 shaderc 库编译 (内部方法)
     */
    ShaderCompileResult compileWithShaderc(
        const std::string& glslCode,
        ShaderType shaderType,
        const std::string& entryPoint = "main");
    
    /**
     * @brief 从文件编译
     * @param filePath 文件路径
     * @param shaderType Shader 类型
     * @return 编译结果
     */
    ShaderCompileResult compileFromFile(
        const std::string& filePath,
        ShaderType shaderType);
    
    /**
     * @brief 创建 Shader Module
     * @param spirvCode SPIR-V 字节码
     * @param outModule 输出 Shader Module
     * @return 操作结果
     */
    GpuResult createShaderModule(
        const std::vector<uint32_t>& spirvCode,
        VkShaderModule* outModule);
    
    /**
     * @brief 销毁 Shader Module
     */
    void destroyShaderModule(VkShaderModule module);
};

// ============================================================================
// 特化常量
// ============================================================================

/**
 * @brief 特化常量条目
 */
struct SpecConstantEntry {
    uint32_t constantId;    // 常量 ID
    uint32_t offset;        // 数据偏移
    size_t size;            // 数据大小
};

/**
 * @brief 特化常量管理器
 * 
 * 管理 Compute Shader 的特化常量，用于：
 * - 噪声 Octave 数量
 * - 工作组大小
 * - 其他编译时常量
 */
class SpecConstantManager {
public:
    SpecConstantManager() = default;
    
    /**
     * @brief 清空所有常量
     */
    void clear();
    
    /**
     * @brief 添加 int32 常量
     */
    void addInt32(uint32_t id, int32_t value);
    
    /**
     * @brief 添加 uint32 常量
     */
    void addUint32(uint32_t id, uint32_t value);
    
    /**
     * @brief 添加 float 常量
     */
    void addFloat(uint32_t id, float value);
    
    /**
     * @brief 获取特化信息
     * @param outInfo 输出特化信息
     */
    void getSpecializationInfo(VkSpecializationInfo* outInfo) const;
    
    /**
     * @brief 计算哈希值（用于管线缓存）
     */
    size_t hash() const;
    
private:
    std::vector<SpecConstantEntry> m_entries;
    std::vector<uint8_t> m_data;
    mutable std::vector<VkSpecializationMapEntry> m_mapEntries;
};

// ============================================================================
// Pipeline Layout
// ============================================================================

/**
 * @brief Pipeline Layout 配置
 */
struct PipelineLayoutConfig {
    std::vector<VkDescriptorSetLayout> setLayouts;
    std::vector<VkPushConstantRange> pushConstants;
    
    size_t hash() const;
};

/**
 * @brief Pipeline 配置
 */
struct ComputePipelineConfig {
    VkShaderModule shaderModule = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    const SpecConstantManager* specConstants = nullptr;
    const char* entryPoint = "main";
    
    size_t hash() const;
};

// ============================================================================
// Pipeline 系统主类
// ============================================================================

/**
 * @brief 管线系统
 * 
 * 管理 Compute Pipeline 的创建、缓存和复用。
 */
class PipelineSystem {
public:
    /**
     * @brief 获取单例实例
     */
    static PipelineSystem& instance();
    
    /**
     * @brief 初始化管线系统
     * @return 操作结果
     */
    GpuResult initialize();
    
    /**
     * @brief 关闭管线系统
     */
    void shutdown();
    
    /**
     * @brief 检查是否已初始化
     */
    bool isInitialized() const { return m_initialized; }
    
    // ========================================================================
    // Shader 编译
    // ========================================================================
    
    /**
     * @brief 获取 Shader 编译器
     */
    ShaderCompiler& getShaderCompiler() { return m_shaderCompiler; }
    
    // ========================================================================
    // Pipeline Layout
    // ========================================================================
    
    /**
     * @brief 创建 Pipeline Layout
     * @param config 配置
     * @param outLayout 输出 Layout
     * @return 操作结果
     */
    GpuResult createPipelineLayout(const PipelineLayoutConfig& config, VkPipelineLayout* outLayout);
    
    /**
     * @brief 获取或创建 Pipeline Layout（带缓存）
     * @param config 配置
     * @param outLayout 输出 Layout
     * @return 操作结果
     */
    GpuResult getOrCreatePipelineLayout(const PipelineLayoutConfig& config, VkPipelineLayout* outLayout);
    
    /**
     * @brief 销毁 Pipeline Layout
     */
    void destroyPipelineLayout(VkPipelineLayout layout);
    
    // ========================================================================
    // Compute Pipeline
    // ========================================================================
    
    /**
     * @brief 创建 Compute Pipeline
     * @param config 配置
     * @param outPipeline 输出 Pipeline
     * @return 操作结果
     */
    GpuResult createComputePipeline(const ComputePipelineConfig& config, VkPipeline* outPipeline);
    
    /**
     * @brief 获取或创建 Compute Pipeline（带缓存）
     * @param config 配置
     * @param outPipeline 输出 Pipeline
     * @return 操作结果
     */
    GpuResult getOrCreateComputePipeline(const ComputePipelineConfig& config, VkPipeline* outPipeline);
    
    /**
     * @brief 销毁 Pipeline
     */
    void destroyPipeline(VkPipeline pipeline);
    
    // ========================================================================
    // Pipeline 缓存
    // ========================================================================
    
    /**
     * @brief 保存 Pipeline 缓存到文件
     * @param filePath 文件路径
     * @return 操作结果
     */
    GpuResult savePipelineCache(const std::string& filePath);
    
    /**
     * @brief 从文件加载 Pipeline 缓存
     * @param filePath 文件路径
     * @return 操作结果
     */
    GpuResult loadPipelineCache(const std::string& filePath);
    
private:
    PipelineSystem() = default;
    ~PipelineSystem();
    
    PipelineSystem(const PipelineSystem&) = delete;
    PipelineSystem& operator=(const PipelineSystem&) = delete;
    
    bool m_initialized = false;
    
    ShaderCompiler m_shaderCompiler;
    VkPipelineCache m_pipelineCache = VK_NULL_HANDLE;
    
    // Layout 缓存
    std::unordered_map<size_t, VkPipelineLayout> m_layoutCache;
    std::mutex m_layoutCacheMutex;
    
    // Pipeline 缓存
    std::unordered_map<size_t, VkPipeline> m_pipelineCache_map;
    std::mutex m_pipelineCacheMutex;
};

// ============================================================================
// 便捷创建函数
// ============================================================================

/**
 * @brief 创建标准 Compute Pipeline Layout（1个 Storage Buffer 输出 + Push Constants）
 */
GpuResult createStandardComputeLayout(
    uint32_t pushConstantSize,
    VkDescriptorSetLayout* outSetLayout,
    VkPipelineLayout* outPipelineLayout);

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
