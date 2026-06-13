// ============================================================================
// Aquifer 系统 GLSL 核心库
// ============================================================================
// 使用方式:
//   在 include 前通过 #define 设置 (都有默认值):
//     AQUIFER_SEA_LEVEL (默认 63)
//     AQUIFER_LAVA_LEVEL (默认 -54)
// ============================================================================
// 依赖:
//   - worldgen/common/math/floor_div.glsl (floorDivInt, floorModInt)
//   - worldgen/common/cache2d/* (如果使用缓存版本)
// ============================================================================

// 别名: aquifer 内部使用 floorDiv/floorMod (与 Java 一致)
#define floorDiv floorDivInt
#define floorMod floorModInt

// ============================================================================
// Aquifer 常量定义 (Minecraft 原版固定值)
// ============================================================================

#ifndef AQUIFER_SEA_LEVEL
#define AQUIFER_SEA_LEVEL 63
#endif

#ifndef AQUIFER_LAVA_LEVEL
#define AQUIFER_LAVA_LEVEL -54
#endif

// 网格参数 - 来自 Aquifer.java private static final
const int AQUIFER_X_SPACING = 16;
const int AQUIFER_Y_SPACING = 12;
const int AQUIFER_Z_SPACING = 16;
const int AQUIFER_X_RANGE = 10;
const int AQUIFER_Y_RANGE = 9;
const int AQUIFER_Z_RANGE = 10;

// 流体参数
const int SEA_LEVEL = AQUIFER_SEA_LEVEL;
const int LAVA_LEVEL = AQUIFER_LAVA_LEVEL;
// WAY_BELOW_MIN_Y = MIN_Y << 4, where MIN_Y = -2032 (from DimensionType.java)
// = -2032 * 16 = -32512
const int WAY_BELOW_MIN_Y = -32512;

// 流体类型常量
const uint FLUID_WATER = 0u;
const uint FLUID_LAVA = 1u;
const uint FLUID_AIR = 2u;
const uint FLUID_NONE = 3u; // 表示保持原密度（不是流体）

// 表面采样偏移 (13 个采样点，相对于当前 chunk 的 chunk 偏移)
// SURFACE_SAMPLING_OFFSETS_IN_CHUNKS from Aquifer.java
const ivec2 SURFACE_SAMPLING_OFFSETS[13] = ivec2[13](
        ivec2(0, 0), // [0] 当前位置
        ivec2(-2, -1), // [1]
        ivec2(-1, -1), // [2]
        ivec2(0, -1), // [3]
        ivec2(1, -1), // [4]
        ivec2(-3, 0), // [5]
        ivec2(-2, 0), // [6]
        ivec2(-1, 0), // [7]
        ivec2(1, 0), // [8]
        ivec2(-2, 1), // [9]
        ivec2(-1, 1), // [10]
        ivec2(0, 1), // [11]
        ivec2(1, 1) // [12]
    );

// ============================================================================
// Xoroshiro128++ 随机数生成器 (精确匹配 Java)
// ============================================================================
// 使用 uvec2 模拟 64 位: .x = 低 32 位, .y = 高 32 位

// 64 位加法 (uvec2 模拟)
uvec2 aquifer_add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = uint(lo < a.x); // 检测进位
    uint hi = a.y + b.y + carry;
    return uvec2(lo, hi);
}

// 64 位异或
uvec2 aquifer_xor64(uvec2 a, uvec2 b) {
    return uvec2(a.x ^ b.x, a.y ^ b.y);
}

// 64 位左移
uvec2 aquifer_shl64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(0u, v.x << (k - 32u));
    return uvec2(v.x << k, (v.y << k) | (v.x >> (32u - k)));
}

// 64 位逻辑右移 (无符号)
uvec2 aquifer_shr64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(v.y >> (k - 32u), 0u);
    return uvec2((v.x >> k) | (v.y << (32u - k)), v.y >> k);
}

