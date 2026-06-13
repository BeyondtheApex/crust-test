// ============================================================================
// OreVein 矿脉系统 GLSL 核心库
// ============================================================================
// 依赖: 无外部依赖 (自包含)
// ============================================================================

// ============================================================================
// OreVein 常量定义 (Minecraft 原版固定值)
// ============================================================================

// 矿脉类型 Y 范围
const int COPPER_MIN_Y = 0;
const int COPPER_MAX_Y = 50;
const int IRON_MIN_Y = -60;
const int IRON_MAX_Y = -8;

// 阈值常量 (来自 OreVeinifier.java)
const float VEININESS_THRESHOLD = 0.4;
const float EDGE_ROUNDOFF_BEGIN = 20.0;
const float MAX_EDGE_ROUNDOFF = 0.2;
const float VEIN_SOLIDNESS = 0.7;
const float MIN_RICHNESS = 0.1;
const float MAX_RICHNESS = 0.3;
const float MAX_RICHNESS_THRESHOLD = 0.6;
const float CHANCE_OF_RAW_ORE_BLOCK = 0.02;
const float SKIP_ORE_IF_GAP_NOISE_IS_BELOW = -0.3;

// 输出方块类型
const uint VEIN_NONE = 0u;
const uint VEIN_COPPER_ORE = 1u;
const uint VEIN_COPPER_RAW = 2u;
const uint VEIN_GRANITE = 3u;
const uint VEIN_IRON_ORE = 4u;
const uint VEIN_IRON_RAW = 5u;
const uint VEIN_TUFF = 6u;

// ============================================================================
// OreVein 随机数生成 - Xoroshiro128++
// ============================================================================

// 64 位整数用 uvec2 表示: x = 低 32 位, y = 高 32 位

uvec2 ore_add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = (lo < a.x) ? 1u : 0u;
    uint hi = a.y + b.y + carry;
    return uvec2(lo, hi);
}

uvec2 ore_xor64(uvec2 a, uvec2 b) {
    return uvec2(a.x ^ b.x, a.y ^ b.y);
}

uvec2 ore_shl64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    if (shift >= 32u) {
        return uvec2(0u, a.x << (shift - 32u));
    }
    uint hi = (a.y << shift) | (a.x >> (32u - shift));
    uint lo = a.x << shift;
    return uvec2(lo, hi);
}

uvec2 ore_shr64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    if (shift >= 32u) {
        return uvec2(a.y >> (shift - 32u), 0u);
    }
    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    return uvec2(lo, hi);
}

uvec2 ore_sar64(uvec2 a, uint shift) {
    if (shift == 0u) return a;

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

    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    if (negative) {
        hi |= (0xFFFFFFFFu << (32u - shift));
    }
    return uvec2(lo, hi);
}

uvec2 ore_rotl64(uvec2 a, uint k) {
    uvec2 left = ore_shl64(a, k);
    uvec2 right = ore_shr64(a, 64u - k);
    return uvec2(left.x | right.x, left.y | right.y);
}

struct Xoroshiro128 {
    uvec2 s0;
    uvec2 s1;
};

// Xoroshiro128++ nextLong()
uvec2 xoro_nextLong(inout Xoroshiro128 state) {
    uvec2 s0 = state.s0;
    uvec2 s1 = state.s1;

    uvec2 sum = ore_add64(s0, s1);
    uvec2 rotated = ore_rotl64(sum, 17u);
    uvec2 result = ore_add64(rotated, s0);

    s1 = ore_xor64(s1, s0);

    uvec2 s0_rot = ore_rotl64(s0, 49u);
    uvec2 s1_shl = ore_shl64(s1, 21u);
    state.s0 = ore_xor64(ore_xor64(s0_rot, s1), s1_shl);

    state.s1 = ore_rotl64(s1, 28u);

    return result;
}

// nextFloat: (nextLong() >>> 40) * 5.9604645E-8f
float xoro_nextFloat(inout Xoroshiro128 state) {
    uvec2 val = xoro_nextLong(state);
    uint bits = val.y >> 8;
    return float(bits) * 5.9604645e-8;
}

