// =============================================================================
// BlendedNoise 八度采样 - 使用 uBlendedNoise.octaves[]
// 匹配 CPU ImprovedNoiseOctave::sampleWithYScale()
// =============================================================================

// 带 yScale/yMax 的版本 - 匹配 Minecraft 的 ImprovedNoise.noise(x, y, z, yScale, yMax)
float blendedNoiseOctave(uint octaveIdx, float x, float y, float z, float yScale, float yMax) {
    // 应用八度偏移
    float d0 = x + uBlendedNoise.octaves[octaveIdx].xo;
    float d1 = y + uBlendedNoise.octaves[octaveIdx].yo;
    float d2 = z + uBlendedNoise.octaves[octaveIdx].zo;

    // 获取网格整数坐标
    int gridX = int(floor(d0));
    int gridY = int(floor(d1));
    int gridZ = int(floor(d2));

    // 获取分数增量
    float deltaX = d0 - floor(d0);
    float deltaY = d1 - floor(d1);
    float deltaZ = d2 - floor(d2);

    // 计算 d6 (yScale 调整) - 这是 "weird" 部分
    float d6 = 0.0;
    if (yScale != 0.0) {
        float d7 = (yMax >= 0.0 && yMax < deltaY) ? yMax : deltaY;
        d6 = floor(d7 / yScale + 1.0e-7) * yScale;
    }

    // weirdDeltaY 用于 gradient 计算，但 deltaY 用于 smoothstep
    float weirdDeltaY = deltaY - d6;

    // smoothstep 使用原始 deltaY，不是 weirdDeltaY
    float u = fade(deltaX);
    float v = fade(deltaY); // 原始 deltaY 用于插值
    float w = fade(deltaZ);

    // Hash 坐标
    int ix = gridX & 255;
    int iy = gridY & 255;
    int iz = gridZ & 255;

    // 从 BlendedNoise octaves 获取 permutation 表
    int A = (uBlendedNoise.octaves[octaveIdx].perm[ix] + iy) & 255;
    int AA = (uBlendedNoise.octaves[octaveIdx].perm[A] + iz) & 255;
    int AB = (uBlendedNoise.octaves[octaveIdx].perm[(A + 1) & 255] + iz) & 255;
    int B = (uBlendedNoise.octaves[octaveIdx].perm[(ix + 1) & 255] + iy) & 255;
    int BA = (uBlendedNoise.octaves[octaveIdx].perm[B] + iz) & 255;
    int BB = (uBlendedNoise.octaves[octaveIdx].perm[(B + 1) & 255] + iz) & 255;

    // Gradient 点积使用 weirdDeltaY
    float g000 = grad(uBlendedNoise.octaves[octaveIdx].perm[AA], deltaX, weirdDeltaY, deltaZ);
    float g100 = grad(uBlendedNoise.octaves[octaveIdx].perm[BA], deltaX - 1.0, weirdDeltaY, deltaZ);
    float g010 = grad(uBlendedNoise.octaves[octaveIdx].perm[AB], deltaX, weirdDeltaY - 1.0, deltaZ);
    float g110 = grad(uBlendedNoise.octaves[octaveIdx].perm[BB], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ);
    float g001 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AA + 1) & 255], deltaX, weirdDeltaY, deltaZ - 1.0);
    float g101 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BA + 1) & 255], deltaX - 1.0, weirdDeltaY, deltaZ - 1.0);
    float g011 = grad(uBlendedNoise.octaves[octaveIdx].perm[(AB + 1) & 255], deltaX, weirdDeltaY - 1.0, deltaZ - 1.0);
    float g111 = grad(uBlendedNoise.octaves[octaveIdx].perm[(BB + 1) & 255], deltaX - 1.0, weirdDeltaY - 1.0, deltaZ - 1.0);

    float x00 = noiseLerp(g000, g100, u);
    float x10 = noiseLerp(g010, g110, u);
    float x01 = noiseLerp(g001, g101, u);
    float x11 = noiseLerp(g011, g111, u);

    // 使用 smoothstep 值进行三线性插值（使用原始 deltaY）
    float y0 = noiseLerp(x00, x10, v);
    float y1 = noiseLerp(x01, x11, v);

    return noiseLerp(y0, y1, w);
}
