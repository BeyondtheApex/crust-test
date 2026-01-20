/**
 * @file block_generator_glsl.h
 * @brief Phase 3 方块生成 GLSL 代码生成
 * 
 * 整合 Density 三线性插值 + Aquifer + OreVein → Block ID
 * 
 * 输入 SSBO (采样点数据，需要三线性插值):
 *   - Density 采样点 (Phase 2 输出)
 *   - Aquifer 噪声采样点 (4 channels: barrier, floodedness, fluidSpread, lava)
 *   - OreVein 噪声采样点 (3 channels: veinToggle, veinRidged, veinGap)
 *   - Erosion/Depth 采样点 (用于 Aquifer 表面计算)
 * 
 * 输出 SSBO:
 *   - Block ID (uint16_t[4096] 直接映射到 SectionData.blocks[])
 * 
 * 零拷贝设计:
 *   GPU 输出格式与 SectionData.blocks[] 完全一致
 *   索引: (y << 8) | (z << 4) | x (Y-Z-X 排列)
 * 
 * 采样精度 (编译时确定):
 *   - 支持动态 cellWidth/cellHeight，由 NoiseSettings 配置
 *   - cellWidth = noiseSizeHorizontal * 4 (4, 8, 12, 16)
 *   - cellHeight = noiseSizeVertical * 4 (4, 8, 12, 16)
 *   - totalSamplePoints = pointsX * pointsY * pointsZ
 *   - 所有噪声 SSBO 使用相同的采样精度
 * 
 * 完整实现:
 *   - Aquifer: 使用 aquifer_glsl.h 的 computeAquiferBlock()
 *   - OreVein: 使用 ore_vein_glsl.h 的 computeOreVein()
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>
#include <cstdint>

// 导入完整的 Aquifer 和 OreVein GLSL 实现
#include "aquifer_glsl.h"
#include "ore_vein_glsl.h"
#include "region_cache2d_glsl.h"

namespace crust {
namespace gpu {

// ============================================================================
// 编译时固定方块 ID (运行时初始化)
// ============================================================================

/**
 * @brief GPU 使用的方块 ID 映射表
 * 
 * 在初始化时从 Minecraft BlockRegistry 获取并固化
 */
struct BlockGenBlockIds {
    // 基础方块
    uint16_t air = 0;
    uint16_t stone = 1;
    uint16_t deepslate = 2;
    uint16_t bedrock = 3;
    
    // 流体
    uint16_t water = 4;
    uint16_t lava = 5;
    
    // 铜矿脉方块
    uint16_t copperOre = 6;
    uint16_t rawCopperBlock = 7;
    uint16_t granite = 8;
    
    // 铁矿脉方块
    uint16_t deepslateIronOre = 9;
    uint16_t rawIronBlock = 10;
    uint16_t tuff = 11;
    
    // Y 坐标阈值
    int32_t deepslateY = 0;    // Y < deepslateY 使用 deepslate
    int32_t seaLevel = 63;     // 海平面
    int32_t lavaLevel = -54;   // 岩浆层
    int32_t minWorldY = -64;   // 世界最低 Y
    
    // 世界种子 (用于 OreVein 随机)
    uint32_t worldSeed = 0;
    
    // positionalRandomFactory 种子 (用于 Aquifer)
    // 64 位种子分成两个 32 位 uvec2 (lo, hi)
    uint32_t factorySeedLoX = 0;
    uint32_t factorySeedLoY = 0;
    uint32_t factorySeedHiX = 0;
    uint32_t factorySeedHiY = 0;
    
    /**
     * @brief 生成 GLSL 常量定义
     */
    std::string toGLSL() const {
        std::ostringstream ss;
        ss << "// ============================================================================\n";
        ss << "// 方块 ID 常量 (编译时固定)\n";
        ss << "// ============================================================================\n\n";
        // 使用 uint 而非 uint16_t，因为标准 GLSL 不支持 uint16_t
        ss << "const uint BLOCK_ID_AIR = " << air << "u;\n";
        ss << "const uint BLOCK_ID_STONE = " << stone << "u;\n";
        ss << "const uint BLOCK_ID_DEEPSLATE = " << deepslate << "u;\n";
        ss << "const uint BLOCK_ID_BEDROCK = " << bedrock << "u;\n";
        ss << "const uint BLOCK_ID_WATER = " << water << "u;\n";
        ss << "const uint BLOCK_ID_LAVA = " << lava << "u;\n";
        ss << "const uint BLOCK_ID_COPPER_ORE = " << copperOre << "u;\n";
        ss << "const uint BLOCK_ID_RAW_COPPER = " << rawCopperBlock << "u;\n";
        ss << "const uint BLOCK_ID_GRANITE = " << granite << "u;\n";
        ss << "const uint BLOCK_ID_DEEPSLATE_IRON_ORE = " << deepslateIronOre << "u;\n";
        ss << "const uint BLOCK_ID_RAW_IRON = " << rawIronBlock << "u;\n";
        ss << "const uint BLOCK_ID_TUFF = " << tuff << "u;\n\n";
        ss << "const int BLOCK_GEN_DEEPSLATE_Y = " << deepslateY << ";\n";
        ss << "const int BLOCK_GEN_SEA_LEVEL = " << seaLevel << ";\n";
        ss << "const int BLOCK_GEN_LAVA_LEVEL = " << lavaLevel << ";\n";
        ss << "const int BLOCK_GEN_MIN_WORLD_Y = " << minWorldY << ";\n";
        ss << "const uint BLOCK_GEN_WORLD_SEED = " << worldSeed << "u;\n\n";
        // Aquifer positionalRandomFactory 种子
        ss << "// Aquifer positionalRandomFactory 种子 (Xoroshiro128++)\n";
        ss << "const uvec2 AQUIFER_FACTORY_SEED_LO = uvec2(" << factorySeedLoX << "u, " << factorySeedLoY << "u);\n";
        ss << "const uvec2 AQUIFER_FACTORY_SEED_HI = uvec2(" << factorySeedHiX << "u, " << factorySeedHiY << "u);\n\n";
        return ss.str();
    }
};

