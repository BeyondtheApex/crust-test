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
    
    auto isPowerOf2 = [](uint32_t n) { 
        return n > 0 && (n & (n - 1)) == 0; 
    };
    
    std::ostringstream err;
    
    // 检查 cellWidth
    if (config.cellWidth == 0 || config.cellWidth > 16) {
        err << "cellWidth must be in range [1, 16], got " << config.cellWidth;
        outError = err.str();
        return false;
    }
    if (!isPowerOf2(config.cellWidth)) {
        err << "cellWidth must be power of 2 (1,2,4,8,16), got " << config.cellWidth;
        outError = err.str();
        return false;
    }
    
    // 检查 cellHeight
    if (config.cellHeight == 0 || config.cellHeight > 16) {
        err << "cellHeight must be in range [1, 16], got " << config.cellHeight;
        outError = err.str();
        return false;
    }
    if (!isPowerOf2(config.cellHeight)) {
        err << "cellHeight must be power of 2 (1,2,4,8,16), got " << config.cellHeight;
        outError = err.str();
        return false;
    }
    
    // 检查 16 能被整除
    if (16 % config.cellWidth != 0) {
        err << "16 must be divisible by cellWidth, got " << config.cellWidth;
        outError = err.str();
        return false;
    }
    if (16 % config.cellHeight != 0) {
        err << "16 must be divisible by cellHeight, got " << config.cellHeight;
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
    // Minecraft 原版: cellWidth=4, cellHeight=8 → 5×3×5 = 75 点
    return fromMinecraftFormat(4, 8, 128);
}

DensitySamplingConfig SamplingConfigHelper::getHighPrecisionConfig() {
    // 高精度: cellWidth=2, cellHeight=2 → 9×9×9 = 729 点
    return fromMinecraftFormat(2, 2, 256);
}

DensitySamplingConfig SamplingConfigHelper::getLowPrecisionConfig() {
    // 低精度: cellWidth=8, cellHeight=8 → 3×3×3 = 27 点
    return fromMinecraftFormat(8, 8, 128);
}

} // namespace gpu
} // namespace crust