// 64 位算术右移 (有符号) - 负数时高位补 1
uvec2 aquifer_sar64(uvec2 a, uint shift) {
    if (shift == 0u) return a;

    // 检查符号位 (最高位)
    bool negative = (a.y & 0x80000000u) != 0u;

    if (shift >= 64u) {
        return negative ? uvec2(0xFFFFFFFFu, 0xFFFFFFFFu) : uvec2(0u, 0u);
    }

    if (shift >= 32u) {
        uint lo = a.y >> (shift - 32u);
        uint hi = negative ? 0xFFFFFFFFu : 0u;
        if (negative && shift > 32u) {
            lo |= (0xFFFFFFFFu << (64u - shift));
        }
        return uvec2(lo, hi);
    }

    // shift < 32
    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    if (negative) {
        hi |= (0xFFFFFFFFu << (32u - shift));
    }
    return uvec2(lo, hi);
}

// 64 位左旋转
uvec2 aquifer_rotl64(uvec2 v, uint k) {
    uvec2 left = aquifer_shl64(v, k);
    uvec2 right = aquifer_shr64(v, 64u - k);
    return uvec2(left.x | right.x, left.y | right.y);
}

// 64 位乘以 32 位常数
uvec2 aquifer_mul64_const(uvec2 a, uint b) {
    uint a_lo = a.x;
    uint a_hi = a.y;

    uint lo_lo = a_lo & 0xFFFFu;
    uint lo_hi = a_lo >> 16;
    uint b_lo = b & 0xFFFFu;
    uint b_hi = b >> 16;

    uint p0 = lo_lo * b_lo;
    uint p1 = lo_lo * b_hi;
    uint p2 = lo_hi * b_lo;
    uint p3 = lo_hi * b_hi;

    uint mid = (p0 >> 16) + (p1 & 0xFFFFu) + (p2 & 0xFFFFu);
    uint result_lo = (p0 & 0xFFFFu) | (mid << 16);
    uint carry = mid >> 16;
    uint result_hi = p3 + (p1 >> 16) + (p2 >> 16) + carry;

    result_hi += a_hi * b;

    return uvec2(result_lo, result_hi);
}

// 有符号扩展到 64 位
uvec2 aquifer_signExtend64(int x) {
    return uvec2(uint(x), (x < 0) ? 0xFFFFFFFFu : 0u);
}

// Mth.getSeed(x, y, z) - 精确匹配 Java 实现
uvec2 aquifer_mthGetSeed(int x, int y, int z) {
    int temp_x = x * 3129871;
    uvec2 term_x = aquifer_signExtend64(temp_x);

    uvec2 term_z = aquifer_mul64_const(aquifer_signExtend64(z), 116129781u);

    uvec2 term_y = aquifer_signExtend64(y);

    uvec2 i = aquifer_xor64(aquifer_xor64(term_x, term_z), term_y);

    uint i_lo = i.x;
    uint i_hi = i.y;
    uvec2 lo_sq = aquifer_mul64_const(uvec2(i_lo, 0u), i_lo);
    uint cross = i_hi * i_lo;
    lo_sq.y += cross * 2u;

    uvec2 i_squared = lo_sq;
    uvec2 part1 = aquifer_mul64_const(i_squared, 42317861u);
    uvec2 part2 = aquifer_mul64_const(i, 11u);

    uvec2 result = aquifer_add64(part1, part2);

    result = aquifer_sar64(result, 16u);

    return result;
}

// Xoroshiro128++ nextLong (返回 uvec2)
uvec2 xoroshiroNextLong(inout uvec4 state) {
    uvec2 lo = state.xy;
    uvec2 hi = state.zw;

    uvec2 sum = aquifer_add64(lo, hi);
    uvec2 result = aquifer_add64(aquifer_rotl64(sum, 17u), lo);

    hi = aquifer_xor64(hi, lo);

    state.xy = aquifer_xor64(aquifer_xor64(aquifer_rotl64(lo, 49u), hi), aquifer_shl64(hi, 21u));

    state.zw = aquifer_rotl64(hi, 28u);

    return result;
}

// 初始化 Xoroshiro128++ 状态
uvec4 xoroshiroInit(int gridX, int gridY, int gridZ, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec2 posHash = aquifer_mthGetSeed(gridX, gridY, gridZ);

    uvec2 lo = aquifer_xor64(posHash, factorySeedLo);
    uvec2 hi = factorySeedHi;

    if ((lo.x | lo.y | hi.x | hi.y) == 0u) {
        lo = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        hi = uvec2(0xF3BCC909u, 0x6A09E667u);
    }

    return uvec4(lo, hi);
}