// ============================================================================
// Phase 3 配置
// ============================================================================

struct BlockGenConfig {
    // 采样配置 (来自 NoiseSettings)
    uint32_t cellWidth = 4;    // X/Z 方向单元格大小 (4, 8, 12, 16)
    uint32_t cellHeight = 8;   // Y 方向单元格大小 (4, 8, 12, 16)
    uint32_t pointsX = 5;      // 16/cellWidth + 1
    uint32_t pointsY = 3;      // 16/cellHeight + 1
    uint32_t pointsZ = 5;
    
    // 世界参数 (用于 Aquifer 等)
    int32_t minWorldY = -64;   // 世界最低 Y
    int32_t worldHeight = 384; // 世界高度
    
    // 功能开关
    bool enableAquifer = true;
    bool enableOreVein = true;
    bool useAquiferRegionCache = true;  // 使用 Region Cache 的 Aquifer (需要 region_cache2d_glsl.h)
    
    // SSBO Binding 索引
    uint32_t densityInputBinding = 1;      // Density 采样点输入
    uint32_t aquiferNoiseBinding = 2;      // Aquifer 噪声输入 (4 channels)
    uint32_t oreVeinNoiseBinding = 3;      // OreVein 噪声输入 (3 channels)
    uint32_t erosionDepthBinding = 4;      // Erosion/Depth 输入 (2 channels)
    uint32_t blockOutputBinding = 5;       // Block ID 输出
    uint32_t regionPoolBinding = 6;        // Region Cache2D Pool (如果 useAquiferRegionCache)
    
    // Region Cache 配置 (仅当 useAquiferRegionCache = true 时使用)
    uint32_t regionCustomNoiseCount = 0;   // 自定义噪声数量 (除标准 8 个之外)
    
    // 最大批处理 Section 数量
    uint32_t maxSections = 64;
    
    // 根据 cellWidth/cellHeight 计算采样点数
    void updatePointCounts() {
        pointsX = 16 / cellWidth + 1;
        pointsY = 16 / cellHeight + 1;
        pointsZ = 16 / cellWidth + 1;
    }
    
    // 构建 RegionCache2DConfig
    RegionCache2DConfig toRegionConfig() const {
        RegionCache2DConfig rc;
        rc.customNoiseCount = regionCustomNoiseCount;
        rc.regionPoolBinding = regionPoolBinding;
        return rc;
    }
    
    static BlockGenConfig fromNoiseSettings(int noiseSizeHorizontal, int noiseSizeVertical) {
        BlockGenConfig config;
        config.cellWidth = static_cast<uint32_t>(noiseSizeHorizontal * 4);
        config.cellHeight = static_cast<uint32_t>(noiseSizeVertical * 4);
        config.updatePointCounts();
        return config;
    }
};

// ============================================================================
// GLSL 代码生成函数
// ============================================================================

/**
 * @brief 生成采样配置常量 (在 SSBO 布局和噪声读取函数之前定义)
 * 
 * 这些常量被 getBlockGenNoiseReadersGLSL() 和 getBlockGenMainGLSL() 使用
 */
inline std::string getBlockGenConfigConstantsGLSL(const BlockGenConfig& config) {
    std::ostringstream ss;
    
    // 计算总采样点数
    uint32_t totalSamplePoints = config.pointsX * config.pointsY * config.pointsZ;
    
    ss << "// ============================================================================\n";
    ss << "// 采样配置常量 (编译时固定)\n";
    ss << "// ============================================================================\n\n";
    ss << "const uint CELL_WIDTH = " << config.cellWidth << "u;\n";
    ss << "const uint CELL_HEIGHT = " << config.cellHeight << "u;\n";
    ss << "const uint POINTS_X = " << config.pointsX << "u;\n";
    ss << "const uint POINTS_Y = " << config.pointsY << "u;\n";
    ss << "const uint POINTS_Z = " << config.pointsZ << "u;\n";
    ss << "const uint TOTAL_SAMPLE_POINTS = " << totalSamplePoints << "u;\n\n";
    // Aquifer 需要的 int 版本常量 (避免重复定义)
    ss << "// Aquifer 需要的世界参数常量\n";
    ss << "const int NOISE_MIN_Y = " << config.minWorldY << ";\n";
    ss << "const int NOISE_HEIGHT = " << config.worldHeight << ";\n";
    ss << "const int NOISE_CELL_HEIGHT = " << config.cellHeight << ";  // int version for Aquifer\n\n";
    
    return ss.str();
}

/**
 * @brief 生成 SSBO 布局定义
 * 
 * 所有输入噪声 SSBO 使用采样点布局 (不是 per-block)
 * 布局: [sectionIdx * numChannels * totalSamplePoints + channel * totalSamplePoints + pointIdx]
 */
