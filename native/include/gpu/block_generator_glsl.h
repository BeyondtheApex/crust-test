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

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 编译时固定方块 ID (运行时初始化)
    // ============================================================================

    /**
     * @brief GPU 使用的方块 ID 映射表
     *
     * 在初始化时从 Minecraft BlockRegistry 获取并固化
     */
    struct BlockGenBlockIds
    {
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
      int32_t deepslateY = 0;  // Y < deepslateY 使用 deepslate
      int32_t seaLevel = 63;   // 海平面
      int32_t lavaLevel = -54; // 岩浆层
      int32_t minWorldY = -64; // 世界最低 Y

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
      std::string toGLSL() const
      {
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

    struct BlockGenConfig
    {
      // 采样配置 (来自 NoiseSettings)
      uint32_t cellWidth = 4;  // X/Z 方向单元格大小 (4, 8, 12, 16)
      uint32_t cellHeight = 8; // Y 方向单元格大小 (4, 8, 12, 16)
      uint32_t pointsX = 5;    // 16/cellWidth + 1
      uint32_t pointsY = 3;    // 16/cellHeight + 1
      uint32_t pointsZ = 5;

      // 世界参数 (用于 Aquifer 等)
      int32_t minWorldY = -64;   // 世界最低 Y
      int32_t worldHeight = 384; // 世界高度

      // 功能开关
      bool enableAquifer = true;
      bool enableOreVein = true;
      bool useAquiferRegionCache = true; // 使用 Region Cache 的 Aquifer (需要 region_cache2d_glsl.h)

      // Set 0 SSBO Binding 索引 (新布局)
      // binding 0: SectionParams UBO (由 region_cache2d_glsl.h 定义)
      // binding 1: DensityBuffer
      // binding 2: BlockOutputBuffer
      // binding 3: RegionPool SSBO
      // binding 4: Interpolated Cache SSBO
      // binding 5: CacheAllInCell SSBO
      uint32_t densityInputBinding = 1;
      uint32_t blockOutputBinding = 2;
      uint32_t regionPoolBinding = 3;
      uint32_t interpCacheBinding = 4;
      uint32_t cacheAllInCellBinding = 5;

      // Set 1: NoiseData (与 Phase 1/2 共享，binding 0)

      // ============================================================================
      // 噪声索引配置 (来自 IR 分析器的通用化逻辑)
      // ============================================================================
      // 对于每个噪声，根据 IR 是否包含 Interpolated 节点来决定数据源：
      // - UseInterpCache = true: 从 Interpolated Cache 读取 (Index 是 InterpCache slot)
      // - UseInterpCache = false: 使用 NormalNoise 直接计算 (Index 是噪声数组索引)

      // OreVein 噪声
      uint32_t veinToggleCacheIdx = 0;      // 索引 (InterpCache slot 或 NormalNoise index)
      uint32_t veinRidgedCacheIdx = 1;      // 索引
      uint32_t veinGapNoiseIdx = 0;         // 索引
      bool veinToggleUseInterpCache = true; // veinToggle 是否从 InterpCache 读取
      bool veinRidgedUseInterpCache = true; // veinRidged 是否从 InterpCache 读取
      bool veinGapUseInterpCache = false;   // veinGap 是否从 InterpCache 读取

      // Aquifer 噪声 (4 个噪声，每个可能来自 InterpCache 或 NormalNoise)
      uint32_t aquiferBarrierNoiseIdx = 0;
      uint32_t aquiferFloodednessNoiseIdx = 0;
      uint32_t aquiferSpreadNoiseIdx = 0;
      uint32_t aquiferLavaNoiseIdx = 0;
      bool aquiferBarrierUseInterpCache = false;
      bool aquiferFloodednessUseInterpCache = false;
      bool aquiferSpreadUseInterpCache = false;
      bool aquiferLavaUseInterpCache = false;

      // Interpolated Cache 布局参数 (Phase 3 從 Phase 1 讀取)
      uint32_t interpSliceSize = 245;       // 每层角点数 ((cellCountXZ + 1) * (activeCellCountY + 1))
      uint32_t interpTotalCorners = 0;      // 总角点数 (sliceSize * totalSlices)
      uint32_t interpActiveCellCountY = 48; // 有效 Y 区间的 cell 数量
      uint32_t interpMinCellY = 0;          // 有效 Y 区间的最小 cell 索引
      uint32_t interpNodeCount = 0;         // Interp 節點數量 (IR 中的 Interpolated 節點數)
      uint32_t interpTotalSlices = 5;       // X 方向 slice 數 (cellCountXZ + 1)

      // Region Cache 配置 (仅当 useAquiferRegionCache = true 时使用)
      uint32_t regionCustomNoiseCount = 0; // 自定义噪声数量 (除标准 8 个之外)

      // 最大批处理 Section 数量
      uint32_t maxSections = 64;

      // 调试模式: 直接把密度值映射为 block ID
      // 用于诊断 Phase 3 读取密度数据是否正确
      // 0 = 正常模式, 1 = 密度调试模式 (正密度=1/石头, 负密度=0/空气, NaN=3)
      uint32_t debugDensityMode = 0;

      // 根据 cellWidth/cellHeight 计算采样点数
      void updatePointCounts()
      {
        pointsX = 16 / cellWidth + 1;
        pointsY = 16 / cellHeight + 1;
        pointsZ = 16 / cellWidth + 1;
      }

      // 构建 RegionCache2DConfig
      RegionCache2DConfig toRegionConfig() const
      {
        RegionCache2DConfig rc;
        rc.customNoiseCount = regionCustomNoiseCount;
        rc.regionPoolBinding = regionPoolBinding;
        return rc;
      }

      static BlockGenConfig fromNoiseSettings(int noiseSizeHorizontal, int noiseSizeVertical)
      {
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
    inline std::string getBlockGenConfigConstantsGLSL(const BlockGenConfig &config)
    {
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
     * @brief 生成 Set 1 NoiseData SSBO 布局和访问函数
     *
     * 与 Phase 1/2 使用相同的 Set 1 布局，提供完整的噪声计算能力
     */
    inline std::string getBlockGenSet1NoiseBindingsGLSL()
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Set 1 噪声数据 SSBO (与 Phase 1/2 共享)\n";
      ss << "// ============================================================================\n\n";

      // PerlinNoise 定义结构
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "};\n\n";

      // NormalNoise 定义结构
      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "};\n\n";

      // NoiseData SSBO (Set 1, binding 0)
      ss << "layout(std430, set = 1, binding = 0) buffer NoiseData {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // NoiseData 访问函数
      ss << "PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {\n";
      ss << "    PerlinNoiseDef def;\n";
      ss << "    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];\n";
      ss << "    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];\n";
      ss << "    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);\n";
      ss << "    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);\n";
      ss << "    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;\n";
      ss << "    uint idx = baseOffset + noiseIdx * 20u;\n";
      ss << "    NormalNoiseDef def;\n";
      ss << "    def.first = getPerlinNoiseDef(idx);\n";
      ss << "    def.second = getPerlinNoiseDef(idx + 8u);\n";
      ss << "    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "int getOctavePerm(uint octaveIdx, int permIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;\n";
      ss << "    uint octaveBase = baseOffset + octaveIdx * 256u;\n";
      ss << "    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);\n";
      ss << "}\n\n";

      ss << "vec4 getOctaveData(uint octaveIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;\n";
      ss << "    uint metaBase = baseOffset + octaveIdx * 4u;\n";
      ss << "    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);\n";
      ss << "    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);\n";
      ss << "    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);\n";
      ss << "    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);\n";
      ss << "    return vec4(xo, yo, zo, amplitude);\n";
      ss << "}\n\n";

      return ss.str();
    }

    /**
     * @brief 生成噪声采样函数库 (Perlin, NormalNoise)
     */
    inline std::string getBlockGenNoiseLibraryGLSL()
    {
      return R"GLSL(
// ============================================================================
// 噪声采样函数库
// ============================================================================

const float PERLIN_ROUND_OFF = 3.3554432e7;

float perlinWrap(float value) {
    return value - floor(value / PERLIN_ROUND_OFF + 0.5) * PERLIN_ROUND_OFF;
}

float fade(float t) {
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
}

float noiseLerp(float a, float b, float t) {
    return mix(a, b, t);
}

float grad(int hash, float x, float y, float z) {
    int h = hash & 15;
    float u = (h < 8) ? x : y;
    float v = (h < 4) ? y : ((h == 12 || h == 14) ? x : z);
    return (((h & 1) == 0) ? u : -u) + (((h & 2) == 0) ? v : -v);
}

float sampleOctave(uint octaveIdx, float inX, float inY, float inZ) {
    vec4 octaveData = getOctaveData(octaveIdx);
    
    float x = inX + octaveData.x;
    float y = inY + octaveData.y;
    float z = inZ + octaveData.z;
    
    int ix = int(floor(x)) & 255;
    int iy = int(floor(y)) & 255;
    int iz = int(floor(z)) & 255;
    float fx = x - floor(x);
    float fy = y - floor(y);
    float fz = z - floor(z);
    
    float u = fade(fx);
    float v = fade(fy);
    float w = fade(fz);
    
    int A  = (getOctavePerm(octaveIdx, ix) + iy) & 255;
    int AA = (getOctavePerm(octaveIdx, A) + iz) & 255;
    int AB = (getOctavePerm(octaveIdx, (A + 1) & 255) + iz) & 255;
    int B  = (getOctavePerm(octaveIdx, (ix + 1) & 255) + iy) & 255;
    int BA = (getOctavePerm(octaveIdx, B) + iz) & 255;
    int BB = (getOctavePerm(octaveIdx, (B + 1) & 255) + iz) & 255;
    
    float g000 = grad(getOctavePerm(octaveIdx, AA),           fx,       fy,       fz);
    float g100 = grad(getOctavePerm(octaveIdx, BA),           fx - 1.0, fy,       fz);
    float g010 = grad(getOctavePerm(octaveIdx, AB),           fx,       fy - 1.0, fz);
    float g110 = grad(getOctavePerm(octaveIdx, BB),           fx - 1.0, fy - 1.0, fz);
    float g001 = grad(getOctavePerm(octaveIdx, (AA + 1) & 255), fx,       fy,       fz - 1.0);
    float g101 = grad(getOctavePerm(octaveIdx, (BA + 1) & 255), fx - 1.0, fy,       fz - 1.0);
    float g011 = grad(getOctavePerm(octaveIdx, (AB + 1) & 255), fx,       fy - 1.0, fz - 1.0);
    float g111 = grad(getOctavePerm(octaveIdx, (BB + 1) & 255), fx - 1.0, fy - 1.0, fz - 1.0);
    
    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);
    
    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);
    
    return noiseLerp(y0, y1, w);
}

float samplePerlinNoise(PerlinNoiseDef def, float x, float y, float z) {
    float result = 0.0;
    float inputFactor = def.lowestFreqInputFactor;
    float valueFactor = def.lowestFreqValueFactor;
    
    for (uint i = 0u; i < def.octaveCount; i++) {
        uint octaveIdx = def.octaveOffset + i;
        vec4 octaveData = getOctaveData(octaveIdx);
        float amplitude = octaveData.w;
        
        if (amplitude != 0.0) {
            float octaveVal = sampleOctave(octaveIdx, 
                                           perlinWrap(x * inputFactor), 
                                           perlinWrap(y * inputFactor), 
                                           perlinWrap(z * inputFactor));
            result += amplitude * valueFactor * octaveVal;
        }
        
        inputFactor *= 2.0;
        valueFactor *= 0.5;
    }
    
    return result;
}

const float NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

float sampleNormalNoise(uint noiseIdx, float x, float y, float z) {
    NormalNoiseDef def = getNormalNoiseDef(noiseIdx);
    
    float firstVal = samplePerlinNoise(def.first, x, y, z);
    float secondVal = samplePerlinNoise(def.second,
                                        x * NORMAL_NOISE_INPUT_FACTOR,
                                        y * NORMAL_NOISE_INPUT_FACTOR,
                                        z * NORMAL_NOISE_INPUT_FACTOR);
    
    return (firstVal + secondVal) * def.valueFactor;
}

)GLSL";
    }

    /**
     * @brief 生成 Set 0 SSBO 布局定义 (新布局)
     *
     * Set 0 bindings:
     * - binding 0: SectionParams UBO
     * - binding 1: DensityBuffer
     * - binding 2: BlockOutputBuffer
     * - binding 3: RegionPool SSBO
     * - binding 4: Interpolated Cache SSBO
     * - binding 5: CacheAllInCell SSBO
     */
    inline std::string getBlockGenSSBOLayouts(const BlockGenConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Set 0 SSBO 布局定义\n";
      ss << "// ============================================================================\n\n";

      // Density 输入 SSBO (binding 1)
      ss << "layout(set = 0, binding = 1) readonly buffer DensityBuffer {\n";
      ss << "    // 布局: [sectionIdx * TOTAL_SAMPLE_POINTS + pointIdx]\n";
      ss << "    float samples[];\n";
      ss << "} uDensity;\n\n";

      // Block 输出 SSBO (binding 2)
      ss << "layout(set = 0, binding = 2) writeonly buffer BlockOutputBuffer {\n";
      ss << "    // 布局: [sectionIdx * 4096 + blockIdx]\n";
      ss << "    // blockIdx: (y << 8) | (z << 4) | x (Y-Z-X 排列)\n";
      ss << "    uint blocks[];\n";
      ss << "} uBlockOutput;\n\n";

      // Interpolated Cache SSBO (binding 4)
      ss << "layout(set = 0, binding = 4) readonly buffer InterpCacheBuffer {\n";
      ss << "    // Phase 1 角点缓存输出\n";
      ss << "    // 布局: [nodeIdx * totalCorners + sliceIdx * sliceSize + cornerIdx]\n";
      ss << "    float corners[];\n";
      ss << "} uInterpCache;\n\n";

      // CacheAllInCell SSBO (binding 5)
      ss << "layout(set = 0, binding = 5) readonly buffer CacheAllInCellBuffer {\n";
      ss << "    // CacheAllInCell 缓存\n";
      ss << "    float values[];\n";
      ss << "} uCacheAllInCell;\n\n";

      return ss.str();
    }

    /**
     * @brief 生成 Aquifer/OreVein 直接噪声计算函数
     *
     * 使用 Set 1 的 NoiseData 直接计算 Aquifer 和 OreVein 噪声
     * 替代从 Phase 2 SSBO 读取插值的旧方法
     */
    inline std::string getBlockGenDirectNoiseComputeGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// 直接噪声计算函数 (使用 Set 1 NoiseData)\n";
      ss << "// ============================================================================\n\n";

      if (config.enableAquifer)
      {
        // Aquifer 需要的 4 个噪声 (noiseIdx 需要从配置获取，暂时硬编码)
        ss << R"GLSL(
// Aquifer 噪声计算 (直接从 NoiseData 采样)
// 噪声索引需要从 IR 配置中获取

// 计算 Aquifer barrier 噪声 (yScale = 0.5)
float computeAquiferBarrier(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY * 0.5, worldZ);
}

// 计算 Aquifer floodedness 噪声 (yScale = 0.67)
float computeAquiferFloodedness(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY * 0.67, worldZ);
}

// 计算 Aquifer fluidSpread 噪声 (yScale = 0.7142857142857143)
float computeAquiferFluidSpread(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY * 0.7142857142857143, worldZ);
}