// nextInt(bound) - 精确匹配 Java RandomSource.nextInt
int xoroshiroNextInt(inout uvec4 state, int bound) {
    if (bound <= 0) return 0;

    uvec2 longVal = xoroshiroNextLong(state);
    uint i = longVal.x;

    uvec2 j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));

    uint k = j.x;

    if (k < uint(bound)) {
        uint negBound = uint(-bound);
        uint threshold = negBound % uint(bound);

        while (k < threshold) {
            longVal = xoroshiroNextLong(state);
            i = longVal.x;
            j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
            k = j.x;
        }
    }

    return int(j.y);
}

// ============================================================================
// Aquifer 中心点生成
// ============================================================================

ivec3 getAquiferCenter(int gridX, int gridY, int gridZ,
    uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec4 rng = xoroshiroInit(gridX, gridY, gridZ, factorySeedLo, factorySeedHi);

    int offsetX = xoroshiroNextInt(rng, AQUIFER_X_RANGE);
    int offsetY = xoroshiroNextInt(rng, AQUIFER_Y_RANGE);
    int offsetZ = xoroshiroNextInt(rng, AQUIFER_Z_RANGE);

    return ivec3(
        gridX * AQUIFER_X_SPACING + offsetX,
        gridY * AQUIFER_Y_SPACING + offsetY,
        gridZ * AQUIFER_Z_SPACING + offsetZ
    );
}

// ============================================================================
// preliminarySurfaceLevel 计算 (与原版 NoiseChunk.java:200-210 一致)
// ============================================================================

const float SURFACE_DENSITY_THRESHOLD = 0.390625;

int computePreliminarySurfaceLevelFallback(int worldX, int worldZ) {
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;

    int minY = NOISE_MIN_Y;
    int maxY = minY + NOISE_HEIGHT;

    for (int y = maxY; y >= minY; y -= NOISE_CELL_HEIGHT) {
        float density = computeInitialDensity(float(qx), float(y), float(qz));

        if (density > SURFACE_DENSITY_THRESHOLD) {
            return y;
        }
    }

    return 2147483647;
}

int computePreliminarySurfaceLevelFallback(float worldX, float worldZ) {
    return computePreliminarySurfaceLevelFallback(int(floor(worldX)), int(floor(worldZ)));
}

int computePreliminarySurfaceLevel(int worldX, int worldZ) {
    return computePreliminarySurfaceLevelFallback(worldX, worldZ);
}

int computePreliminarySurfaceLevel(float worldX, float worldZ) {
    return computePreliminarySurfaceLevelFallback(worldX, worldZ);
}

// ============================================================================
// 缓存版本 preliminarySurfaceLevel (使用 RegionSlotParams)
// ============================================================================

int computePreliminarySurfaceLevelCached(int worldX, int worldZ, RegionSlotParams regionParams) {
    int chunkX = floorDiv(worldX, 16);
    int chunkZ = floorDiv(worldZ, 16);

    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;

    uint quartX = uint((qx >> 2) & 3);
    uint quartZ = uint((qz >> 2) & 3);

    return readRegionSurfaceHeightWithParams(chunkX, chunkZ, quartX, quartZ, regionParams);
}

int computePreliminarySurfaceLevelCached(float worldX, float worldZ, RegionSlotParams regionParams) {
    return computePreliminarySurfaceLevelCached(int(floor(worldX)), int(floor(worldZ)), regionParams);
}

int getNeighborPreliminarySurfaceLevel(int baseX, int baseZ, int chunkOffsetX, int chunkOffsetZ,
    RegionSlotParams regionParams) {
    int sampleX = baseX + chunkOffsetX * 16;
    int sampleZ = baseZ + chunkOffsetZ * 16;
    return computePreliminarySurfaceLevelCached(sampleX, sampleZ, regionParams);
}

// ============================================================================
// FluidStatus 结构
// ============================================================================

struct FluidStatus {
    int fluidLevel; // 水位高度
    uint fluidType; // 流体类型 (FLUID_WATER, FLUID_LAVA, FLUID_AIR)
};

uint fluidStatusAt(FluidStatus status, int y) {
    if (y < status.fluidLevel) {
        return status.fluidType;
    }
    return FLUID_AIR;
}

