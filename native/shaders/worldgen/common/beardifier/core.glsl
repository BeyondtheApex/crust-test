// =============================================================================
// Beardifier: 结构地形平滑算法
// 严格对照 Minecraft Beardifier.java 实现
// 数据结构与 C++ SectionBatchQueue.h 的 BeardifierRigid/BeardifierJunction 一致
// =============================================================================

// 地形调整类型常量 (与 TerrainAdjustment enum 一致)
const uint TERRAIN_NONE = 0u;
const uint TERRAIN_BURY = 1u;
const uint TERRAIN_BEARD_THIN = 2u;
const uint TERRAIN_BEARD_BOX = 3u;
const uint TERRAIN_ENCAPSULATE = 4u;

// 从 SSBO 获取结构件 (32 bytes = 8 uint32, 与 C++ BeardifierRigid 一致)
BeardifierPiece getBeardifierPiece(uint idx) {
    uint base = idx * 8u;
    BeardifierPiece p;
    p.minX = int(uBeardifier.rawData[base + 0u]);
    p.minY = int(uBeardifier.rawData[base + 1u]);
    p.minZ = int(uBeardifier.rawData[base + 2u]);
    p.maxX = int(uBeardifier.rawData[base + 3u]);
    p.maxY = int(uBeardifier.rawData[base + 4u]);
    p.maxZ = int(uBeardifier.rawData[base + 5u]);
    p.groundLevelDelta = int(uBeardifier.rawData[base + 6u]);
    p.terrainAdjustment = uBeardifier.rawData[base + 7u];
    return p;
}

// 从 SSBO 获取 Jigsaw 连接点 (12 bytes = 3 uint32, 与 C++ BeardifierJunction 一致)
BeardifierJunction getBeardifierJunction(uint idx) {
    uint base = uBeardifier.pieceCount * 8u + idx * 3u;
    BeardifierJunction j;
    j.sourceX = int(uBeardifier.rawData[base + 0u]);
    j.sourceGroundY = int(uBeardifier.rawData[base + 1u]);
    j.sourceZ = int(uBeardifier.rawData[base + 2u]);
    return j;
}

// BEARD_KERNEL: exp(-(x² + (y+0.5)² + z²) / 16.0)
// 运行时计算，避免存储 13824 个常量
float beardKernel(int x, int y, int z) {
    float fy = float(y) + 0.5;
    float distSq = float(x * x) + fy * fy + float(z * z);
    return exp(-distSq / 16.0);
}

// getBeardContribution: 梯度 × 核 (对照 Beardifier.java)
// x, y, z: 相对坐标; height: blockY - groundY (l1)
float getBeardContribution(int x, int y, int z, int height) {
    int ki = x + 12;
    int kj = y + 12;
    int kk = z + 12;
    if (ki < 0 || ki >= 24 || kj < 0 || kj >= 24 || kk < 0 || kk >= 24) {
        return 0.0;
    }
    float d0 = float(height) + 0.5;
    float d1 = float(x * x) + d0 * d0 + float(z * z);
    float d2 = -d0 * inversesqrt(d1 * 0.5) * 0.5;
    return d2 * beardKernel(x, y, z);
}

// getBuryContribution: 距离衰减 (对照 Beardifier.java)
float getBuryContribution(float x, float y, float z) {
    float dist = sqrt(x * x + y * y + z * z);
    return clamp(1.0 - dist / 6.0, 0.0, 1.0);
}

// 计算结构件贡献 (严格对照 Beardifier.java compute() 方法)
float computePieceContribution(BeardifierPiece p, int blockX, int blockY, int blockZ) {
    uint adj = p.terrainAdjustment;
    if (adj == TERRAIN_NONE) return 0.0;

    int l = p.groundLevelDelta;
    // i1 = max(0, max(minX - blockX, blockX - maxX))  — X 距离到 BBox
    int i1 = max(0, max(p.minX - blockX, blockX - p.maxX));
    // j1 = max(0, max(minZ - blockZ, blockZ - maxZ))  — Z 距离到 BBox
    int j1 = max(0, max(p.minZ - blockZ, blockZ - p.maxZ));
    // k1 = minY + groundLevelDelta (ground level)
    int k1 = p.minY + l;
    // l1 = blockY - k1 (高度差, 用于 BEARD 贡献)
    int l1 = blockY - k1;

    // i2: 依地形调整类型计算垂直距离
    int i2;
    if (adj == TERRAIN_BURY || adj == TERRAIN_BEARD_THIN) {
        i2 = l1;
    } else if (adj == TERRAIN_BEARD_BOX) {
        i2 = max(0, max(k1 - blockY, blockY - p.maxY));
    } else if (adj == TERRAIN_ENCAPSULATE) {
        i2 = max(0, max(p.minY - blockY, blockY - p.maxY));
    } else {
        i2 = 0;
    }

    // 累加贡献
    if (adj == TERRAIN_BURY) {
        return getBuryContribution(float(i1), float(i2) / 2.0, float(j1));
    } else if (adj == TERRAIN_BEARD_THIN || adj == TERRAIN_BEARD_BOX) {
        return getBeardContribution(i1, i2, j1, l1) * 0.8;
    } else if (adj == TERRAIN_ENCAPSULATE) {
        return getBuryContribution(float(i1) / 2.0, float(i2) / 2.0, float(j1) / 2.0) * 0.8;
    }
    return 0.0;
}

// 计算 Jigsaw 连接点贡献 (对照 Beardifier.java)
float computeJunctionContribution(BeardifierJunction junc, int blockX, int blockY, int blockZ) {
    int j2 = blockX - junc.sourceX;
    int k2 = blockY - junc.sourceGroundY;
    int l2 = blockZ - junc.sourceZ;
    return getBeardContribution(j2, k2, l2, k2) * 0.4;
}

// 主计算函数
float computeBeardifier(float fx, float fy, float fz) {
    if (uBeardifier.pieceCount == 0u && uBeardifier.junctionCount == 0u) {
        return 0.0;
    }

    int blockX = int(floor(fx));
    int blockY = int(floor(fy));
    int blockZ = int(floor(fz));

    float total = 0.0;
    for (uint i = 0u; i < uBeardifier.pieceCount; i++) {
        total += computePieceContribution(getBeardifierPiece(i), blockX, blockY, blockZ);
    }
    for (uint i = 0u; i < uBeardifier.junctionCount; i++) {
        total += computeJunctionContribution(getBeardifierJunction(i), blockX, blockY, blockZ);
    }
    return total;
}
