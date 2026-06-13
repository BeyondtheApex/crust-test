// =============================================================================
// 噪声基础函数
// =============================================================================

// PerlinNoise.wrap() - 防止大坐标时的精度问题
// 匹配 Java: value - Math.floor(value / ROUND_OFF + 0.5) * ROUND_OFF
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

// =============================================================================
// 单八度 Perlin 采样 (使用 getOctaveData 获取原点和振幅)
// =============================================================================

float sampleOctave(uint octaveIdx, float inX, float inY, float inZ) {
    // 获取八度数据: vec4(xo, yo, zo, amplitude)
    vec4 octaveData = getOctaveData(octaveIdx);

    // 应用原点偏移
    float x = inX + octaveData.x;
    float y = inY + octaveData.y;
    float z = inZ + octaveData.z;

    // 计算整数和小数部分
    int ix = int(floor(x)) & 255;
    int iy = int(floor(y)) & 255;
    int iz = int(floor(z)) & 255;
    float fx = x - floor(x);
    float fy = y - floor(y);
    float fz = z - floor(z);

    float u = fade(fx);
    float v = fade(fy);
    float w = fade(fz);

    // 使用偏移访问 permutation 表
    int A = (getOctavePerm(octaveIdx, ix) + iy) & 255;
    int AA = (getOctavePerm(octaveIdx, A) + iz) & 255;
    int AB = (getOctavePerm(octaveIdx, (A + 1) & 255) + iz) & 255;
    int B = (getOctavePerm(octaveIdx, (ix + 1) & 255) + iy) & 255;
    int BA = (getOctavePerm(octaveIdx, B) + iz) & 255;
    int BB = (getOctavePerm(octaveIdx, (B + 1) & 255) + iz) & 255;

    float g000 = grad(getOctavePerm(octaveIdx, AA), fx, fy, fz);
    float g100 = grad(getOctavePerm(octaveIdx, BA), fx - 1.0, fy, fz);
    float g010 = grad(getOctavePerm(octaveIdx, AB), fx, fy - 1.0, fz);
    float g110 = grad(getOctavePerm(octaveIdx, BB), fx - 1.0, fy - 1.0, fz);
    float g001 = grad(getOctavePerm(octaveIdx, (AA + 1) & 255), fx, fy, fz - 1.0);
    float g101 = grad(getOctavePerm(octaveIdx, (BA + 1) & 255), fx - 1.0, fy, fz - 1.0);
    float g011 = grad(getOctavePerm(octaveIdx, (AB + 1) & 255), fx, fy - 1.0, fz - 1.0);
    float g111 = grad(getOctavePerm(octaveIdx, (BB + 1) & 255), fx - 1.0, fy - 1.0, fz - 1.0);

    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);

    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);

    return noiseLerp(y0, y1, w);
}

// =============================================================================
// PerlinNoise 多八度采样 (匹配 Java PerlinNoiseData::getValue)
// =============================================================================

float samplePerlinNoise(PerlinNoiseDef def, float x, float y, float z) {
    float result = 0.0;
    float inputFactor = def.lowestFreqInputFactor;
    float valueFactor = def.lowestFreqValueFactor;

    // 对每个八度采样 - 匹配 Java 算法
    for (uint i = 0u; i < def.octaveCount; i++) {
        uint octaveIdx = def.octaveOffset + i;

        // 获取八度数据: vec4(xo, yo, zo, amplitude)
        vec4 octaveData = getOctaveData(octaveIdx);
        float amplitude = octaveData.w;

        // 只有当振幅非零时才采样
        if (amplitude != 0.0) {
            // 采样八度 - 使用 perlinWrap 防止大坐标精度问题
            // 匹配 Java: improvedNoise.noise(wrap(x * e), wrap(y * e), wrap(z * e))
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

// =============================================================================
// NormalNoise 采样 (完整实现)
// =============================================================================

const float NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

float sampleNormalNoise(uint noiseIdx, float x, float y, float z) {
    NormalNoiseDef def = getNormalNoiseDef(noiseIdx);

    // First PerlinNoise
    float firstVal = samplePerlinNoise(def.first, x, y, z);

    // Second PerlinNoise (使用 INPUT_FACTOR 缩放坐标)
    float secondVal = samplePerlinNoise(def.second,
            x * NORMAL_NOISE_INPUT_FACTOR,
            y * NORMAL_NOISE_INPUT_FACTOR,
            z * NORMAL_NOISE_INPUT_FACTOR);

    return (firstVal + secondVal) * def.valueFactor;
}
