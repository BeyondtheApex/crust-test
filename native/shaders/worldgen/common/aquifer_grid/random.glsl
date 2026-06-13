// ============================================================================
// Aquifer 網格坐標轉換函數
// ============================================================================

// 網格坐標轉換 (依賴 floorDivInt，已由 common/math/floor_div.glsl 提供)
int aquiferGridX(int x) {
    return floorDivInt(x - 5, AQUIFER_X_SPACING);
}
int aquiferGridY(int y) {
    return floorDivInt(y + 1, AQUIFER_Y_SPACING);
}
int aquiferGridZ(int z) {
    return floorDivInt(z - 5, AQUIFER_Z_SPACING);
}

// 從網格坐標轉回世界坐標
int fromGridX(int gridX, int offset) {
    return gridX * AQUIFER_X_SPACING + offset;
}
int fromGridY(int gridY, int offset) {
    return gridY * AQUIFER_Y_SPACING + offset;
}
int fromGridZ(int gridZ, int offset) {
    return gridZ * AQUIFER_Z_SPACING + offset;
}

// ============================================================================
// Xoroshiro128++ 隨機數生成器 (精確匹配 Java)
// ============================================================================

uvec2 aquifer_add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = uint(lo < a.x);
    uint hi = a.y + b.y + carry;
    return uvec2(lo, hi);
}

uvec2 aquifer_xor64(uvec2 a, uvec2 b) {
    return uvec2(a.x ^ b.x, a.y ^ b.y);
}

uvec2 aquifer_shl64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(0u, v.x << (k - 32u));
    return uvec2(v.x << k, (v.y << k) | (v.x >> (32u - k)));
}

uvec2 aquifer_shr64(uvec2 v, uint k) {
    if (k == 0u) return v;
    if (k >= 32u) return uvec2(v.y >> (k - 32u), 0u);
    return uvec2((v.x >> k) | (v.y << (32u - k)), v.y >> k);
}

uvec2 aquifer_sar64(uvec2 a, uint shift) {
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

uvec2 aquifer_rotl64(uvec2 v, uint k) {
    uvec2 left = aquifer_shl64(v, k);
    uvec2 right = aquifer_shr64(v, 64u - k);
    return uvec2(left.x | right.x, left.y | right.y);
}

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

uvec2 aquifer_signExtend64(int x) {
    return uvec2(uint(x), (x < 0) ? 0xFFFFFFFFu : 0u);
}

uvec2 aquifer_mthGetSeed(int x, int y, int z) {
    // term_x: (long)(x * 3129871) - int 乘法後符號擴展
    int temp_x = x * 3129871; // 32 位 int 乘法
    uvec2 term_x = aquifer_signExtend64(temp_x);
    // term_z: (long)z * 116129781L - long 乘法 (有 L 後綴)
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

uvec4 xoroshiroInit(int gridX, int gridY, int gridZ, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec2 posHash = aquifer_mthGetSeed(gridX, gridY, gridZ);
    // Java XoroshiroPositionalRandomFactory.at():
    //   long j = i ^ this.seedLo;
    //   return new XoroshiroRandomSource(j, this.seedHi);
    uvec2 lo = aquifer_xor64(posHash, factorySeedLo);
    uvec2 hi = factorySeedHi;
    if ((lo.x | lo.y | hi.x | hi.y) == 0u) {
        lo = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        hi = uvec2(0xF3BCC909u, 0x6A09E667u);
    }
    return uvec4(lo, hi);
}

int xoroshiroNextInt(inout uvec4 state, int bound) {
    if (bound <= 0) return 0;
    uvec2 longVal = xoroshiroNextLong(state);
    uint i = longVal.x; // 使用低 32 位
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

// 生成 aquifer 中心點位置
ivec3 getAquiferCenter(int gridX, int gridY, int gridZ) {
    uvec4 rng = xoroshiroInit(gridX, gridY, gridZ, AQUIFER_FACTORY_SEED_LO, AQUIFER_FACTORY_SEED_HI);
    int offsetX = xoroshiroNextInt(rng, AQUIFER_X_RANGE);
    int offsetY = xoroshiroNextInt(rng, AQUIFER_Y_RANGE);
    int offsetZ = xoroshiroNextInt(rng, AQUIFER_Z_RANGE);
    return ivec3(
        fromGridX(gridX, offsetX),
        fromGridY(gridY, offsetY),
        fromGridZ(gridZ, offsetZ)
    );
}