// 计算 Aquifer lava 噪声 (yScale = 1.0)
float computeAquiferLava(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY, worldZ);
}

)GLSL";
      }

      if (config.enableOreVein)
      {
        ss << R"GLSL(
// OreVein 噪声计算 (直接从 NoiseData 采样)
// 用于没有 Interpolated 节点的情况

// veinToggle 噪声 (纯 NormalNoise 版本)
float computeOreVeinToggle(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY, worldZ);
}

// veinRidged 噪声 (纯 NormalNoise 版本)
float computeOreVeinRidged(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY, worldZ);
}

// veinGap 噪声
float computeOreVeinGap(float worldX, float worldY, float worldZ, uint noiseIdx) {
    return sampleNormalNoise(noiseIdx, worldX, worldY, worldZ);
}

)GLSL";
      }

      return ss.str();
    }

    /**
     * @brief 生成缓存读取函数
     *
     * 用于读取:
     * - Erosion 从 RegionPool Cache2D (2D 噪声)
     * - Depth 直接计算 (3D 函数)
     * - Interpolated Cache 角点数据 (用于包含 Interpolated 节点的 DensityFunction)
     */
    inline std::string getBlockGenNoiseReadersGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// 缓存读取函数\n";
      ss << "// ============================================================================\n\n";

      // Erosion 和 Depth 读取 (Aquifer 需要)
      if (config.enableAquifer)
      {
        ss << R"GLSL(
// ============================================================================
// Erosion 从 RegionPool Cache2D 读取 (2D 噪声)
// Depth 是 3D 函数，直接计算 (不能 2D 缓存)
// ============================================================================

// 从 RegionPool 读取 Erosion (2D 噪声, Y 无关)
float getErosionFromRegionCache(int worldX, int worldZ, SectionRegionParams p) {
    int chunkX = floorDivInt(worldX, 16);
    int chunkZ = floorDivInt(worldZ, 16);
    
    int localX = worldX - chunkX * 16;
    int localZ = worldZ - chunkZ * 16;
    
    uint px0 = uint(localX) / 4u;
    uint pz0 = uint(localZ) / 4u;
    uint px1 = min(px0 + 1u, 4u);
    uint pz1 = min(pz0 + 1u, 4u);
    
    float tx = float(localX % 4) / 4.0;
    float tz = float(localZ % 4) / 4.0;
    
    float e00 = readRegionCache2D(chunkX, chunkZ, 3u, px0, pz0, p);  // EROSION = 3
    float e10 = readRegionCache2D(chunkX, chunkZ, 3u, px1, pz0, p);
    float e01 = readRegionCache2D(chunkX, chunkZ, 3u, px0, pz1, p);
    float e11 = readRegionCache2D(chunkX, chunkZ, 3u, px1, pz1, p);
    
    float ex0 = mix(e00, e10, tx);
    float ex1 = mix(e01, e11, tx);
    return mix(ex0, ex1, tz);
}

// 计算 Depth (3D 函数，直接计算)
float getDepthFromRegionCache(int worldX, int worldY, int worldZ, SectionRegionParams p) {
    // Minecraft 1.21 depth = yClampedGradient(-64, 320, 2.5, -2.5)
    float gradient = mix(2.5, -2.5, clamp((float(worldY) - (-64.0)) / (320.0 - (-64.0)), 0.0, 1.0));
    return gradient;
}

)GLSL";
      }

      // Interpolated Cache 读取函数 (用于从 Phase 1 角点缓存读取)
      // 使用编译时常量 + regionParams 中的动态参数
      ss << R"GLSL(