FluidStatus getGlobalFluidStatus(int x, int y, int z) {
    FluidStatus status;
    if (y < LAVA_LEVEL) {
        status.fluidLevel = LAVA_LEVEL;
        status.fluidType = FLUID_LAVA;
    } else {
        status.fluidLevel = SEA_LEVEL;
        status.fluidType = FLUID_WATER;
    }
    return status;
}

// ============================================================================
// 网格坐标转换 (使用 floorDiv，与原版一致)
// ============================================================================

int aquiferGridX(int x) {
    return floorDiv(x, AQUIFER_X_SPACING);
}

int aquiferGridY(int y) {
    return floorDiv(y, AQUIFER_Y_SPACING);
}

int aquiferGridZ(int z) {
    return floorDiv(z, AQUIFER_Z_SPACING);
}

// ============================================================================
// 距离相似度计算
// ============================================================================

float aquiferSimilarity(int dist1, int dist2) {
    return 1.0 - float(dist2 - dist1) / 25.0;
}

// ============================================================================
// 压力计算 (calculatePressure)
// ============================================================================

float calculateAquiferPressure(
    int blockY,
    FluidStatus fluid1,
    FluidStatus fluid2,
    float barrierNoise
) {
    uint type1 = fluidStatusAt(fluid1, blockY);
    uint type2 = fluidStatusAt(fluid2, blockY);

    if ((type1 == FLUID_LAVA && type2 == FLUID_WATER) ||
            (type1 == FLUID_WATER && type2 == FLUID_LAVA)) {
        return 2.0;
    }

    int levelDiff = abs(fluid1.fluidLevel - fluid2.fluidLevel);
    if (levelDiff == 0) {
        return 0.0;
    }

    float midLevel = 0.5 * float(fluid1.fluidLevel + fluid2.fluidLevel);
    float distToMid = float(blockY) + 0.5 - midLevel;
    float halfDiff = float(levelDiff) / 2.0;

    float d9 = halfDiff - abs(distToMid);
    float pressure;

    if (distToMid > 0.0) {
        float d11 = 0.0 + d9;
        if (d11 > 0.0) {
            pressure = d11 / 1.5;
        } else {
            pressure = d11 / 2.5;
        }
    } else {
        float d15 = 3.0 + d9;
        if (d15 > 0.0) {
            pressure = d15 / 3.0;
        } else {
            pressure = d15 / 10.0;
        }
    }

    float finalBarrier;
    if (pressure >= -2.0 && pressure <= 2.0) {
        finalBarrier = barrierNoise;
    } else {
        finalBarrier = 0.0;
    }

    return 2.0 * (finalBarrier + pressure);
}

// ============================================================================
// 水体状态计算辅助函数
// ============================================================================

bool isDeepDarkRegion(float erosion, float depth) {
    return erosion < -0.225 && depth > 0.9;
}

int computeRandomizedFluidSurfaceLevel(int x, int y, int z, int maxSurfaceLevel, float spreadNoise) {
    int gridY = floorDiv(y, 40);
    int baseLevel = gridY * 40 + 20;
    float d0 = spreadNoise * 10.0;
    int spreadOffset = int(floor(d0 / 3.0)) * 3;
    int finalLevel = baseLevel + spreadOffset;
    return min(maxSurfaceLevel, finalLevel);
}

int computeSurfaceLevel(
    int x, int y, int z,
    FluidStatus globalStatus,
    int minSurfaceLevel,
    bool fluidPresent,
    float floodednessNoise,
    float spreadNoise,
    float erosion,
    float depth
) {
    float d0, d1;
    if (isDeepDarkRegion(erosion, depth)) {
        d0 = -1.0;
        d1 = -1.0;
    } else {
        int surfaceDistance = minSurfaceLevel + 8 - y;
        float d2 = fluidPresent ? (1.0 - clamp(float(surfaceDistance) / 64.0, 0.0, 1.0)) : 0.0;
        float d3 = clamp(floodednessNoise, -1.0, 1.0);
        float d4 = mix(-0.3, 0.8, 1.0 - d2);
        float d5 = mix(-0.8, 0.4, 1.0 - d2);
        d0 = d3 - d5;
        d1 = d3 - d4;
    }

    if (d1 > 0.0) {
        return globalStatus.fluidLevel;
    } else if (d0 > 0.0) {
        return computeRandomizedFluidSurfaceLevel(x, y, z, minSurfaceLevel, spreadNoise);
    } else {
        return WAY_BELOW_MIN_Y;
    }
}

