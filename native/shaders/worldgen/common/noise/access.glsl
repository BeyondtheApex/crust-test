// =============================================================================
// 噪声数据访问函数 (从 uNoiseData SSBO 读取)
// =============================================================================

PerlinNoiseDef getPerlinNoiseDef(uint idx) {
    PerlinNoiseDef def;
    def.octaveOffset = uNoiseData.rawData[idx + 0u];
    def.octaveCount = uNoiseData.rawData[idx + 1u];
    def.firstOctave = int(uNoiseData.rawData[idx + 2u]);
    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[idx + 3u]);
    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 4u]);
    return def;
}

NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {
    // header 大小是 32 bytes = 8 uints
    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;
    uint idx = baseOffset + noiseIdx * 20u; // NormalNoiseDef = 80 bytes = 20 uints
    NormalNoiseDef def;
    def.first = getPerlinNoiseDef(idx);
    def.second = getPerlinNoiseDef(idx + 8u);
    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);
    return def;
}

// 获取八度 permutation 表 (SoA: perm 在 meta 之后，每八度 256 int32)
int getOctavePerm(uint octaveIdx, int permIdx) {
    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveIdx * 256u; // 256 uints per octave
    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

// 获取八度原点偏移和振幅 (SoA: meta 在 def 之后，每八度 4 floats)
vec4 getOctaveData(uint octaveIdx) {
    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;
    uint metaBase = baseOffset + octaveIdx * 4u; // 4 uints per meta
    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);
    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);
    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);
    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);
    return vec4(xo, yo, zo, amplitude);
}