// ============================================================================
// Interpolated Cache 读取函数 (从 Phase 1 角点缓存读取)
// ============================================================================

// Phase 1 布局: [columnSlot * interpNodeCount * pointsPerColumn + nodeIdx * pointsPerColumn + sliceX * sliceSize + cornerInSlice]
// - columnSlot: Column 在批次中的槽位索引 (从 regionParams.columnSlotIdx 获取)
// - nodeIdx: Interpolated 节点索引
// - sliceX: X 方向的 slice 索引 (0 到 cellCountXZ)
// - cornerInSlice: z * (activeCellCountY + 1) + relCellY

// 从 Interpolated Cache 读取角点值 (使用预计算的基地址)
float readInterpCornerDirect(uint nodeBase, uint sliceX, uint cornerInSlice, uint sliceSize) {
    uint offset = nodeBase + sliceX * sliceSize + cornerInSlice;
    return uInterpCache.corners[offset];
}

)GLSL";

      // 生成 Interp 布局编译时常量
      ss << "// Interp Cache 布局常量 (编译时)\n";
      ss << "const uint INTERP_SLICE_SIZE = " << config.interpSliceSize << "u;\n";
      ss << "const uint INTERP_ACTIVE_CELL_COUNT_Y = " << config.interpActiveCellCountY << "u;\n";
      ss << "const uint INTERP_MIN_CELL_Y = " << config.interpMinCellY << "u;\n";
      ss << "const uint INTERP_NODE_COUNT = " << config.interpNodeCount << "u;\n";
      ss << "const uint INTERP_TOTAL_SLICES = " << config.interpTotalSlices << "u;\n";
      ss << "const uint INTERP_POINTS_PER_COLUMN = INTERP_SLICE_SIZE * INTERP_TOTAL_SLICES;\n";
      ss << "\n";

      ss << R"GLSL(