// 64 位乘以 32 位常数
uvec2 ore_mul64_const(uvec2 a, uint b) {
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

uvec2 ore_signExtend64(int x) {
    return uvec2(uint(x), (x < 0) ? 0xFFFFFFFFu : 0u);
}

// Mth.getSeed 完整实现
uvec2 ore_mthGetSeed(int x, int y, int z) {
    int temp_x = x * 3129871;
    uvec2 term_x = ore_signExtend64(temp_x);

    uvec2 term_z = ore_mul64_const(ore_signExtend64(z), 116129781u);

    uvec2 term_y = ore_signExtend64(y);

    uvec2 i = ore_xor64(ore_xor64(term_x, term_z), term_y);

    uint i_lo = i.x;
    uint i_hi = i.y;

    uvec2 lo_sq = ore_mul64_const(uvec2(i_lo, 0u), i_lo);
    uint cross = i_hi * i_lo;
    lo_sq.y += cross * 2u;

    uvec2 i_squared = lo_sq;

    uvec2 part1 = ore_mul64_const(i_squared, 42317861u);

    uvec2 part2 = ore_mul64_const(i, 11u);

    uvec2 result = ore_add64(part1, part2);

    result = ore_sar64(result, 16u);

    return result;
}

Xoroshiro128 oreVeinCreateRNG(int x, int y, int z, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec2 posHash = ore_mthGetSeed(x, y, z);
    uvec2 seedLo = ore_xor64(posHash, factorySeedLo);
    uvec2 seedHi = factorySeedHi;

    Xoroshiro128 state;
    state.s0 = seedLo;
    state.s1 = seedHi;

    if ((state.s0.x | state.s0.y | state.s1.x | state.s1.y) == 0u) {
        state.s0 = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        state.s1 = uvec2(0xF3BCC909u, 0x6A09E667u);
    }

    return state;
}

// ============================================================================
// 矿脉类型计算
// ============================================================================

const uint VEIN_TYPE_NONE = 0u;
const uint VEIN_TYPE_COPPER = 1u;
const uint VEIN_TYPE_IRON = 2u;

uint getVeinType(float veinToggle, int blockY) {
    bool isCopper = veinToggle > 0.0;

    int minY = isCopper ? COPPER_MIN_Y : IRON_MIN_Y;
    int maxY = isCopper ? COPPER_MAX_Y : IRON_MAX_Y;

    if (blockY < minY || blockY > maxY) {
        return VEIN_TYPE_NONE;
    }

    return isCopper ? VEIN_TYPE_COPPER : VEIN_TYPE_IRON;
}

int getEdgeDistance(uint veinType, int blockY) {
    if (veinType == VEIN_TYPE_COPPER) {
        int toMax = COPPER_MAX_Y - blockY;
        int toMin = blockY - COPPER_MIN_Y;
        return min(toMax, toMin);
    } else if (veinType == VEIN_TYPE_IRON) {
        int toMax = IRON_MAX_Y - blockY;
        int toMin = blockY - IRON_MIN_Y;
        return min(toMax, toMin);
    }
    return 0;
}

float clampedMap(float value, float inMin, float inMax, float outMin, float outMax) {
    float t = clamp((value - inMin) / (inMax - inMin), 0.0, 1.0);
    return mix(outMin, outMax, t);
}

// ============================================================================
// OreVein 主计算函数
// ============================================================================

uint computeOreVein(
    int blockX, int blockY, int blockZ,
    float veinToggle,
    float veinRidged,
    float veinGap,
    uvec2 factorySeedLo,
    uvec2 factorySeedHi
) {
    uint veinType = getVeinType(veinToggle, blockY);
    if (veinType == VEIN_TYPE_NONE) {
        return VEIN_NONE;
    }

    float veininess = abs(veinToggle);

    int edgeDist = getEdgeDistance(veinType, blockY);
    float edgeRoundoff = clampedMap(float(edgeDist), 0.0, EDGE_ROUNDOFF_BEGIN, -MAX_EDGE_ROUNDOFF, 0.0);

    if (veininess + edgeRoundoff < VEININESS_THRESHOLD) {
        return VEIN_NONE;
    }

    Xoroshiro128 rng = oreVeinCreateRNG(blockX, blockY, blockZ, factorySeedLo, factorySeedHi);

    float rand1 = xoro_nextFloat(rng);
    if (rand1 > VEIN_SOLIDNESS) {
        return VEIN_NONE;
    }

    if (veinRidged >= 0.0) {
        return VEIN_NONE;
    }

    float richness = clampedMap(veininess, VEININESS_THRESHOLD, MAX_RICHNESS_THRESHOLD, MIN_RICHNESS, MAX_RICHNESS);

    float rand2 = xoro_nextFloat(rng);

    if (rand2 < richness && veinGap > SKIP_ORE_IF_GAP_NOISE_IS_BELOW) {
        float rand3 = xoro_nextFloat(rng);
        if (rand3 < CHANCE_OF_RAW_ORE_BLOCK) {
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_RAW : VEIN_IRON_RAW;
        } else {
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_ORE : VEIN_IRON_ORE;
        }
    } else {
        return (veinType == VEIN_TYPE_COPPER) ? VEIN_GRANITE : VEIN_TUFF;
    }
}

// ============================================================================
// OreVein 批量计算辅助
// ============================================================================

bool shouldCheckOreVein(float finalDensity, int blockY) {
    if (finalDensity <= 0.0) {
        return false;
    }

    if (blockY < IRON_MIN_Y || blockY > COPPER_MAX_Y) {
        return false;
    }

    return true;
}