inline std::string getBlockGenSSBOLayouts(const BlockGenConfig& config) {
    std::ostringstream ss;
    
    ss << "// ============================================================================\n";
    ss << "// SSBO 布局定义\n";
    ss << "// 所有输入噪声使用采样点布局，Phase 3 内部进行三线性插值\n";
    ss << "// ============================================================================\n\n";
    
    // Density 输入 SSBO
    ss << "layout(set = 0, binding = " << config.densityInputBinding << ") readonly buffer DensityBuffer {\n";
    ss << "    // 布局: [sectionIdx * TOTAL_SAMPLE_POINTS + pointIdx]\n";
    ss << "    float samples[];\n";
    ss << "} uDensity;\n\n";
    
    // Aquifer 噪声输入 SSBO (4 channels, 采样点布局)
    if (config.enableAquifer) {
        ss << "layout(set = 0, binding = " << config.aquiferNoiseBinding << ") readonly buffer AquiferNoiseBuffer {\n";
        ss << "    // 布局: [sectionIdx * 4 * TOTAL_SAMPLE_POINTS + noiseType * TOTAL_SAMPLE_POINTS + pointIdx]\n";
        ss << "    // noiseType: 0=barrier, 1=floodedness, 2=fluidSpread, 3=lava\n";
        ss << "    float values[];\n";
        ss << "} uAquiferNoise;\n\n";
        
        // Erosion/Depth 输入 SSBO (Aquifer 需要, 采样点布局)
        ss << "layout(set = 0, binding = " << config.erosionDepthBinding << ") readonly buffer ErosionDepthBuffer {\n";
        ss << "    // 布局: [sectionIdx * 2 * TOTAL_SAMPLE_POINTS + noiseType * TOTAL_SAMPLE_POINTS + pointIdx]\n";
        ss << "    // noiseType: 0=erosion, 1=depth\n";
        ss << "    float values[];\n";
        ss << "} uErosionDepth;\n\n";
    }
    
    // OreVein 噪声输入 SSBO (3 channels, 采样点布局)
    if (config.enableOreVein) {
        ss << "layout(set = 0, binding = " << config.oreVeinNoiseBinding << ") readonly buffer OreVeinNoiseBuffer {\n";
        ss << "    // 布局: [sectionIdx * 3 * TOTAL_SAMPLE_POINTS + noiseType * TOTAL_SAMPLE_POINTS + pointIdx]\n";
        ss << "    // noiseType: 0=veinToggle, 1=veinRidged, 2=veinGap\n";
        ss << "    float values[];\n";
        ss << "} uOreVeinNoise;\n\n";
    }
    
    // Block 输出 SSBO (需要 CPU 端转换为 uint16)
    ss << "layout(set = 0, binding = " << config.blockOutputBinding << ") writeonly buffer BlockOutputBuffer {\n";
    ss << "    // 布局: [sectionIdx * 4096 + blockIdx]\n";
    ss << "    // blockIdx: (y << 8) | (z << 4) | x (Y-Z-X 排列)\n";
    ss << "    // 使用 uint 避免 16-bit storage 扩展要求\n";
    ss << "    uint blocks[];\n";
    ss << "} uBlockOutput;\n\n";
    
    return ss.str();
}

/**
 * @brief 生成噪声读取辅助函数 (基于采样点的三线性插值)
 * 
 * 所有噪声使用与 Density 相同的采样点布局和三线性插值
 */