// 对 Interpolated 节点进行三线性插值
// 使用 Phase 1 计算的角点缓存
//
// 参数:
//   nodeIdx: 缓存节点索引
//   localX, localY, localZ: section 内局部坐标 (0-15)
//   regionParams: 从 UBO 获取的 Section 参数 (包含 columnSlotIdx, sectionWorldY 等)
//
// 注意: 这个函数需要从 Section 内部坐标转换到 Column 级别坐标
float getInterpolatedFromCache(
    uint nodeIdx,
    int localX, int localY, int localZ,
    SectionRegionParams regionParams
) {
    // 1. 从 regionParams 获取动态参数
    uint columnSlotIdx = regionParams.columnSlotIdx;
    
    // 计算 Section 在 Column 中的索引 (从 sectionWorldY 推导)
    // sectionWorldY 是 Section 底部的世界 Y 坐标
    // sectionInColumn = (sectionWorldY - minWorldY) / 16
    int minWorldY = regionParams.minWorldY;
    uint sectionInColumn = uint((regionParams.sectionWorldY - minWorldY) / 16);
    
    // 2. 将 Section 内部 Y 转换为 Column 级别 Y
    uint columnY = uint(localY) + sectionInColumn * 16u;
    
    // 3. 计算 cell 坐标
    uint cellX = uint(localX) / CELL_WIDTH;
    uint cellY = columnY / CELL_HEIGHT;        // 基于 Column 级别的 Y
    uint cellZ = uint(localZ) / CELL_WIDTH;
    
    // 4. 计算插值权重
    float tx = float(uint(localX) % CELL_WIDTH) / float(CELL_WIDTH);
    float ty = float(columnY % CELL_HEIGHT) / float(CELL_HEIGHT);  // 基于 Column Y
    float tz = float(uint(localZ) % CELL_WIDTH) / float(CELL_WIDTH);
    
    // 5. 计算相对 Y 索引 (相对于 minCellY)
    uint relCellY = cellY - INTERP_MIN_CELL_Y;
    
    // 6. 计算节点基地址
    uint nodeBase = columnSlotIdx * INTERP_NODE_COUNT * INTERP_POINTS_PER_COLUMN + nodeIdx * INTERP_POINTS_PER_COLUMN;
    
    // 7. 计算 cornerInSlice
    // 布局: cornerInSlice = z * (activeCellCountY + 1) + relCellY
    uint activeCellCountYPlus1 = INTERP_ACTIVE_CELL_COUNT_Y + 1u;
    uint corner00 = cellZ * activeCellCountYPlus1 + relCellY;       // (z, y)
    uint corner01 = cellZ * activeCellCountYPlus1 + (relCellY + 1u); // (z, y+1)
    uint corner10 = (cellZ + 1u) * activeCellCountYPlus1 + relCellY; // (z+1, y)
    uint corner11 = (cellZ + 1u) * activeCellCountYPlus1 + (relCellY + 1u); // (z+1, y+1)
    
    // 8. 读取 8 个角点
    float noise000 = readInterpCornerDirect(nodeBase, cellX,      corner00, INTERP_SLICE_SIZE); // (x=0, y=0, z=0)
    float noise001 = readInterpCornerDirect(nodeBase, cellX,      corner10, INTERP_SLICE_SIZE); // (x=0, y=0, z=1)
    float noise010 = readInterpCornerDirect(nodeBase, cellX,      corner01, INTERP_SLICE_SIZE); // (x=0, y=1, z=0)
    float noise011 = readInterpCornerDirect(nodeBase, cellX,      corner11, INTERP_SLICE_SIZE); // (x=0, y=1, z=1)
    float noise100 = readInterpCornerDirect(nodeBase, cellX + 1u, corner00, INTERP_SLICE_SIZE); // (x=1, y=0, z=0)
    float noise101 = readInterpCornerDirect(nodeBase, cellX + 1u, corner10, INTERP_SLICE_SIZE); // (x=1, y=0, z=1)
    float noise110 = readInterpCornerDirect(nodeBase, cellX + 1u, corner01, INTERP_SLICE_SIZE); // (x=1, y=1, z=0)
    float noise111 = readInterpCornerDirect(nodeBase, cellX + 1u, corner11, INTERP_SLICE_SIZE); // (x=1, y=1, z=1)
    
    // 9. 三线性插值 (X → Y → Z 顺序)
    return trilinear(noise000, noise100, noise010, noise110, noise001, noise101, noise011, noise111, vec3(tx, ty, tz));
}

)GLSL";

      return ss.str();
    }

    /**
     * @brief 生成三线性插值函数 (动态采样精度版本)
     *
     * 采样精度通过 Push Constants 传入，支持运行时配置
     * - cellWidth/cellHeight 决定单元格大小
     * - pointsX/Y/Z 决定采样点数量
     */
    inline std::string getBlockGenTrilinearGLSL()
    {
      return R"GLSL(
// ============================================================================
// 三线性插值 (动态采样精度)
// ============================================================================

// 从密度采样网格读取值
// 布局: Y-Z-X 顺序 (与 Phase 2 CoordLUT 一致)
// idx = gridY * POINTS_Z * POINTS_X + gridZ * POINTS_X + gridX
float readDensitySample(uint sectionOffset, uint gridX, uint gridY, uint gridZ,
                        uint pointsX, uint pointsY) {
    // 注意: 这里 pointsY 实际上未使用，使用全局常量 POINTS_Z 和 POINTS_X
    uint idx = gridY * POINTS_Z * POINTS_X + gridZ * POINTS_X + gridX;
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
     * 通用化逻辑：根据配置决定每个噪声的数据源
     * - UseInterpCache = true: 从 Interpolated Cache 读取
     * - UseInterpCache = false: 使用 NormalNoise 直接计算
     */
    inline std::string getBlockGenOreVeinWrapperGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;
      ss << R"GLSL(
// ============================================================================
// OreVein 包装函数 (通用化模式)
// 每个噪声根据配置决定从 InterpCache 读取还是直接计算
// ============================================================================

// 计算 OreVein，根据配置动态选择数据源
uint computeOreVeinFromCache(
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    SectionRegionParams regionParams
) {
)GLSL";

      // 添加噪声索引定义
      ss << "    // 噪声索引 (InterpCache slot 或 NormalNoise index)\n";
      ss << "    const uint VEIN_TOGGLE_IDX = " << config.veinToggleCacheIdx << "u;\n";
      ss << "    const uint VEIN_RIDGED_IDX = " << config.veinRidgedCacheIdx << "u;\n";
      ss << "    const uint VEIN_GAP_IDX = " << config.veinGapNoiseIdx << "u;\n\n";

      // veinToggle: 根据配置选择数据源
      if (config.veinToggleUseInterpCache)
      {
        ss << "    // veinToggle: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float veinToggle = getInterpolatedFromCache(VEIN_TOGGLE_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // veinToggle: 直接计算 (纯 NormalNoise)\n";
        ss << "    float veinToggle = computeOreVeinToggle(float(worldX), float(worldY), float(worldZ), VEIN_TOGGLE_IDX);\n\n";
      }

      // veinRidged: 根据配置选择数据源
      if (config.veinRidgedUseInterpCache)
      {
        ss << "    // veinRidged: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float veinRidged = getInterpolatedFromCache(VEIN_RIDGED_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // veinRidged: 直接计算 (纯 NormalNoise)\n";
        ss << "    float veinRidged = computeOreVeinRidged(float(worldX), float(worldY), float(worldZ), VEIN_RIDGED_IDX);\n\n";
      }

      // veinGap: 根据配置选择数据源
      if (config.veinGapUseInterpCache)
      {
        ss << "    // veinGap: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float veinGap = getInterpolatedFromCache(VEIN_GAP_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // veinGap: 直接计算 (纯 NormalNoise, per-block 精度)\n";
        ss << "    float veinGap = computeOreVeinGap(float(worldX), float(worldY), float(worldZ), VEIN_GAP_IDX);\n\n";
      }

      ss << R"GLSL(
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
      return ss.str();
    }

    /**
     * @brief 生成 Aquifer 包装函数 (通用化版本)
     *
     * 通用化逻辑：根据配置决定每个噪声的数据源
     * - UseInterpCache = true: 从 Interpolated Cache 读取
     * - UseInterpCache = false: 使用 NormalNoise 直接计算
     *
     * erosion 是 2D 噪声 -> 从 RegionPool Cache2D 读取
     * depth 是 3D 函数 -> 直接计算
     */
    inline std::string getBlockGenAquiferWrapperCachedGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;
      ss << R"GLSL(
// ============================================================================
// Aquifer 包装函数 (通用化版本)
// 每个噪声根据配置决定从 InterpCache 读取还是直接计算
// ============================================================================

// Aquifer 结果转方块 ID
uint aquiferResultToBlockId(uint aquiferResult) {
    switch (aquiferResult) {
        case FLUID_WATER: return BLOCK_ID_WATER;
        case FLUID_LAVA:  return BLOCK_ID_LAVA;
        default:          return BLOCK_ID_AIR;  // 包括 FLUID_AIR 和 0 (保持原密度)
    }
}

// 计算 Aquifer，根据配置动态选择数据源
uint computeAquiferDirect(
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    SectionRegionParams regionParams,
    out float modifiedDensity
) {
)GLSL";

      // 添加噪声索引定义
      ss << "    // 噪声索引 (InterpCache slot 或 NormalNoise index)\n";
      ss << "    const uint AQUIFER_BARRIER_IDX = " << config.aquiferBarrierNoiseIdx << "u;\n";
      ss << "    const uint AQUIFER_FLOODEDNESS_IDX = " << config.aquiferFloodednessNoiseIdx << "u;\n";
      ss << "    const uint AQUIFER_SPREAD_IDX = " << config.aquiferSpreadNoiseIdx << "u;\n";
      ss << "    const uint AQUIFER_LAVA_IDX = " << config.aquiferLavaNoiseIdx << "u;\n\n";

      // barrierNoise: 根据配置选择数据源
      if (config.aquiferBarrierUseInterpCache)
      {
        ss << "    // barrierNoise: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float barrierNoise = getInterpolatedFromCache(AQUIFER_BARRIER_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // barrierNoise: 直接计算 (纯 NormalNoise, per-block 精度)\n";
        ss << "    float barrierNoise = computeAquiferBarrier(float(worldX), float(worldY), float(worldZ), AQUIFER_BARRIER_IDX);\n\n";
      }

      // floodednessNoise: 根据配置选择数据源
      if (config.aquiferFloodednessUseInterpCache)
      {
        ss << "    // floodednessNoise: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float floodednessNoise = getInterpolatedFromCache(AQUIFER_FLOODEDNESS_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // floodednessNoise: 直接计算 (纯 NormalNoise, per-block 精度)\n";
        ss << "    float floodednessNoise = computeAquiferFloodedness(float(worldX), float(worldY), float(worldZ), AQUIFER_FLOODEDNESS_IDX);\n\n";
      }

      // spreadNoise: 根据配置选择数据源
      if (config.aquiferSpreadUseInterpCache)
      {
        ss << "    // spreadNoise: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float spreadNoise = getInterpolatedFromCache(AQUIFER_SPREAD_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // spreadNoise: 直接计算 (纯 NormalNoise, per-block 精度)\n";
        ss << "    float spreadNoise = computeAquiferFluidSpread(float(worldX), float(worldY), float(worldZ), AQUIFER_SPREAD_IDX);\n\n";
      }

      // lavaNoise: 根据配置选择数据源
      if (config.aquiferLavaUseInterpCache)
      {
        ss << "    // lavaNoise: 从 Interpolated Cache 读取 (IR 包含 Interpolated 节点)\n";
        ss << "    float lavaNoise = getInterpolatedFromCache(AQUIFER_LAVA_IDX, localX, localY, localZ, regionParams);\n\n";
      }
      else
      {
        ss << "    // lavaNoise: 直接计算 (纯 NormalNoise, per-block 精度)\n";
        ss << "    float lavaNoise = computeAquiferLava(float(worldX), float(worldY), float(worldZ), AQUIFER_LAVA_IDX);\n\n";
      }

      ss << R"GLSL(
    // 从 RegionPool Cache2D 读取 erosion (2D 噪声!)
    float erosion = getErosionFromRegionCache(worldX, worldZ, regionParams);
    
    // 直接计算 depth (3D 函数)
    float depth = getDepthFromRegionCache(worldX, worldY, worldZ, regionParams);
    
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
      return ss.str();
    }

    /**
     * @brief 生成统一方块决策函数 (直接噪声计算版本)
     *
     * Aquifer 噪声直接计算 (per-block 精度)
     * OreVein: veinToggle/veinRidged 从缓存读取, veinGap 直接计算
     */
    inline std::string getBlockGenDecisionGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;

      // 注意: Interp Cache 布局常量已在 getRegionCache2DWithInterpReadGLSL 中定义
      // INTERP_SLICE_SIZE, INTERP_ACTIVE_CELL_COUNT_Y, INTERP_MIN_CELL_Y, INTERP_NODE_COUNT, INTERP_TOTAL_SLICES

      if (config.enableAquifer)
      {
        // 使用直接计算的版本 - 需要 SectionRegionParams 参数
        ss << R"GLSL(
// ============================================================================
// 统一方块决策函数 (直接噪声计算版本)
// ============================================================================

uint decideBlockType(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    SectionRegionParams regionParams
) {
    // ========================================
    // 首先调用 Aquifer 判断 (直接计算噪声, per-block 精度)
    // Aquifer 可能修改密度值 (水下洞穴等)
    // ========================================
    float modifiedDensity = density;
    uint aquiferResult = computeAquiferDirect(
        localX, localY, localZ,
        worldX, worldY, worldZ,
        density, regionParams, modifiedDensity
    );
    
    // Aquifer 返回值:
    // - FLUID_NONE (3): 保持原密度，继续判断固体/空气
    // - FLUID_WATER (0): 填充水
    // - FLUID_LAVA (1): 填充岩浆
    // - FLUID_AIR (2): 填充空气 (高空 skipSamplingAboveY 优化)
    if (aquiferResult == FLUID_WATER) {
        return BLOCK_ID_WATER;
    }
    if (aquiferResult == FLUID_LAVA) {
        return BLOCK_ID_LAVA;
    }
    if (aquiferResult == FLUID_AIR) {
        return BLOCK_ID_AIR;
    }
    // FLUID_NONE: 使用修改后的密度继续判断
    
    // 使用 Aquifer 修改后的密度继续判断
    density = modifiedDensity;
)GLSL";
      }
      else
      {
        // 无 Aquifer 版本 - 需要 SectionRegionParams 参数以保持函数签名一致
        ss << R"GLSL(
// ============================================================================
// 统一方块决策函数 (无 Aquifer，使用简化逻辑)
// ============================================================================

uint decideBlockType(
    uint sectionIdx,
    int localX, int localY, int localZ,
    int worldX, int worldY, int worldZ,
    float density,
    SectionRegionParams regionParams  // 保持函数签名一致
) {
)GLSL";
      }

      ss << R"GLSL(
    // ========================================
    // 核心分支: 固体 vs 非固体
    // ========================================
    
    if (density > 0.0) {
        // 固体方块
)GLSL";

      if (config.enableOreVein)
      {
        ss << R"GLSL(
        // 检查矿脉 (veinToggle/veinRidged 从缓存, veinGap 直接计算)
        uint oreResult = computeOreVeinFromCache(
            localX, localY, localZ,
            worldX, worldY, worldZ,
            regionParams
        );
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
        // 非固体方块
)GLSL";

      if (!config.enableAquifer)
      {
        // 禁用 Aquifer 时: 简化版本，不含流体，所有负密度都是空气
        ss << R"GLSL(
        // 简化版本 (无 Aquifer): 所有负密度方块都是空气，不生成流体
        return BLOCK_ID_AIR;
    }
}

)GLSL";
      }
      else
      {
        // 启用 Aquifer 时: Aquifer 函数已在前面处理过流体
        ss << R"GLSL(
        // Aquifer 模式: 非流体的负密度方块是空气
        return BLOCK_ID_AIR;
    }
}

)GLSL";
      }

      return ss.str();
    }

    /**
     * @brief 生成 SectionBlockTask GLSL 結構體定義 (扁平化架構)
     *
     * 對應 C++ 結構 SectionBlockTask (128 bytes)
     * 用於 Phase 3 Block Generation 的扁平化任務調度
     */
    inline std::string getBlockTaskStructGLSL()
    {
      return R"GLSL(
// ============================================================================
// SectionBlockTask 結構體 (128 bytes, std430 對齊)
// ============================================================================

struct SectionBlockTask {
    // Group 1: 基本任務信息 (16 bytes)
    uint columnIdx;            // 對應的 Column 索引
    uint sectionY;             // Section Y 索引 (0-23)
    uint densitySampleOffset;  // Phase 2 採樣密度輸出偏移 (floats)
    uint blockOutputOffset;    // Block 輸出 SSBO 偏移 (packed uint32)

    // Group 2: Section 世界坐標 (16 bytes)
    int sectionWorldX;         // Section 世界坐標 X (方塊)
    int sectionWorldY;         // Section 世界坐標 Y (方塊)
    int sectionWorldZ;         // Section 世界坐標 Z (方塊)
    int taskType;              // SectionTaskType 枚舉值

    // Group 3: 世界參數 (16 bytes)
    int seaLevel;              // 海平面高度
    int minWorldY;             // 世界最小 Y
    int maxWorldY;             // 世界最大 Y
    int coarseSurfaceY;        // 粗粒度表面 Y

    // Group 4: Chunk 坐標和索引 (16 bytes)
    int currentChunkX;         // 當前 Chunk X 坐標
    int currentChunkZ;         // 當前 Chunk Z 坐標
    uint sectionIndex;         // 批處理中的 Section 索引
    uint columnSlotIdx;        // Column 在批次中的槽位索引

    // Group 5-6: Region Pool 訪問參數 (48 bytes)
    int regionSlots[4];        // 4 個 Region Slot 索引 (16 bytes)
    int regionBaseChunks[8];   // 4 個 Region 的基準 Chunk 坐標 (32 bytes)

    // Group 7: 保留空間 (16 bytes)
    uint _reserved[4];
};

)GLSL";
    }

    /**
     * @brief 生成 Phase 3 Task SSBO 和 PrefixSum SSBO 綁定 (扁平化架構)
     *
     * Set 0 新增綁定:
     * - binding 6: TaskBuffer (SectionBlockTask[])
     * - binding 7: PrefixSumBuffer (uint[])
     */
    inline std::string getBlockGenTaskSSBOLayoutsGLSL()
    {
      return R"GLSL(
// ============================================================================
// Phase 3 扁平化任務 SSBO 定義
// ============================================================================

// Task SSBO (binding 6) - 存儲所有 SectionBlockTask
layout(std430, set = 0, binding = 6) readonly buffer TaskBuffer {
    SectionBlockTask tasks[];
} uTasks;

// PrefixSum SSBO (binding 7) - 存儲方塊數量前綴和及元數據
layout(std430, set = 0, binding = 7) readonly buffer PrefixSumBuffer {
    uint taskCount;    // 任務總數 (Section 數量)
    uint totalBlocks;  // 總方塊數 (用於 Indirect Dispatch)
    uint prefixSum[];  // prefixSum[taskCount + 1]: [taskIdx] = 前 taskIdx 個任務的累計方塊數
} uPrefixSum;

)GLSL";
    }

    /**
     * @brief 生成 Group-Level 二分查找函數
     */
    inline std::string getBlockGenBinarySearchGLSL()
    {
      return R"GLSL(
// ============================================================================
// Group-Level 二分查找 (查找 globalBlockIdx 對應的任務索引)
// ============================================================================

// 全局方塊索引到任務索引的二分查找
// 使用 shared memory 進行 Group-Level 查找
shared uint s_taskIdx;
shared uint s_taskStartBlock;

// 二分查找: 找到包含 globalBlockIdx 的任務
uint binarySearchTaskIndex(uint globalBlockIdx, uint taskCount) {
    // PrefixSum 布局: prefixSum[i] = 前 i 個任務的累計方塊數
    // prefixSum[0] = 0
    // 要找的是最大的 i 使得 prefixSum[i] <= globalBlockIdx
    
    uint left = 0u;
    uint right = taskCount;
    
    while (left < right) {
        uint mid = (left + right + 1u) / 2u;
        if (uPrefixSum.prefixSum[mid] <= globalBlockIdx) {
            left = mid;
        } else {
            right = mid - 1u;
        }
    }
    
    return left;
}

)GLSL";
    }

    /**
     * @brief 從 SectionBlockTask 構建 SectionRegionParams
     *
     * 將扁平化任務數據轉換為現有的 SectionRegionParams 格式，
     * 以便與現有的 Aquifer/OreVein 函數兼容
     *
     * 注意: SectionRegionParams 使用 ivec4 存儲 Region 參數，
     * 而 SectionBlockTask 使用 int[4] 和 int[8] 數組
     */
    inline std::string getBlockGenTaskToRegionParamsGLSL()
    {
      return R"GLSL(
// ============================================================================
// 從 SectionBlockTask 構建 SectionRegionParams
// ============================================================================

SectionRegionParams taskToRegionParams(SectionBlockTask task) {
    SectionRegionParams params;
    
    // Section 世界坐標 (Group 1)
    params.sectionWorldX = task.sectionWorldX;
    params.sectionWorldY = task.sectionWorldY;
    params.sectionWorldZ = task.sectionWorldZ;
    params.taskType = task.taskType;
    
    // 世界參數 (Group 2)
    params.seaLevel = task.seaLevel;
    params.minWorldY = task.minWorldY;
    params.maxWorldY = task.maxWorldY;
    params.coarseSurfaceY = task.coarseSurfaceY;
    
    // Chunk 坐標和索引 (Group 3)
    params.currentChunkX = task.currentChunkX;
    params.currentChunkZ = task.currentChunkZ;
    params.sectionIndex = task.sectionIndex;
    params.columnSlotIdx = task.columnSlotIdx;
    
    // Region Slots (使用 ivec4)
    params.regionSlots = ivec4(
        task.regionSlots[0],
        task.regionSlots[1],
        task.regionSlots[2],
        task.regionSlots[3]
    );
    
    // Region Base Chunks (兩個 ivec4)
    // regionBaseChunks[8]: [0,1]=R0(X,Z), [2,3]=R1(X,Z), [4,5]=R2(X,Z), [6,7]=R3(X,Z)
    params.regionBaseChunks0 = ivec4(
        task.regionBaseChunks[0], task.regionBaseChunks[1],  // Region 0 (X, Z)
        task.regionBaseChunks[2], task.regionBaseChunks[3]   // Region 1 (X, Z)
    );
    params.regionBaseChunks1 = ivec4(
        task.regionBaseChunks[4], task.regionBaseChunks[5],  // Region 2 (X, Z)
        task.regionBaseChunks[6], task.regionBaseChunks[7]   // Region 3 (X, Z)
    );
    
    return params;
}

)GLSL";
    }

    /**
     * @brief 生成 main 函數 (扁平化架構 - Indirect Dispatch)
     *
     * 使用:
     * - Task SSBO + PrefixSum SSBO
     * - Group-Level 二分查找
     * - local_size = 64
     */
    inline std::string getBlockGenMainGLSL(const BlockGenConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Phase 3 Block Generation Main 函數 (扁平化架構)\n";
      ss << "// ============================================================================\n\n";

      // 調試模式常量
      ss << "// 調試模式: " << config.debugDensityMode << " (0=正常, 1=密度調試)\n";
      ss << "const uint DEBUG_DENSITY_MODE = " << config.debugDensityMode << "u;\n\n";

      // 扁平化版本 - 使用 Indirect Dispatch 和 Group-Level 二分查找
      // 無 Push Constants - taskCount 從 PrefixSumBuffer 讀取
      ss << R"GLSL(
// WorkGroup: 64 線程 (固定 local_size)
layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

void main() {
    // ========================================================================
    // Step 1: 計算全局方塊索引
    // ========================================================================
    uint globalBlockIdx = gl_GlobalInvocationID.x;
    
    // 從 PrefixSum SSBO 讀取任務數量 (無 Push Constants)
    uint taskCount = uPrefixSum.taskCount;
    
    // ========================================================================
    // Step 2: Group-Level 二分查找 (由 thread 0 執行)
    // ========================================================================
    if (gl_LocalInvocationID.x == 0u) {
        s_taskIdx = binarySearchTaskIndex(globalBlockIdx, taskCount);
        s_taskStartBlock = uPrefixSum.prefixSum[s_taskIdx];
    }
    barrier();
    
    uint taskIdx = s_taskIdx;
    uint taskStartBlock = s_taskStartBlock;
    
    // ========================================================================
    // Step 3: 邊界檢查
    // ========================================================================
    // 確保在當前任務範圍內
    uint taskEndBlock = uPrefixSum.prefixSum[taskIdx + 1u];
    if (globalBlockIdx >= taskEndBlock) {
        return; // 超出當前批次範圍
    }
    
    // ========================================================================
    // Step 4: 獲取任務數據
    // ========================================================================
    SectionBlockTask task = uTasks.tasks[taskIdx];
    
    // 計算在當前 Section 內的方塊索引
    uint localBlockIdx = globalBlockIdx - taskStartBlock;
    
    // ========================================================================
    // Step 5: 解碼方塊坐標
    // ========================================================================
    // blockIdx 編碼: (y << 8) | (z << 4) | x (Y-Z-X 排列)
    int localX = int(localBlockIdx & 15u);
    int localZ = int((localBlockIdx >> 4) & 15u);
    int localY = int((localBlockIdx >> 8) & 15u);
    
    // 世界坐標
    int worldX = task.sectionWorldX + localX;
    int worldY = task.sectionWorldY + localY;
    int worldZ = task.sectionWorldZ + localZ;
    
    // ========================================================================
    // Step 6: 讀取密度數據並進行三線性插值
    // ========================================================================
    uint densityOffset = task.densitySampleOffset;
    float density = getInterpolatedDensity(
        densityOffset, localX, localY, localZ,
        CELL_WIDTH, CELL_HEIGHT, POINTS_X, POINTS_Y
    );
    
    // ========================================================================
    // Step 7: 構建 SectionRegionParams (用於 Aquifer/OreVein)
    // ========================================================================
    SectionRegionParams regionParams = taskToRegionParams(task);
    
    // ========================================================================
    // Step 8: 決策方塊類型
    // ========================================================================
    uint blockId;
    if (DEBUG_DENSITY_MODE == 1u) {
        // 調試模式 1: 直接把密度值映射為 block ID
        if (isnan(density) || isinf(density)) {
            blockId = 3u;  // bedrock 表示異常值
        } else if (density > 0.0) {
            blockId = 1u;  // stone (正密度=固體)
        } else {
            blockId = 0u;  // air (負密度=空氣)
        }
    } else if (DEBUG_DENSITY_MODE == 2u) {
        // 調試模式 2: 輸出 worldY / 16 作為 block ID
        blockId = uint(clamp((worldY + 64) / 16, 0, 255));
    } else if (DEBUG_DENSITY_MODE == 3u) {
        // 調試模式 3: 輸出 regionSlots[0] 值
        blockId = uint(task.regionSlots[0] + 100);
    } else if (DEBUG_DENSITY_MODE == 4u) {
        // 調試模式 4: 輸出 (blockY > skipSamplingY) ? 1 : 0
        int skipY = getOrComputeSkipSamplingAboveY(
            task.currentChunkX, task.currentChunkZ, regionParams
        );
        blockId = (worldY > skipY) ? 1u : 0u;
    } else if (DEBUG_DENSITY_MODE == 5u) {
        // 調試模式 5: 直接輸出 aquiferResult
        float modifiedDensity = density;
        uint aquiferResult = computeAquiferDirect(
            localX, localY, localZ,
            worldX, worldY, worldZ,
            density, regionParams, modifiedDensity
        );
        blockId = aquiferResult;
    } else {
        // 正常模式: 使用完整的方塊決策邏輯
        blockId = decideBlockType(taskIdx, localX, localY, localZ, worldX, worldY, worldZ, density, regionParams);
    }
    
    // ========================================================================
    // Step 9: 寫入輸出 SSBO (packed uint16 格式)
    // ========================================================================
    uint outputOffset = task.blockOutputOffset;
    uint packedIdx = outputOffset + (localBlockIdx >> 1u);
    uint blockId16 = blockId & 0xFFFFu;
    
    if ((localBlockIdx & 1u) == 0u) {
        atomicOr(uBlockOutput.blocks[packedIdx], blockId16);
    } else {
        atomicOr(uBlockOutput.blocks[packedIdx], blockId16 << 16u);
    }
}

)GLSL";
      return ss.str();
    }

    /**
     * @brief 生成完整的 Phase 3 Block Generation Shader (扁平化架構)
     *
     * 集成:
     * - 方塊 ID 常量
     * - SectionBlockTask 結構體
     * - Task SSBO 和 PrefixSum SSBO
     * - Group-Level 二分查找
     * - Set 1 NoiseData SSBO (與 Phase 1/2 共享)
     * - 噪聲採樣函數庫 (Perlin, NormalNoise)
     * - 完整 Aquifer 庫 (aquifer_glsl.h)
     * - 完整 OreVein 庫 (ore_vein_glsl.h)
     * - Set 0 SSBO 布局
     * - 三線性插值
     * - 直接噪聲計算函數
     * - 方塊決策邏輯
     * - main 函數
     *
     * Phase 3 擁有完整的噪聲計算能力，可以訪問:
     * - Set 0: Density/Block/緩存 SSBO + Task SSBO
     * - Set 1: NoiseData (與 Phase 1/2 共享)
     */
    inline std::string generateBlockGenShader(
        const BlockGenBlockIds &blockIds,
        const BlockGenConfig &config)
    {
      std::ostringstream ss;

      // Shader 頭部
      ss << "#version 450\n\n";

      // 方塊 ID 常量
      ss << blockIds.toGLSL();

      // 採樣配置常量 (必須在 SSBO 布局和噪聲讀取函數之前定義)
      ss << getBlockGenConfigConstantsGLSL(config);

      // SectionBlockTask 結構體 (扁平化架構)
      ss << getBlockTaskStructGLSL();

      // Region Cache 2D 庫 (總是需要)
      RegionCache2DConfig regionConfig = config.toRegionConfig();
      ss << "// ============================================================================\n";
      ss << "// Region Cache 2D 庫 (來自 region_cache2d_glsl.h)\n";
      ss << "// ============================================================================\n\n";
      ss << getRegionConstantsGLSL(regionConfig);
      ss << getRegionSectionUBOGLSL(); // SectionRegionParams 結構體
      ss << "\n";

      // Region Pool SSBO 和讀取函數 (Set 0, binding 3)
      ss << "// ============================================================================\n";
      ss << "// Region Pool SSBO 和讀取函數 (Set 0, binding 3)\n";
      ss << "// ============================================================================\n\n";
      ss << getRegionSSBOLayoutGLSL(regionConfig);
      ss << "\n";
      ss << getRegionAccessFunctionsGLSL(regionConfig);
      ss << "\n";

      // Set 1 NoiseData SSBO 和訪問函數 (與 Phase 1/2 共享)
      ss << getBlockGenSet1NoiseBindingsGLSL();
      ss << "\n";

      // 噪聲採樣函數庫 (Perlin, NormalNoise)
      ss << getBlockGenNoiseLibraryGLSL();
      ss << "\n";

      // 導入完整的 Aquifer 庫 (如果啟用)
      if (config.enableAquifer)
      {
        ss << "// ============================================================================\n";
        ss << "// 完整 Aquifer 庫 - Region Cache 版本 (來自 aquifer_glsl.h)\n";
        ss << "// ============================================================================\n\n";
        ss << getAquiferLibraryGLSLCached();
        ss << "\n";
      }

      // 導入完整的 OreVein 庫 (如果啟用)
      if (config.enableOreVein)
      {
        ss << "// ============================================================================\n";
        ss << "// 完整 OreVein 庫 (來自 ore_vein_glsl.h)\n";
        ss << "// ============================================================================\n\n";
        ss << getOreVeinLibraryGLSL();
        ss << "\n";
      }

      // Set 0 SSBO 布局 (Density, BlockOutput, Caches)
      ss << getBlockGenSSBOLayouts(config);

      // Task SSBO 和 PrefixSum SSBO (扁平化架構)
      ss << getBlockGenTaskSSBOLayoutsGLSL();

      // 三線性插值核心函數 (用於 Density 插值)
      ss << getBlockGenTrilinearGLSL();

      // 直接噪聲計算函數 (使用 Set 1 NoiseData)
      ss << getBlockGenDirectNoiseComputeGLSL(config);

      // 噪聲採樣點讀取和三線性插值函數 (用於讀取 Interpolated 緩存)
      ss << getBlockGenNoiseReadersGLSL(config);

      // Group-Level 二分查找函數
      ss << getBlockGenBinarySearchGLSL();

      // Task 到 RegionParams 轉換函數
      ss << getBlockGenTaskToRegionParamsGLSL();

      // Aquifer 包裝函數 (如果啟用)
      if (config.enableAquifer)
      {
        ss << getBlockGenAquiferWrapperCachedGLSL(config);
      }

      // OreVein 包裝函數 (如果啟用)
      if (config.enableOreVein)
      {
        ss << getBlockGenOreVeinWrapperGLSL(config);
      }

      // 方塊決策函數
      ss << getBlockGenDecisionGLSL(config);

      // Main 函數 (扁平化架構)
      ss << getBlockGenMainGLSL(config);

      return ss.str();
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
