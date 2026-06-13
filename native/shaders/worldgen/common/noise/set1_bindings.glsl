// ============================================================================
// Set 1 噪声数据 SSBO (与 Phase 1/2/3 共享)
// ============================================================================

// PerlinNoise 定义结构
struct PerlinNoiseDef {
    uint octaveOffset;
    uint octaveCount;
    int firstOctave;
    float lowestFreqInputFactor;
    float lowestFreqValueFactor;
};

// NormalNoise 定义结构
struct NormalNoiseDef {
    PerlinNoiseDef first;
    PerlinNoiseDef second;
    float valueFactor;
};

// NoiseData SSBO (Set 1, binding 0)
layout(std430, set = 1, binding = 0) buffer NoiseData {
    uint normalNoiseCount;
    uint octaveCount;
    uint defArrayOffset;
    uint metaArrayOffset;
    uint permArrayOffset;
    uint _pad[3];
    uint rawData[];
} uNoiseData;

// 噪声数据访问函数 (从 uNoiseData SSBO 读取)
#include "worldgen/common/noise/access.glsl"
