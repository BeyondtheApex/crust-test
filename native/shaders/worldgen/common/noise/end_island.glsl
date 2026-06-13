// =============================================================================
// EndIsland Simplex Noise 2D
// =============================================================================

// Simplex Noise 常量
const float SQRT_3 = 1.7320508075688772;
const float F2 = 0.5 * (SQRT_3 - 1.0); // 0.3660254037844386
const float G2 = (3.0 - SQRT_3) / 6.0; // 0.21132486540518713

// 2D 梯度向量 (只需要 x,y 分量)
const vec2 GRAD2[12] = vec2[12](
        vec2(1.0, 1.0), vec2(-1.0, 1.0), vec2(1.0, -1.0), vec2(-1.0, -1.0),
        vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(1.0, 0.0), vec2(-1.0, 0.0),
        vec2(0.0, 1.0), vec2(0.0, -1.0), vec2(0.0, 1.0), vec2(0.0, -1.0)
    );

// 2D 梯度点积
float dot2(int gradIdx, float x, float y) {
    return GRAD2[gradIdx].x * x + GRAD2[gradIdx].y * y;
}

// Simplex Noise 角贡献
float cornerNoise2D(int gradIdx, float x, float y) {
    float t = 0.5 - x * x - y * y;
    if (t < 0.0) return 0.0;
    t = t * t;
    return t * t * dot2(gradIdx, x, y);
}

// 2D Simplex Noise - 使用 EndIsland 实例
float simplexNoise2D(uint islandIdx, float x, float y) {
    // 倾斜到单纯形网格
    float s = (x + y) * float(F2);
    int i = int(floor(x + s));
    int j = int(floor(y + s));

    // 反倾斜回笛卡尔坐标
    float t = float(i + j) * float(G2);
    float X0 = float(i) - t;
    float Y0 = float(j) - t;
    float x0 = x - X0;
    float y0 = y - Y0;

    // 确定三角形顺序
    int i1, j1;
    if (x0 > y0) {
        i1 = 1;
        j1 = 0;
    }
    else {
        i1 = 0;
        j1 = 1;
    }

    float x1 = x0 - float(i1) + float(G2);
    float y1 = y0 - float(j1) + float(G2);
    float x2 = x0 - 1.0 + 2.0 * float(G2);
    float y2 = y0 - 1.0 + 2.0 * float(G2);

    // 哈希索引
    int ii = i & 255;
    int jj = j & 255;
    int gi0 = uEndIsland.islands[islandIdx].perm[(ii + uEndIsland.islands[islandIdx].perm[jj]) & 255] % 12;
    int gi1 = uEndIsland.islands[islandIdx].perm[(ii + i1 + uEndIsland.islands[islandIdx].perm[(jj + j1) & 255]) & 255] % 12;
    int gi2 = uEndIsland.islands[islandIdx].perm[(ii + 1 + uEndIsland.islands[islandIdx].perm[(jj + 1) & 255]) & 255] % 12;

    // 累加各角贡献
    float n0 = cornerNoise2D(gi0, x0, y0);
    float n1 = cornerNoise2D(gi1, x1, y1);
    float n2 = cornerNoise2D(gi2, x2, y2);

    // 缩放到 [-1, 1]
    return 70.0 * (n0 + n1 + n2);
}

// 获取末地岛屿高度值
float getEndIslandHeight(uint islandIdx, int gridX, int gridZ) {
    int i = gridX / 2;
    int j = gridZ / 2;
    int k = gridX - i * 2; // gridX % 2
    int l = gridZ - j * 2; // gridZ % 2

    // 基础值: 距离中心的衰减
    float f = 100.0 - sqrt(float(gridX * gridX + gridZ * gridZ)) * 8.0;
    f = clamp(f, -100.0, 80.0);

    // 检查周围 25x25 网格寻找岛屿
    for (int i1 = -12; i1 <= 12; i1++) {
        for (int j1 = -12; j1 <= 12; j1++) {
            int k1 = i + i1;
            int l1 = j + j1;

            // 跳过太接近中心的位置
            if (k1 * k1 + l1 * l1 > 4096 &&
                    simplexNoise2D(islandIdx, float(k1), float(l1)) < -0.9) {
                // 根据坐标计算岛屿大小
                float f1 = mod(abs(float(k1)) * 3439.0 + abs(float(l1)) * 147.0, 13.0) + 9.0;

                float f2 = float(k - i1 * 2);
                float f3 = float(l - j1 * 2);
                float f4 = 100.0 - sqrt(f2 * f2 + f3 * f3) * f1;
                f4 = clamp(f4, -100.0, 80.0);
                f = max(f, f4);
            }
        }
    }

    return f;
}

// 完整的 EndIsland 计算
float computeEndIsland(uint islandIdx, int blockX, int blockZ) {
    return (getEndIslandHeight(islandIdx, blockX / 8, blockZ / 8) - 8.0) / 128.0;
}