uint computeFluidType(
    int x, int y, int z,
    FluidStatus globalStatus,
    int fluidLevel,
    float lavaNoise
) {
    uint fluidType = globalStatus.fluidType;
    if (fluidLevel <= -10 && fluidLevel != WAY_BELOW_MIN_Y && fluidType != FLUID_LAVA) {
        if (abs(lavaNoise) > 0.3) {
            fluidType = FLUID_LAVA;
        }
    }
    return fluidType;
}

// ============================================================================
// 使用 Region Cache 的 computeFluid 版本
// ============================================================================

FluidStatus computeAquiferFluidCached(
    int x, int y, int z,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth,
    RegionSlotParams regionParams
) {
    FluidStatus globalStatus = getGlobalFluidStatus(x, y, z);

    int minSurfaceLevel = 2147483647;
    int j = y + 12;
    int k = y - 12;
    bool fluidPresent = false;

    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];

        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;

        int surfaceY = computePreliminarySurfaceLevelCached(sampleX, sampleZ, regionParams);
        int surfaceYPlus8 = surfaceY + 8;

        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);

        if (isCurrentPoint && k > surfaceYPlus8) {
            return globalStatus;
        }

        bool aboveSurface = (j > surfaceYPlus8);

        if (aboveSurface || isCurrentPoint) {
            FluidStatus surfaceFluid = getGlobalFluidStatus(sampleX, surfaceYPlus8, sampleZ);

            if (fluidStatusAt(surfaceFluid, surfaceYPlus8) != FLUID_AIR) {
                if (isCurrentPoint) {
                    fluidPresent = true;
                }
                if (aboveSurface) {
                    return surfaceFluid;
                }
            }
        }

        minSurfaceLevel = min(minSurfaceLevel, surfaceY);
    }

    int computedLevel = computeSurfaceLevel(x, y, z, globalStatus, minSurfaceLevel, fluidPresent,
            floodednessNoise, spreadNoise, erosion, depth);
    uint computedType = computeFluidType(x, y, z, globalStatus, computedLevel, lavaNoise);

    FluidStatus result;
    result.fluidLevel = computedLevel;
    result.fluidType = computedType;
    return result;
}

// ============================================================================
// 水体状态计算 (computeFluid) - 非缓存版本
// ============================================================================

FluidStatus computeAquiferFluid(
    int x, int y, int z,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth
) {
    FluidStatus globalStatus = getGlobalFluidStatus(x, y, z);

    int minSurfaceLevel = 2147483647;
    int j = y + 12;
    int k = y - 12;
    bool fluidPresent = false;

    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];

        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;

        int surfaceY = computePreliminarySurfaceLevel(float(sampleX), float(sampleZ));
        int surfaceYPlus8 = surfaceY + 8;

        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);

        if (isCurrentPoint && k > surfaceYPlus8) {
            return globalStatus;
        }

        bool aboveSurface = (j > surfaceYPlus8);

        if (aboveSurface || isCurrentPoint) {
            FluidStatus surfaceFluid = getGlobalFluidStatus(sampleX, surfaceYPlus8, sampleZ);

            if (fluidStatusAt(surfaceFluid, surfaceYPlus8) != FLUID_AIR) {
                if (isCurrentPoint) {
                    fluidPresent = true;
                }
                if (aboveSurface) {
                    return surfaceFluid;
                }
            }
        }

        minSurfaceLevel = min(minSurfaceLevel, surfaceY);
    }

    int computedLevel = computeSurfaceLevel(x, y, z, globalStatus, minSurfaceLevel, fluidPresent,
            floodednessNoise, spreadNoise, erosion, depth);
    uint computedType = computeFluidType(x, y, z, globalStatus, computedLevel, lavaNoise);

    FluidStatus result;
    result.fluidLevel = computedLevel;
    result.fluidType = computedType;
    return result;
}

// ============================================================================
// Aquifer 主计算函数 (实时计算表面高度版本)
// ============================================================================

