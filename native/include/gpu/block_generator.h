/**
 * @file block_generator.h
 * @brief GPU 方块生成器 - 阶段 2: 插值 + 方块决定
 * 
 * 流程:
 *   阶段 1 (采样 Kernel) → DensitySamples (75 floats/section)
 *   阶段 2 (本模块)      → BlockData (4096 bytes/section)
 * 
 * 核心设计:
 *   - 读取预计算的密度采样点 (5×3×5 = 75 floats)
 *   - 现场三线性插值到方块位置 (16×16×16)
 *   - 立即决定方块类型 (density > 0 ? STONE : AIR)
 *   - 不存储中间密度，只存储最终方块 ID
 * 
 * 优势:
 *   - 噪声计算不重复 (采样阶段已去重)
 *   - 省显存 (75 floats << 4096 floats)
 *   - 采样点常驻 L1 Cache (75 floats = 300 bytes)
 */

#pragma once

#include "sampling_config.h"
#include "GpuCommon.h"
#include <string>
#include <vector>
#include <cstdint>

namespace crust {
namespace gpu {

// ============================================================================
// 方块类型定义
// ============================================================================

/// @brief 基础方块类型 (用于地形生成)
enum class BlockType : uint8_t {
    Air = 0,        ///< 空气
    Stone = 1,      ///< 石头 (density > 0)
    Water = 2,      ///< 水 (density <= 0 且 y < seaLevel)
    Bedrock = 3,    ///< 基岩 (y == minY)
    DeepSlate = 4,  ///< 深板岩 (y < 0 且 density > 0)
    // ... 更多类型可扩展
};

// ============================================================================
// GPU 方块生成配置 UBO
// ============================================================================

/// @brief GPU 端使用的方块生成配置 (匹配 GLSL)
/// @note 必须是 std140 布局对齐 (16 bytes 边界)
struct alignas(16) GpuBlockGenConfigUBO {
    // 采样配置 (从 DensitySamplingConfig 复制)
    uint32_t cellWidth;         ///< 单元格 X/Z 宽度
    uint32_t cellHeight;        ///< 单元格 Y 高度
    uint32_t pointsX;           ///< X 方向采样点数
    uint32_t pointsY;           ///< Y 方向采样点数
    
    uint32_t pointsZ;           ///< Z 方向采样点数
    uint32_t strideY;           ///< Y 方向步长 (pointsX)
    uint32_t strideZ;           ///< Z 方向步长 (pointsX * pointsY)
    uint32_t totalPoints;       ///< 总采样点数
    
    // 世界参数
    int32_t seaLevel;           ///< 海平面高度 (默认 63)
    int32_t minY;               ///< 最小 Y 坐标 (默认 -64)
    int32_t deepSlateY;         ///< 深板岩层顶部 Y (默认 0)
    uint32_t _pad;
};

static_assert(sizeof(GpuBlockGenConfigUBO) == 48, 
    "GpuBlockGenConfigUBO must be 48 bytes for std140");

// ============================================================================
// 方块生成器 Shader 编译器
// ============================================================================

/// @brief 方块生成器 Shader 编译选项
struct BlockGenCompileOptions {
    bool enableDeepSlate = true;    ///< 是否在 y<0 时使用深板岩
    bool enableBedrock = true;      ///< 是否在 minY 生成基岩
    bool enableWater = true;        ///< 是否在海平面以下生成水
    bool usePaletteOutput = false;  ///< 是否使用调色板索引输出 (否则直接输出 BlockType)
};

/**
 * @brief 方块生成器 Shader 编译器
 * 
 * 生成阶段 2 的 GLSL 代码:
 *   - 读取 DensitySamples (阶段 1 输出)
 *   - 三线性插值
 *   - 输出 BlockData
 */
class BlockGeneratorCompiler {
public:
    BlockGeneratorCompiler() = default;
    
    /**
     * @brief 编译方块生成 Shader
     * 
     * @param samplingConfig 采样配置 (与阶段 1 一致)
     * @param options 编译选项
     * @return GLSL 源代码
     */
    std::string compile(
        const DensitySamplingConfig& samplingConfig,
        const BlockGenCompileOptions& options = {}
    );

private:
    // 代码生成辅助
    void emitHeader();
    void emitBindings();
    void emitInterpolationFunctions();
    void emitBlockDecisionFunction(const BlockGenCompileOptions& options);
    void emitMainFunction(const DensitySamplingConfig& config);
    
    void emit(const std::string& line);
    void emitComment(const std::string& comment);
    
    std::string m_code;
};

// ============================================================================
// 辅助函数
// ============================================================================

/**
 * @brief 创建方块生成配置
 */
GpuBlockGenConfigUBO createBlockGenConfig(
    const DensitySamplingConfig& samplingConfig,
    int32_t seaLevel = 63,
    int32_t minY = -64,
    int32_t deepSlateY = 0
);

} // namespace gpu
} // namespace crust