inline std::string getBlockGenNoiseReadersGLSL(const BlockGenConfig& config) {
    std::ostringstream ss;
    
    ss << "// ============================================================================\n";
    ss << "// 噪声采样点读取函数\n";
    ss << "// 所有噪声与 Density 使用相同的采样精度和布局\n";
    ss << "// ============================================================================\n\n";
    
    if (config.enableAquifer) {
        ss << R"GLSL(
// 从采样点网格读取 Aquifer 噪声 (用于三线性插值)
float readAquiferSample(uint sectionOffset, uint noiseType, uint gridX, uint gridY, uint gridZ) {
    // noiseType: 0=barrier, 1=floodedness, 2=fluidSpread, 3=lava
    uint pointIdx = gridZ * POINTS_X * POINTS_Y + gridY * POINTS_X + gridX;
    return uAquiferNoise.values[sectionOffset * 4u + noiseType * TOTAL_SAMPLE_POINTS + pointIdx];
}

// 从采样点网格读取 Erosion 噪声
float readErosionSample(uint sectionOffset, uint gridX, uint gridY, uint gridZ) {
    uint pointIdx = gridZ * POINTS_X * POINTS_Y + gridY * POINTS_X + gridX;
    return uErosionDepth.values[sectionOffset * 2u + pointIdx];
}

// 从采样点网格读取 Depth 噪声
float readDepthSample(uint sectionOffset, uint gridX, uint gridY, uint gridZ) {
    uint pointIdx = gridZ * POINTS_X * POINTS_Y + gridY * POINTS_X + gridX;
    return uErosionDepth.values[sectionOffset * 2u + TOTAL_SAMPLE_POINTS + pointIdx];
}

// 对 Aquifer 噪声进行三线性插值
float getInterpolatedAquiferNoise(uint sectionOffset, uint noiseType, int localX, int localY, int localZ) {
    uint cellX = uint(localX) / CELL_WIDTH;
    uint cellY = uint(localY) / CELL_HEIGHT;
    uint cellZ = uint(localZ) / CELL_WIDTH;
    
    float tx = float(uint(localX) % CELL_WIDTH) / float(CELL_WIDTH);
    float ty = float(uint(localY) % CELL_HEIGHT) / float(CELL_HEIGHT);
    float tz = float(uint(localZ) % CELL_WIDTH) / float(CELL_WIDTH);
    
    float c000 = readAquiferSample(sectionOffset, noiseType, cellX,     cellY,     cellZ);
    float c100 = readAquiferSample(sectionOffset, noiseType, cellX + 1, cellY,     cellZ);
    float c010 = readAquiferSample(sectionOffset, noiseType, cellX,     cellY + 1, cellZ);
    float c110 = readAquiferSample(sectionOffset, noiseType, cellX + 1, cellY + 1, cellZ);
    float c001 = readAquiferSample(sectionOffset, noiseType, cellX,     cellY,     cellZ + 1);
    float c101 = readAquiferSample(sectionOffset, noiseType, cellX + 1, cellY,     cellZ + 1);
    float c011 = readAquiferSample(sectionOffset, noiseType, cellX,     cellY + 1, cellZ + 1);
    float c111 = readAquiferSample(sectionOffset, noiseType, cellX + 1, cellY + 1, cellZ + 1);
    
    return trilinear(c000, c100, c010, c110, c001, c101, c011, c111, vec3(tx, ty, tz));
}

// 对 Erosion/Depth 进行三线性插值
float getInterpolatedErosion(uint sectionOffset, int localX, int localY, int localZ) {
    uint cellX = uint(localX) / CELL_WIDTH;
    uint cellY = uint(localY) / CELL_HEIGHT;
    uint cellZ = uint(localZ) / CELL_WIDTH;
    
    float tx = float(uint(localX) % CELL_WIDTH) / float(CELL_WIDTH);
    float ty = float(uint(localY) % CELL_HEIGHT) / float(CELL_HEIGHT);
    float tz = float(uint(localZ) % CELL_WIDTH) / float(CELL_WIDTH);
    
    float c000 = readErosionSample(sectionOffset, cellX,     cellY,     cellZ);
    float c100 = readErosionSample(sectionOffset, cellX + 1, cellY,     cellZ);
    float c010 = readErosionSample(sectionOffset, cellX,     cellY + 1, cellZ);
    float c110 = readErosionSample(sectionOffset, cellX + 1, cellY + 1, cellZ);
    float c001 = readErosionSample(sectionOffset, cellX,     cellY,     cellZ + 1);
    float c101 = readErosionSample(sectionOffset, cellX + 1, cellY,     cellZ + 1);
    float c011 = readErosionSample(sectionOffset, cellX,     cellY + 1, cellZ + 1);
    float c111 = readErosionSample(sectionOffset, cellX + 1, cellY + 1, cellZ + 1);
    
    return trilinear(c000, c100, c010, c110, c001, c101, c011, c111, vec3(tx, ty, tz));
}

float getInterpolatedDepth(uint sectionOffset, int localX, int localY, int localZ) {
    uint cellX = uint(localX) / CELL_WIDTH;
    uint cellY = uint(localY) / CELL_HEIGHT;
    uint cellZ = uint(localZ) / CELL_WIDTH;
    
    float tx = float(uint(localX) % CELL_WIDTH) / float(CELL_WIDTH);
    float ty = float(uint(localY) % CELL_HEIGHT) / float(CELL_HEIGHT);
    float tz = float(uint(localZ) % CELL_WIDTH) / float(CELL_WIDTH);
    
    float c000 = readDepthSample(sectionOffset, cellX,     cellY,     cellZ);
    float c100 = readDepthSample(sectionOffset, cellX + 1, cellY,     cellZ);
    float c010 = readDepthSample(sectionOffset, cellX,     cellY + 1, cellZ);
    float c110 = readDepthSample(sectionOffset, cellX + 1, cellY + 1, cellZ);
    float c001 = readDepthSample(sectionOffset, cellX,     cellY,     cellZ + 1);
    float c101 = readDepthSample(sectionOffset, cellX + 1, cellY,     cellZ + 1);
    float c011 = readDepthSample(sectionOffset, cellX,     cellY + 1, cellZ + 1);
    float c111 = readDepthSample(sectionOffset, cellX + 1, cellY + 1, cellZ + 1);
    
    return trilinear(c000, c100, c010, c110, c001, c101, c011, c111, vec3(tx, ty, tz));
}

)GLSL";
    }
    
    if (config.enableOreVein) {
        ss << R"GLSL(
// 从采样点网格读取 OreVein 噪声 (用于三线性插值)
float readOreVeinSample(uint sectionOffset, uint noiseType, uint gridX, uint gridY, uint gridZ) {
    // noiseType: 0=veinToggle, 1=veinRidged, 2=veinGap
    uint pointIdx = gridZ * POINTS_X * POINTS_Y + gridY * POINTS_X + gridX;
    return uOreVeinNoise.values[sectionOffset * 3u + noiseType * TOTAL_SAMPLE_POINTS + pointIdx];
}

// 对 OreVein 噪声进行三线性插值
float getInterpolatedOreVeinNoise(uint sectionOffset, uint noiseType, int localX, int localY, int localZ) {
    uint cellX = uint(localX) / CELL_WIDTH;
    uint cellY = uint(localY) / CELL_HEIGHT;
    uint cellZ = uint(localZ) / CELL_WIDTH;
    
    float tx = float(uint(localX) % CELL_WIDTH) / float(CELL_WIDTH);
    float ty = float(uint(localY) % CELL_HEIGHT) / float(CELL_HEIGHT);
    float tz = float(uint(localZ) % CELL_WIDTH) / float(CELL_WIDTH);
    
    float c000 = readOreVeinSample(sectionOffset, noiseType, cellX,     cellY,     cellZ);
    float c100 = readOreVeinSample(sectionOffset, noiseType, cellX + 1, cellY,     cellZ);
    float c010 = readOreVeinSample(sectionOffset, noiseType, cellX,     cellY + 1, cellZ);
    float c110 = readOreVeinSample(sectionOffset, noiseType, cellX + 1, cellY + 1, cellZ);
    float c001 = readOreVeinSample(sectionOffset, noiseType, cellX,     cellY,     cellZ + 1);
    float c101 = readOreVeinSample(sectionOffset, noiseType, cellX + 1, cellY,     cellZ + 1);
    float c011 = readOreVeinSample(sectionOffset, noiseType, cellX,     cellY + 1, cellZ + 1);
    float c111 = readOreVeinSample(sectionOffset, noiseType, cellX + 1, cellY + 1, cellZ + 1);
    
    return trilinear(c000, c100, c010, c110, c001, c101, c011, c111, vec3(tx, ty, tz));
}

)GLSL";
    }
    
    return ss.str();
}

/**
 * @brief 生成三线性插值函数 (动态采样精度版本)
 * 
 * 采样精度通过 Push Constants 传入，支持运行时配置
 * - cellWidth/cellHeight 决定单元格大小
 * - pointsX/Y/Z 决定采样点数量
 */