FluidStatus getOrComputeAquiferStatus(
    ivec3 center,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth
) {
    return computeAquiferFluid(
        center.x, center.y, center.z,
        floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth
    );
}

uint computeAquiferBlock(
    int blockX, int blockY, int blockZ,
    float density,
    float barrierNoise,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth,
    uvec2 factorySeedLo,
    uvec2 factorySeedHi,
    out float modifiedDensity
) {
    modifiedDensity = density;

    if (density > 0.0) {
        return FLUID_NONE;
    }

    FluidStatus globalStatus = getGlobalFluidStatus(blockX, blockY, blockZ);

    if (fluidStatusAt(globalStatus, blockY) == FLUID_LAVA) {
        return FLUID_LAVA;
    }

    int gridX = floorDiv(blockX - 5, AQUIFER_X_SPACING);
    int gridY = floorDiv(blockY + 1, AQUIFER_Y_SPACING);
    int gridZ = floorDiv(blockZ - 5, AQUIFER_Z_SPACING);

    int dist1 = 2147483647;
    int dist2 = 2147483647;
    int dist3 = 2147483647;
    ivec3 center1, center2, center3;

    for (int dx = 0; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++) {
            for (int dz = 0; dz <= 1; dz++) {
                int gx = gridX + dx;
                int gy = gridY + dy;
                int gz = gridZ + dz;

                ivec3 center = getAquiferCenter(gx, gy, gz, factorySeedLo, factorySeedHi);

                int deltaX = center.x - blockX;
                int deltaY = center.y - blockY;
                int deltaZ = center.z - blockZ;
                int distSq = deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ;

                if (dist1 >= distSq) {
                    center3 = center2;
                    center2 = center1;
                    center1 = center;
                    dist3 = dist2;
                    dist2 = dist1;
                    dist1 = distSq;
                } else if (dist2 >= distSq) {
                    center3 = center2;
                    center2 = center;
                    dist3 = dist2;
                    dist2 = distSq;
                } else if (dist3 >= distSq) {
                    center3 = center;
                    dist3 = distSq;
                }
            }
        }
    }

    FluidStatus status1 = getOrComputeAquiferStatus(
            center1, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth
        );

    float similarity12 = aquiferSimilarity(dist1, dist2);
    uint blockAtY = fluidStatusAt(status1, blockY);

    if (similarity12 <= 0.0) {
        return blockAtY;
    }

    if (blockAtY == FLUID_WATER) {
        FluidStatus belowStatus = getGlobalFluidStatus(blockX, blockY - 1, blockZ);
        if (fluidStatusAt(belowStatus, blockY - 1) == FLUID_LAVA) {
            return FLUID_WATER;
        }
    }

    FluidStatus status2 = getOrComputeAquiferStatus(
            center2, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth
        );

    float pressure12 = similarity12 * calculateAquiferPressure(
                blockY, status1, status2, barrierNoise
            );

    if (density + pressure12 > 0.0) {
        modifiedDensity = density + pressure12;
        return FLUID_NONE;
    }

    FluidStatus status3 = getOrComputeAquiferStatus(
            center3, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth
        );

    float similarity13 = aquiferSimilarity(dist1, dist3);
    if (similarity13 > 0.0) {
        float pressure13 = similarity12 * similarity13 * calculateAquiferPressure(
                    blockY, status1, status3, barrierNoise
                );
        if (density + pressure13 > 0.0) {
            modifiedDensity = density + pressure13;
            return FLUID_NONE;
        }
    }

    float similarity23 = aquiferSimilarity(dist2, dist3);
    if (similarity23 > 0.0) {
        float pressure23 = similarity12 * similarity23 * calculateAquiferPressure(
                    blockY, status2, status3, barrierNoise
                );
        if (density + pressure23 > 0.0) {
            modifiedDensity = density + pressure23;
            return FLUID_NONE;
        }
    }

    return blockAtY;
}

// ============================================================================
// Aquifer 主计算函数 (使用 Region Cache 版本)
// ============================================================================

FluidStatus getOrComputeAquiferStatusCached(
    ivec3 center,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth,
    RegionSlotParams regionParams
) {
    return computeAquiferFluidCached(
        center.x, center.y, center.z,
        floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth,
        regionParams
    );
}

