/**
 * @file sampling_config.cpp
 * @brief 动态密度采样配置实现
 */

#include "gpu/sampling_config.h"
#include <cmath>
#include <sstream>

namespace crust {
namespace gpu {

// ============================================================================
// 坐标 LUT 生成
// ============================================================================

std::vector<CoordLUTEntry> SamplingConfigHelper::generateCoordLUT(
    const DensitySamplingConfig& config) {
    
    std::vector<CoordLUTEntry> lut;
    lut.reserve(config.totalPoints);
    
    // 遍历所有采样点，预计算 (x, y, z) 坐标
    // 线性索引 i 映射到 3D 坐标：
    //   z = i / (pointsX * pointsY)
    //   y = (i % (pointsX * pointsY)) / pointsX
    //   x = i % pointsX
    for (uint32_t i = 0; i < config.totalPoints; ++i) {
        CoordLUTEntry entry;
        entry.z = i / config.strideZ;
        uint32_t rem = i % config.strideZ;
        entry.y = rem / config.strideY;
        entry.x = rem % config.strideY;
        entry.pad = 0;
        
        lut.push_back(entry);
    }
    
    return lut;
}

// ============================================================================
// GPU UBO 创建
// ============================================================================

GpuDensityConfigUBO SamplingConfigHelper::createConfigUBO(
    const DensitySamplingConfig& config) {
    
    GpuDensityConfigUBO ubo{};
    ubo.cellWidth = config.cellWidth;
    ubo.cellHeight = config.cellHeight;
    ubo.pointsX = config.pointsX;
    ubo.pointsY = config.pointsY;
    ubo.pointsZ = config.pointsZ;
    ubo.strideY = config.strideY;
    ubo.strideZ = config.strideZ;
    ubo.totalPoints = config.totalPoints;
    ubo.sectionsPerBatch = config.sectionsPerBatch;
    ubo.workGroupSize = config.workGroupSize;
    ubo._pad[0] = 0;
    ubo._pad[1] = 0;
    
    return ubo;
}

// ============================================================================
// 配置验证
// ============================================================================

bool SamplingConfigHelper::validateConfig(
    const DensitySamplingConfig& config, 
    std::string& outError) {
    
    // Minecraft 约束: cellWidth/Height = noiseSize * 4
    // 其中 noiseSize ∈ [1, 4], 因此有效值为 4, 8, 12, 16
    // 但是 16 必须能被 cellWidth/Height 整除才能正确分割 section
    // 所以实际有效值为 4, 8, 16 (12 不行因为 16 % 12 != 0)
    auto isValidCellSize = [](uint32_t n) {
        // 有效值: 4, 8, 16 (必须整除 16)
        return (n == 4 || n == 8 || n == 16);
    };
    
    std::ostringstream err;
    
    // 检查 cellWidth
    if (!isValidCellSize(config.cellWidth)) {
        err << "cellWidth must be 4, 8, or 16 (noiseSize * 4 where 16 % cellWidth == 0), got " 
            << config.cellWidth;
        outError = err.str();
        return false;
    }
    
    // 检查 cellHeight
    if (!isValidCellSize(config.cellHeight)) {
        err << "cellHeight must be 4, 8, or 16 (noiseSize * 4 where 16 % cellHeight == 0), got " 
            << config.cellHeight;
        outError = err.str();
        return false;
    }
    
    // 检查派生值的一致性
    uint32_t expectedPointsX = (16 / config.cellWidth) + 1;
    uint32_t expectedPointsY = (16 / config.cellHeight) + 1;
    uint32_t expectedPointsZ = expectedPointsX;
    
    if (config.pointsX != expectedPointsX) {
        err << "pointsX mismatch: expected " << expectedPointsX << ", got " << config.pointsX;
        outError = err.str();
        return false;
    }
    
    // 检查 workGroupSize
    if (config.workGroupSize == 0 || config.workGroupSize > 1024) {
        err << "workGroupSize must be in range [1, 1024], got " << config.workGroupSize;
        outError = err.str();
        return false;
    }
    
    outError.clear();
    return true;
}

// ============================================================================
// 配置创建辅助
// ============================================================================

DensitySamplingConfig SamplingConfigHelper::fromMinecraftFormat(
    uint32_t cellWidth, 
    uint32_t cellHeight,
    uint32_t workGroupSize) {
    
    DensitySamplingConfig config;
    config.cellWidth = cellWidth;
    config.cellHeight = cellHeight;
    config.workGroupSize = workGroupSize;
    config.recalculate();
    
    return config;
}

DensitySamplingConfig SamplingConfigHelper::getVanillaConfig() {
    // Minecraft 原版 Overworld: 
    // noiseSizeHorizontal=1, noiseSizeVertical=2
    // cellWidth=4, cellHeight=8 → 5×3×5 = 75 点
    return fromMinecraftFormat(4, 8, 128);
}

DensitySamplingConfig SamplingConfigHelper::getHighPrecisionConfig() {
    // 最高精度配置 (noiseSize = 1 for both):
    // cellWidth=4, cellHeight=4 → 5×5×5 = 125 点
    // 注: Minecraft 最小有效值是 4 (noiseSize=1)
    return fromMinecraftFormat(4, 4, 256);
}

DensitySamplingConfig SamplingConfigHelper::getLowPrecisionConfig() {
    // 低精度配置 (noiseSize = 2 for both):
    // cellWidth=8, cellHeight=8 → 3×3×3 = 27 点
    return fromMinecraftFormat(8, 8, 128);
}

} // namespace gpu
} // namespace crust