inline std::string getBlockGenTrilinearGLSL() {
    return R"GLSL(
// ============================================================================
// 三线性插值 (动态采样精度)
// ============================================================================

// 从密度采样网格读取值
float readDensitySample(uint sectionOffset, uint gridX, uint gridY, uint gridZ,
                        uint pointsX, uint pointsY) {
    uint idx = gridZ * pointsX * pointsY + gridY * pointsX + gridX;
    return uDensity.samples[sectionOffset + idx];
}

// 三线性插值核心函数
float trilinear(float c000, float c100, float c010, float c110,
                float c001, float c101, float c011, float c111,
                vec3 t) {
    float c00 = mix(c000, c100, t.x);
    float c10 = mix(c010, c110, t.x);
    float c01 = mix(c001, c101, t.x);
    float c11 = mix(c011, c111, t.x);
    
    float c0 = mix(c00, c10, t.y);
    float c1 = mix(c01, c11, t.y);
    
    return mix(c0, c1, t.z);
}

// 获取方块位置的插值密度 (动态采样精度)
float getInterpolatedDensity(uint sectionOffset, int localX, int localY, int localZ,
                             uint cellWidth, uint cellHeight, uint pointsX, uint pointsY) {
    // 计算方块所在的单元格索引
    uint cellX = uint(localX) / cellWidth;
    uint cellY = uint(localY) / cellHeight;
    uint cellZ = uint(localZ) / cellWidth;
    
    // 计算单元格内的插值因子 (0.0 - 1.0)
    float tx = float(uint(localX) % cellWidth) / float(cellWidth);
    float ty = float(uint(localY) % cellHeight) / float(cellHeight);
    float tz = float(uint(localZ) % cellWidth) / float(cellWidth);
    
    // 读取 8 个角点
    float c000 = readDensitySample(sectionOffset, cellX,     cellY,     cellZ,     pointsX, pointsY);
    float c100 = readDensitySample(sectionOffset, cellX + 1, cellY,     cellZ,     pointsX, pointsY);
    float c010 = readDensitySample(sectionOffset, cellX,     cellY + 1, cellZ,     pointsX, pointsY);
    float c110 = readDensitySample(sectionOffset, cellX + 1, cellY + 1, cellZ,     pointsX, pointsY);
    float c001 = readDensitySample(sectionOffset, cellX,     cellY,     cellZ + 1, pointsX, pointsY);
    float c101 = readDensitySample(sectionOffset, cellX + 1, cellY,     cellZ + 1, pointsX, pointsY);
    float c011 = readDensitySample(sectionOffset, cellX,     cellY + 1, cellZ + 1, pointsX, pointsY);
    float c111 = readDensitySample(sectionOffset, cellX + 1, cellY + 1, cellZ + 1, pointsX, pointsY);
    
    // 三线性插值
    return trilinear(c000, c100, c010, c110, c001, c101, c011, c111, vec3(tx, ty, tz));
}

)GLSL";
}

/**
 * @brief 生成 OreVein 包装函数
 * 
 * 使用三线性插值读取噪声值，调用完整的 computeOreVein() 函数
 * 噪声数据来自 Phase 2 采样点，需要插值到每个方块位置
 */
inline std::string getBlockGenOreVeinWrapperGLSL() {
    return R"GLSL(
// ============================================================================
// OreVein 包装函数 (使用三线性插值)
// ============================================================================

// 从 SSBO 读取噪声 (三线性插值) 并调用完整的 OreVein 计算
// 返回: VEIN_NONE, VEIN_COPPER_ORE, VEIN_COPPER_RAW, VEIN_GRANITE, 
//       VEIN_IRON_ORE, VEIN_IRON_RAW, VEIN_TUFF
uint computeOreVeinFromSSBO(uint sectionIdx, int localX, int localY, int localZ, int worldX, int worldY, int worldZ) {
    // 从 SSBO 读取预计算的噪声值 (三线性插值)
    float veinToggle = getInterpolatedOreVeinNoise(sectionIdx, 0u, localX, localY, localZ);
    float veinRidged = getInterpolatedOreVeinNoise(sectionIdx, 1u, localX, localY, localZ);
    float veinGap = getInterpolatedOreVeinNoise(sectionIdx, 2u, localX, localY, localZ);
    
    // 调用完整的 OreVein 计算函数 (来自 ore_vein_glsl.h)
    return computeOreVein(worldX, worldY, worldZ, veinToggle, veinRidged, veinGap, BLOCK_GEN_WORLD_SEED);
}

// OreVein 结果转方块 ID
uint oreVeinToBlockId(uint veinResult) {
    switch (veinResult) {
        case VEIN_COPPER_ORE: return BLOCK_ID_COPPER_ORE;
        case VEIN_COPPER_RAW: return BLOCK_ID_RAW_COPPER;
        case VEIN_GRANITE:    return BLOCK_ID_GRANITE;
        case VEIN_IRON_ORE:   return BLOCK_ID_DEEPSLATE_IRON_ORE;
        case VEIN_IRON_RAW:   return BLOCK_ID_RAW_IRON;
        case VEIN_TUFF:       return BLOCK_ID_TUFF;
        default:              return BLOCK_ID_STONE;
    }
}

)GLSL";
}

/**
 * @brief 生成 Aquifer 包装函数
 * 
 * 使用三线性插值读取噪声值，调用完整的 computeAquiferBlock() 函数
 * 噪声数据来自 Phase 2 采样点，需要插值到每个方块位置
 */