uint computeAquiferBlockCached(
    int blockX, int blockY, int blockZ,
    float density,
    float barrierNoise,
    float floodednessNoise,
    float spreadNoise,
    float lavaNoise,
    float erosion,
    float depth,
    uvec2 factorySeedLo,
    uvec2 factorySeedHi,
    RegionSlotParams regionParams,
    out float modifiedDensity
) {
    modifiedDensity = density;

    if (density > 0.0) {
        return FLUID_NONE;
    }

    FluidStatus globalStatus = getGlobalFluidStatus(blockX, blockY, blockZ);

    // skipSamplingAboveY 优化
    int skipSamplingY = getOrComputeSkipSamplingAboveY(
            regionParams.currentChunkX, regionParams.currentChunkZ, regionParams
        );
    if (blockY > skipSamplingY) {
        return fluidStatusAt(globalStatus, blockY);
    }

    if (fluidStatusAt(globalStatus, blockY) == FLUID_LAVA) {
        return FLUID_LAVA;
    }

    int gridX = floorDiv(blockX - 5, AQUIFER_X_SPACING);
    int gridY = floorDiv(blockY + 1, AQUIFER_Y_SPACING);
    int gridZ = floorDiv(blockZ - 5, AQUIFER_Z_SPACING);

    int dist1 = 2147483647;
    int dist2 = 2147483647;
    int dist3 = 2147483647;
    ivec3 center1, center2, center3;

    for (int dx = 0; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++) {
            for (int dz = 0; dz <= 1; dz++) {
                int gx = gridX + dx;
                int gy = gridY + dy;
                int gz = gridZ + dz;

                ivec3 center = getAquiferCenter(gx, gy, gz, factorySeedLo, factorySeedHi);

                int deltaX = center.x - blockX;
                int deltaY = center.y - blockY;
                int deltaZ = center.z - blockZ;
                int distSq = deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ;

                if (dist1 >= distSq) {
                    center3 = center2;
                    center2 = center1;
                    center1 = center;
                    dist3 = dist2;
                    dist2 = dist1;
                    dist1 = distSq;
                } else if (dist2 >= distSq) {
                    center3 = center2;
                    center2 = center;
                    dist3 = dist2;
                    dist2 = distSq;
                } else if (dist3 >= distSq) {
                    center3 = center;
                    dist3 = distSq;
                }
            }
        }
    }

    FluidStatus status1 = getOrComputeAquiferStatusCached(
            center1, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth, regionParams
        );

    float similarity12 = aquiferSimilarity(dist1, dist2);
    uint blockAtY = fluidStatusAt(status1, blockY);

    if (similarity12 <= 0.0) {
        return blockAtY;
    }

    if (blockAtY == FLUID_WATER) {
        FluidStatus belowStatus = getGlobalFluidStatus(blockX, blockY - 1, blockZ);
        if (fluidStatusAt(belowStatus, blockY - 1) == FLUID_LAVA) {
            return FLUID_WATER;
        }
    }

    FluidStatus status2 = getOrComputeAquiferStatusCached(
            center2, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth, regionParams
        );

    float pressure12 = similarity12 * calculateAquiferPressure(
                blockY, status1, status2, barrierNoise
            );

    if (density + pressure12 > 0.0) {
        modifiedDensity = density + pressure12;
        return FLUID_NONE;
    }

    FluidStatus status3 = getOrComputeAquiferStatusCached(
            center3, floodednessNoise, spreadNoise, lavaNoise,
            erosion, depth, regionParams
        );

    float similarity13 = aquiferSimilarity(dist1, dist3);
    if (similarity13 > 0.0) {
        float pressure13 = similarity12 * similarity13 * calculateAquiferPressure(
                    blockY, status1, status3, barrierNoise
                );
        if (density + pressure13 > 0.0) {
            modifiedDensity = density + pressure13;
            return FLUID_NONE;
        }
    }

    float similarity23 = aquiferSimilarity(dist2, dist3);
    if (similarity23 > 0.0) {
        float pressure23 = similarity12 * similarity23 * calculateAquiferPressure(
                    blockY, status2, status3, barrierNoise
                );
        if (density + pressure23 > 0.0) {
            modifiedDensity = density + pressure23;
            return FLUID_NONE;
        }
    }

    return blockAtY;
}
