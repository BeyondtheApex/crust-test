// =============================================================================
// PerlinSimplexNoise 多八度 2D Simplex Noise (装饰阶段)
// =============================================================================

// 注意: 使用与 EndIsland 相同的 Simplex Noise 常量 (F2, G2, GRAD2 等)
// 如果 EndIsland 未启用，这里需要重新定义

#ifndef SIMPLEX_CONSTANTS_DEFINED
#define SIMPLEX_CONSTANTS_DEFINED
const float PS_SQRT_3 = 1.7320508075688772;
const float PS_F2 = 0.5 * (PS_SQRT_3 - 1.0);
const float PS_G2 = (3.0 - PS_SQRT_3) / 6.0;

const vec2 PS_GRAD2[12] = vec2[12](
        vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
        vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
        vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
    );
#endif

// 获取 PerlinSimplex 实例的八度数据
int getSimplexOctavePerm(uint instanceIdx, uint octaveOffset, int permIdx) {
    // SimplexOctave = 1040 bytes = 260 uints
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    return int(uPerlinSimplex.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

vec2 getSimplexOctaveOffset(uint instanceIdx, uint octaveOffset) {
    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;
    float xo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 256u]);
    float yo = uintBitsToFloat(uPerlinSimplex.rawData[octaveBase + 257u]);
    return vec2(xo, yo);
}

// 获取 PerlinSimplex 实例头部信息
void getPerlinSimplexHeader(uint instanceIdx, out float freqInputFactor,
    out float freqValueFactor, out uint octaveCount,
    out uint validMask, out uint octaveArrayOffset) {
    // PerlinSimplexHeader = 32 bytes = 8 uints
    uint baseOffset = (uPerlinSimplex.headerArrayOffset / 4u) - 8u;
    uint headerBase = baseOffset + instanceIdx * 8u;

    freqInputFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 0u]);
    freqValueFactor = uintBitsToFloat(uPerlinSimplex.rawData[headerBase + 1u]);
    octaveCount = uPerlinSimplex.rawData[headerBase + 2u];
    validMask = uPerlinSimplex.rawData[headerBase + 3u];
    octaveArrayOffset = uPerlinSimplex.rawData[headerBase + 4u];
}

// 单八度 Simplex Noise 2D (用于 PerlinSimplex)
float simplexNoise2D_PS(uint octaveArrayBase, uint localOctaveIdx, float x, float y) {
    uint octaveOffset = octaveArrayBase + localOctaveIdx;

    // 倾斜到单纯形网格
    float s = (x + y) * PS_F2;
    int i = int(floor(x + s));
    int j = int(floor(y + s));

    // 反倾斜
    float t = float(i + j) * PS_G2;
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;

    // 三角形顺序
    int i1 = x0 > y0 ? 1 : 0;
    int j1 = x0 > y0 ? 0 : 1;

    float x1 = x0 - float(i1) + PS_G2;
    float y1 = y0 - float(j1) + PS_G2;
    float x2 = x0 - 1.0 + 2.0 * PS_G2;
    float y2 = y0 - 1.0 + 2.0 * PS_G2;

    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;

    uint baseOffset = (uPerlinSimplex.octaveArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveOffset * 260u;

    int pjj = int(uPerlinSimplex.rawData[octaveBase + uint(jj)]);
    int pjj1 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + j1) & 255)]);
    int pjj2 = int(uPerlinSimplex.rawData[octaveBase + uint((jj + 1) & 255)]);

    int gi0 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + pjj) & 255)]) % 12;
    int gi1 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + i1 + pjj1) & 255)]) % 12;
    int gi2 = int(uPerlinSimplex.rawData[octaveBase + uint((ii + 1 + pjj2) & 255)]) % 12;

    // 各角贡献
    float t0 = 0.5 - x0 * x0 - y0 * y0;
    float n0 = t0 < 0.0 ? 0.0 : t0 * t0 * t0 * t0 * dot(PS_GRAD2[gi0], vec2(x0, y0));

    float t1 = 0.5 - x1 * x1 - y1 * y1;
    float n1 = t1 < 0.0 ? 0.0 : t1 * t1 * t1 * t1 * dot(PS_GRAD2[gi1], vec2(x1, y1));

    float t2 = 0.5 - x2 * x2 - y2 * y2;
    float n2 = t2 < 0.0 ? 0.0 : t2 * t2 * t2 * t2 * dot(PS_GRAD2[gi2], vec2(x2, y2));

    return 70.0 * (n0 + n1 + n2);
}

// 完整的多八度 PerlinSimplexNoise
float computePerlinSimplexNoise(uint instanceIdx, float x, float y, bool useOffsets) {
    float freqInputFactor, freqValueFactor;
    uint octaveCount, validMask, octaveArrayBase;
    getPerlinSimplexHeader(instanceIdx, freqInputFactor, freqValueFactor,
        octaveCount, validMask, octaveArrayBase);

    float value = 0.0;
    float freq = freqInputFactor;
    uint localOctaveIdx = 0u;

    for (uint i = 0u; i < octaveCount && i < 16u; i++) {
        if ((validMask & (1u << i)) != 0u) {
            float sampleX = x * freq;
            float sampleY = y * freq;

            if (useOffsets) {
                vec2 offset = getSimplexOctaveOffset(instanceIdx, octaveArrayBase + localOctaveIdx);
                sampleX += offset.x;
                sampleY += offset.y;
            }

            float noiseVal = simplexNoise2D_PS(octaveArrayBase, localOctaveIdx, sampleX, sampleY);
            value += freqValueFactor * noiseVal;

            localOctaveIdx++;
        }

        freqValueFactor *= 2.0;
        freq /= 2.0;
    }

    return value;
}