inline std::string getBlockGenAquiferWrapperGLSL() {
    return R"GLSL(
// ============================================================================
// Aquifer 包装函数 (使用三线性插值)
// ============================================================================

// 从 SSBO 读取噪声 (三线性插值) 并调用完整的 Aquifer 计算
// 返回: 0=保持原密度, FLUID_WATER=水, FLUID_LAVA=岩浆
// modifiedDensity: 输出参数，可能被修改的密度值
uint computeAquiferFromSSBO(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    out float modifiedDensity
) {
    // 从 SSBO 读取预计算的噪声值 (三线性插值)
    float barrierNoise = getInterpolatedAquiferNoise(sectionIdx, 0u, localX, localY, localZ);
    float floodednessNoise = getInterpolatedAquiferNoise(sectionIdx, 1u, localX, localY, localZ);
    float spreadNoise = getInterpolatedAquiferNoise(sectionIdx, 2u, localX, localY, localZ);
    float lavaNoise = getInterpolatedAquiferNoise(sectionIdx, 3u, localX, localY, localZ);
    
    // 从 SSBO 读取 erosion 和 depth (三线性插值)
    float erosion = getInterpolatedErosion(sectionIdx, localX, localY, localZ);
    float depth = getInterpolatedDepth(sectionIdx, localX, localY, localZ);
    
    // 调用完整的 Aquifer 计算函数 (来自 aquifer_glsl.h)
    return computeAquiferBlock(
        worldX, worldY, worldZ,
        density,
        barrierNoise, floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth,
        AQUIFER_FACTORY_SEED_LO, AQUIFER_FACTORY_SEED_HI,
        modifiedDensity
    );
}

// Aquifer 结果转方块 ID
uint aquiferResultToBlockId(uint aquiferResult) {
    switch (aquiferResult) {
        case FLUID_WATER: return BLOCK_ID_WATER;
        case FLUID_LAVA:  return BLOCK_ID_LAVA;
        default:          return BLOCK_ID_AIR;  // 包括 FLUID_AIR 和 0 (保持原密度)
    }
}

)GLSL";
}

/**
 * @brief 生成 Aquifer 包装函数 (使用 Region Cache 版本)
 * 
 * 使用 Region Pool 中的预计算表面高度，避免 13 点实时计算
 * 需要包含 region_cache2d_glsl.h 生成的代码
 */
inline std::string getBlockGenAquiferWrapperCachedGLSL() {
    return R"GLSL(
// ============================================================================
// Aquifer 包装函数 (使用 Region Cache)
// ============================================================================

// 从 SSBO 读取噪声 (三线性插值) 并调用 Aquifer 计算
// 使用 Region Cache 的表面高度缓存
// 返回: 0=保持原密度, FLUID_WATER=水, FLUID_LAVA=岩浆
// modifiedDensity: 输出参数，可能被修改的密度值
// regionParams: Region 参数 (包含 4 个 Region slot 信息)
uint computeAquiferFromSSBOCached(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    SectionRegionParams regionParams,
    out float modifiedDensity
) {
    // 从 SSBO 读取预计算的噪声值 (三线性插值)
    float barrierNoise = getInterpolatedAquiferNoise(sectionIdx, 0u, localX, localY, localZ);
    float floodednessNoise = getInterpolatedAquiferNoise(sectionIdx, 1u, localX, localY, localZ);
    float spreadNoise = getInterpolatedAquiferNoise(sectionIdx, 2u, localX, localY, localZ);
    float lavaNoise = getInterpolatedAquiferNoise(sectionIdx, 3u, localX, localY, localZ);
    
    // 从 SSBO 读取 erosion 和 depth (三线性插值)
    float erosion = getInterpolatedErosion(sectionIdx, localX, localY, localZ);
    float depth = getInterpolatedDepth(sectionIdx, localX, localY, localZ);
    
    // 调用使用 Region Cache 的 Aquifer 计算函数
    return computeAquiferBlockCached(
        worldX, worldY, worldZ,
        density,
        barrierNoise, floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth,
        AQUIFER_FACTORY_SEED_LO, AQUIFER_FACTORY_SEED_HI,
        regionParams,
        modifiedDensity
    );
}

)GLSL";
}

/**
 * @brief 生成统一方块决策函数 (使用完整实现)
 * 
 * 如果 useAquiferRegionCache = true，生成使用 SectionRegionParams 的版本
 */
inline std::string getBlockGenDecisionGLSL(const BlockGenConfig& config) {
    std::ostringstream ss;
    
    if (config.useAquiferRegionCache && config.enableAquifer) {
        // 使用 Region Cache 的版本 - 需要 SectionRegionParams 参数
        ss << R"GLSL(
// ============================================================================
// 统一方块决策函数 (使用 Region Cache Aquifer)
// ============================================================================

uint decideBlockType(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    SectionRegionParams regionParams
) {
    // ========================================
    // 首先调用 Aquifer 判断 (使用 Region Cache)
    // Aquifer 可能修改密度值 (水下洞穴等)
    // ========================================
    float modifiedDensity = density;
    uint aquiferResult = computeAquiferFromSSBOCached(
        sectionIdx,
        localX, localY, localZ,
        worldX, worldY, worldZ,
        density, regionParams, modifiedDensity
    );
    
    // 如果 Aquifer 返回流体，直接使用
    if (aquiferResult == FLUID_WATER) {
        return BLOCK_ID_WATER;
    }
    if (aquiferResult == FLUID_LAVA) {
        return BLOCK_ID_LAVA;
    }
    
    // 使用 Aquifer 修改后的密度继续判断
    density = modifiedDensity;
)GLSL";
    } else {
        // 原始版本 - 不需要 SectionRegionParams
        ss << R"GLSL(
// ============================================================================
// 统一方块决策函数 (使用完整 Aquifer/OreVein 实现)
// ============================================================================

uint decideBlockType(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density
) {
)GLSL";
    
        if (config.enableAquifer) {
            ss << R"GLSL(
    // ========================================
    // 首先调用 Aquifer 判断
    // Aquifer 可能修改密度值 (水下洞穴等)
    // ========================================
    float modifiedDensity = density;
    uint aquiferResult = computeAquiferFromSSBO(
        sectionIdx,
        localX, localY, localZ,
        worldX, worldY, worldZ,
        density, modifiedDensity
    );
    
    // 如果 Aquifer 返回流体，直接使用
    if (aquiferResult == FLUID_WATER) {
        return BLOCK_ID_WATER;
    }
    if (aquiferResult == FLUID_LAVA) {
        return BLOCK_ID_LAVA;
    }
    
    // 使用 Aquifer 修改后的密度继续判断
    density = modifiedDensity;
)GLSL";
        }
    }
    
    ss << R"GLSL(
    // ========================================
    // 核心分支: 固体 vs 非固体
    // ========================================
    
    if (density > 0.0) {
        // 固体方块
)GLSL";
    
    if (config.enableOreVein) {
        ss << R"GLSL(
        // 检查矿脉 (使用三线性插值的噪声)
        uint oreResult = computeOreVeinFromSSBO(sectionIdx, localX, localY, localZ, worldX, worldY, worldZ);
        if (oreResult != VEIN_NONE) {
            return oreVeinToBlockId(oreResult);
        }
)GLSL";
    }
    
    ss << R"GLSL(
        // 默认: 石头或深板岩
        return (worldY < BLOCK_GEN_DEEPSLATE_Y) ? BLOCK_ID_DEEPSLATE : BLOCK_ID_STONE;
    }
    else {
        // 非固体方块 (空气或水)
)GLSL";
    
    if (!config.enableAquifer) {
        // 如果没有启用 Aquifer，使用简化版本
        ss << R"GLSL(
        // 简化版本: 海平面以下是水，以上是空气
        if (worldY < BLOCK_GEN_SEA_LEVEL) {
            return BLOCK_ID_WATER;
        }
)GLSL";
    }
    
    ss << R"GLSL(
        return BLOCK_ID_AIR;
    }
}

)GLSL";
    return ss.str();
}

