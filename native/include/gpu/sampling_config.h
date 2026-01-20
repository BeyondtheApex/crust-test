/**
 * @file sampling_config.h
 * @brief 动态密度采样配置和辅助工具
 * 
 * 提供坐标 LUT 生成、配置验证等功能，
 * 用于支持数据包驱动的可配置采样网格。
 */

#pragma once

#include "ir_compiler.h"
#include <vector>
#include <cstdint>

namespace crust {
namespace gpu {

/**
 * @brief 坐标 LUT 条目 (匹配 GLSL uvec4)
 */
struct CoordLUTEntry {
    uint32_t x;     // 局部 X 网格索引 (0 to pointsX-1)
    uint32_t y;     // 局部 Y 网格索引 (0 to pointsY-1)
    uint32_t z;     // 局部 Z 网格索引 (0 to pointsZ-1)
    uint32_t pad;   // 填充到 16 bytes (对齐)
};

static_assert(sizeof(CoordLUTEntry) == 16, "CoordLUTEntry must be 16 bytes");

/**
 * @brief GPU 采样配置 UBO 布局 (匹配 GLSL DensityConfig)
 */
struct GpuDensityConfigUBO {
    uint32_t cellWidth;         // 单元格 X/Z 宽度
    uint32_t cellHeight;        // 单元格 Y 高度
    uint32_t pointsX;           // X 方向采样点数
    uint32_t pointsY;           // Y 方向采样点数
    uint32_t pointsZ;           // Z 方向采样点数
    uint32_t strideY;           // Y 方向步长
    uint32_t strideZ;           // Z 方向步长
    uint32_t totalPoints;       // 总采样点数
    uint32_t sectionsPerBatch;  // 每个 WorkGroup 处理的 Section 数
    uint32_t workGroupSize;     // WorkGroup 大小
    uint32_t _pad[2];           // 填充到 48 bytes
};

static_assert(sizeof(GpuDensityConfigUBO) == 48, "GpuDensityConfigUBO must be 48 bytes");

/**
 * @brief 采样配置辅助工具类
 */
class SamplingConfigHelper {
public:
    /**
     * @brief 生成坐标查找表
     * 
     * 预计算所有采样点的 (x, y, z) 网格坐标，
     * 避免在 GPU 上执行昂贵的整数除法。
     * 
     * @param config 采样配置
     * @return 坐标 LUT 条目数组
     */
    static std::vector<CoordLUTEntry> generateCoordLUT(const DensitySamplingConfig& config);
    
    /**
     * @brief 从 DensitySamplingConfig 创建 GPU UBO 数据
     * @param config 采样配置
     * @return UBO 数据结构
     */
    static GpuDensityConfigUBO createConfigUBO(const DensitySamplingConfig& config);
    
    /**
     * @brief 验证配置是否有效
     * @param config 采样配置
     * @param outError 错误信息输出
     * @return 是否有效
     */
    static bool validateConfig(const DensitySamplingConfig& config, std::string& outError);
    
    /**
     * @brief 从 Minecraft 格式解析采样配置
     * 
     * 将 cellWidth/cellHeight 转换为完整配置。
     * 例如：cellWidth=4, cellHeight=8 → 5×3×5 网格
     * 
     * Minecraft 约束: cellWidth/Height = noiseSize * 4
     * 其中 noiseSize ∈ [1, 4]
     * 实际有效值: 4, 8, 16 (12 不能整除 16)
     * 
     * @param cellWidth 单元格 X/Z 宽度 (4, 8, 16)
     * @param cellHeight 单元格 Y 高度 (4, 8, 16)
     * @param workGroupSize WorkGroup 大小 (默认 128)
     * @return 完整采样配置
     */
    static DensitySamplingConfig fromMinecraftFormat(
        uint32_t cellWidth, 
        uint32_t cellHeight,
        uint32_t workGroupSize = 128);
    
    /**
     * @brief 获取预定义的 Minecraft 原版配置 (Overworld)
     * @return 5×3×5 采样网格配置 (cellWidth=4, cellHeight=8)
     */
    static DensitySamplingConfig getVanillaConfig();
    
    /**
     * @brief 获取高精度配置 (最小单元格尺寸)
     * @return 5×5×5 采样网格配置 (cellWidth=4, cellHeight=4)
     */
    static DensitySamplingConfig getHighPrecisionConfig();
    
    /**
     * @brief 获取低精度配置 (用于远距离)
     * @return 3×3×3 采样网格配置 (cellWidth=8, cellHeight=8)
     */
    static DensitySamplingConfig getLowPrecisionConfig();
};

} // namespace gpu
} // namespace crust