/**
 * @brief 生成 main 函数 (支持动态采样精度)
 */
inline std::string getBlockGenMainGLSL(const BlockGenConfig& config) {
    std::ostringstream ss;
    
    ss << "// ============================================================================\n";
    ss << "// Phase 3 Block Generation Main 函数\n";
    ss << "// ============================================================================\n\n";
    
    // 注意：采样配置常量已在 getBlockGenConfigConstantsGLSL() 中定义
    
    if (config.useAquiferRegionCache && config.enableAquifer) {
        // 使用 Region Cache 版本 - 从 UBO 获取 SectionRegionParams
        ss << R"GLSL(
// Push Constants (简化 - 只包含 Section 索引)
layout(push_constant) uniform PushConstants {
    uint sectionIndex;     // 批处理索引 (用于索引 UBO)
} uPushConst;

// 注意: SectionRegionParams 和 uSectionParams UBO 已在 region_cache2d_glsl.h 中定义

// WorkGroup: 256 线程，每线程处理 16 个方块
layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

void main() {
    uint tid = gl_LocalInvocationID.x;
    uint sectionIdx = uPushConst.sectionIndex;
    
    // 从 UBO 获取 SectionRegionParams
    SectionRegionParams regionParams = uSectionParams.params[sectionIdx];
    
    // Section 世界坐标
    int sectionWorldX = regionParams.sectionWorldX;
    int sectionWorldY = regionParams.sectionWorldY;
    int sectionWorldZ = regionParams.sectionWorldZ;
    
    // 每线程处理 16 个方块 (4096 / 256 = 16)
    uint blocksPerThread = 16u;
    uint startBlock = tid * blocksPerThread;
    
    // Density 采样偏移
    uint densityOffset = sectionIdx * TOTAL_SAMPLE_POINTS;
    
    for (uint i = 0u; i < blocksPerThread; i++) {
        uint blockIdx = startBlock + i;
        
        // 解码局部坐标 (Y-Z-X 排列: blockIdx = y*256 + z*16 + x)
        int localX = int(blockIdx & 15u);
        int localZ = int((blockIdx >> 4) & 15u);
        int localY = int((blockIdx >> 8) & 15u);
        
        // 世界坐标
        int worldX = sectionWorldX + localX;
        int worldY = sectionWorldY + localY;
        int worldZ = sectionWorldZ + localZ;
        
        // 获取插值密度 (使用动态采样精度)
        float density = getInterpolatedDensity(
            densityOffset, localX, localY, localZ,
            CELL_WIDTH, CELL_HEIGHT, POINTS_X, POINTS_Y
        );
        
        // 决策方块类型 (使用 Region Cache)
        uint blockId = decideBlockType(sectionIdx, localX, localY, localZ, worldX, worldY, worldZ, density, regionParams);
        
        // 打包写入输出 SSBO
        uint globalBlockIdx = sectionIdx * 4096u + blockIdx;
        uint packedIdx = globalBlockIdx >> 1u;
        uint blockId16 = blockId & 0xFFFFu;
        
        if ((globalBlockIdx & 1u) == 0u) {
            atomicOr(uBlockOutput.blocks[packedIdx], blockId16);
        } else {
            atomicOr(uBlockOutput.blocks[packedIdx], blockId16 << 16u);
        }
    }
}

)GLSL";
    } else {
        // 原始版本 - 不使用 Region Cache
        ss << R"GLSL(
// Push Constants (Section 参数)
layout(push_constant) uniform PushConstants {
    int sectionWorldX;     // Section 世界坐标 (方块)
    int sectionWorldY;
    int sectionWorldZ;
    uint sectionIndex;     // 批处理索引
} uSection;

// WorkGroup: 256 线程，每线程处理 16 个方块
layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

void main() {
    uint tid = gl_LocalInvocationID.x;
    uint sectionIdx = uSection.sectionIndex;
    
    // 每线程处理 16 个方块 (4096 / 256 = 16)
    uint blocksPerThread = 16u;
    uint startBlock = tid * blocksPerThread;
    
    // Density 采样偏移
    uint densityOffset = sectionIdx * TOTAL_SAMPLE_POINTS;
    
    for (uint i = 0u; i < blocksPerThread; i++) {
        uint blockIdx = startBlock + i;
        
        // 解码局部坐标 (Y-Z-X 排列: blockIdx = y*256 + z*16 + x)
        int localX = int(blockIdx & 15u);
        int localZ = int((blockIdx >> 4) & 15u);
        int localY = int((blockIdx >> 8) & 15u);
        
        // 世界坐标
        int worldX = uSection.sectionWorldX + localX;
        int worldY = uSection.sectionWorldY + localY;
        int worldZ = uSection.sectionWorldZ + localZ;
        
        // 获取插值密度 (使用动态采样精度)
        float density = getInterpolatedDensity(
            densityOffset, localX, localY, localZ,
            CELL_WIDTH, CELL_HEIGHT, POINTS_X, POINTS_Y
        );
        
        // 决策方块类型 (传入局部坐标用于噪声插值)
        uint blockId = decideBlockType(sectionIdx, localX, localY, localZ, worldX, worldY, worldZ, density);
        
        // 打包写入输出 SSBO
        // 每个 uint32 存储 2 个 block ID: 低 16 位存偶数索引，高 16 位存奇数索引
        uint globalBlockIdx = sectionIdx * 4096u + blockIdx;
        uint packedIdx = globalBlockIdx >> 1u;  // / 2
        uint blockId16 = blockId & 0xFFFFu;
        
        if ((globalBlockIdx & 1u) == 0u) {
            // 偶数索引: 存储在低 16 位 (需要原子操作保证线程安全)
            atomicOr(uBlockOutput.blocks[packedIdx], blockId16);
        } else {
            // 奇数索引: 存储在高 16 位
            atomicOr(uBlockOutput.blocks[packedIdx], blockId16 << 16u);
        }
    }
}

)GLSL";
    }
    return ss.str();
}

/**
 * @brief 生成完整的 Phase 3 Block Generation Shader
 * 
 * 集成:
 * - 方块 ID 常量
 * - 完整 Aquifer 库 (aquifer_glsl.h)
 * - 完整 OreVein 库 (ore_vein_glsl.h)
 * - SSBO 布局
 * - 噪声读取函数
 * - 三线性插值
 * - 方块决策逻辑
 * - main 函数
 * 
 * @param useRegionCache 是否使用 Region Cache 版本 (config.useAquiferRegionCache)
 */
inline std::string generateBlockGenShader(
    const BlockGenBlockIds& blockIds,
    const BlockGenConfig& config)
{
    std::ostringstream ss;
    
    // Shader 头部
    ss << "#version 450\n";
    ss << "#extension GL_EXT_shader_explicit_arithmetic_types_int16 : enable\n\n";
    
    // 方块 ID 常量
    ss << blockIds.toGLSL();
    
    // 采样配置常量 (必须在 SSBO 布局和噪声读取函数之前定义)
    ss << getBlockGenConfigConstantsGLSL(config);
    
    // 如果使用 Region Cache，先导入 Region Cache 2D 库
    if (config.useAquiferRegionCache && config.enableAquifer) {
        RegionCache2DConfig regionConfig = config.toRegionConfig();
        ss << "// ============================================================================\n";
        ss << "// Region Cache 2D 库 (来自 region_cache2d_glsl.h)\n";
        ss << "// ============================================================================\n\n";
        ss << getRegionConstantsGLSL(regionConfig);
        ss << getRegionSectionUBOGLSL();  // SectionRegionParams 结构体
        ss << "\n";
        
        // Region Pool SSBO 和读取函数 (必须在 Aquifer 库之前，因为 Aquifer 会使用这些函数)
        ss << "// ============================================================================\n";
        ss << "// Region Pool SSBO 和读取函数 (Aquifer 依赖)\n";
        ss << "// ============================================================================\n\n";
        ss << getRegionSSBOLayoutGLSL(regionConfig);
        ss << "\n";
        ss << getRegionAccessFunctionsGLSL(regionConfig);
        ss << "\n";
    }
    
    // 导入完整的 Aquifer 库 (如果启用)
    if (config.enableAquifer) {
        ss << "// ============================================================================\n";
        if (config.useAquiferRegionCache) {
            ss << "// 完整 Aquifer 库 - Region Cache 版本 (来自 aquifer_glsl.h)\n";
        } else {
            ss << "// 完整 Aquifer 库 (来自 aquifer_glsl.h)\n";
        }
        ss << "// ============================================================================\n\n";
        
        if (config.useAquiferRegionCache) {
            // 使用 Region Cache 版本
            ss << getAquiferLibraryGLSLCached();
        } else {
            // 使用原始版本
            ss << getAquiferLibraryGLSL();
        }
        ss << "\n";
    }
    
    // 导入完整的 OreVein 库 (如果启用)
    if (config.enableOreVein) {
        ss << "// ============================================================================\n";
        ss << "// 完整 OreVein 库 (来自 ore_vein_glsl.h)\n";
        ss << "// ============================================================================\n\n";
        ss << getOreVeinLibraryGLSL();
        ss << "\n";
    }
    
    // SSBO 布局 (包含 Region Pool 绑定，如果使用 Region Cache)
    ss << getBlockGenSSBOLayouts(config);
    
    // 三线性插值核心函数 (必须在噪声读取函数之前，因为它们会调用 trilinear())
    ss << getBlockGenTrilinearGLSL();
    
    // 噪声采样点读取和三线性插值函数
    ss << getBlockGenNoiseReadersGLSL(config);
    
    // Aquifer 包装函数 (如果启用)
    if (config.enableAquifer) {
        if (config.useAquiferRegionCache) {
            // 使用 Region Cache 版本的包装函数
            ss << getBlockGenAquiferWrapperCachedGLSL();
        } else {
            // 使用原始版本的包装函数
            ss << getBlockGenAquiferWrapperGLSL();
        }
    }
    
    // OreVein 包装函数 (如果启用)
    if (config.enableOreVein) {
        ss << getBlockGenOreVeinWrapperGLSL();
    }
    
    // 方块决策函数
    ss << getBlockGenDecisionGLSL(config);
    
    // Main 函数
    ss << getBlockGenMainGLSL(config);
    
    return ss.str();
}

} // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
