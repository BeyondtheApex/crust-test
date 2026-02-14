/**
 * @file ore_vein_glsl.h
 * @brief OreVeinifier 系统 GPU GLSL 代码生成
 *
 * 实现 Minecraft OreVeinifier (大型矿脉) 系统的 GPU 版本。
 *
 * OreVeinifier 系统特性:
 * 1. 两种矿脉类型: 铜矿脉 (Y: 0-50) 和铁矿脉 (Y: -60 to -8)
 * 2. veinToggle 控制矿脉类型和强度
 * 3. veinRidged 控制矿脉形状
 * 4. veinGap 控制矿石密度
 * 5. positionalRandom 控制随机稀疏化
 *
 * 依赖的 DensityFunctions (IR):
 * - veinToggle (IR 13): 矿脉类型切换 (>0 铜, <0 铁)
 * - veinRidged (IR 14): 矿脉形状/边界
 * - veinGap (IR 15): 矿石间隙
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // OreVein 配置
    // ============================================================================

    /**
     * @brief OreVein 系统配置
     */
    struct OreVeinConfig
    {
      // 矿脉类型 Y 范围 (Minecraft 原版固定值)
      static constexpr int COPPER_MIN_Y = 0;
      static constexpr int COPPER_MAX_Y = 50;
      static constexpr int IRON_MIN_Y = -60;
      static constexpr int IRON_MAX_Y = -8;

      // 阈值常量
      static constexpr float VEININESS_THRESHOLD = 0.4f;
      static constexpr float EDGE_ROUNDOFF_BEGIN = 20.0f;
      static constexpr float MAX_EDGE_ROUNDOFF = 0.2f;
      static constexpr float VEIN_SOLIDNESS = 0.7f;
      static constexpr float MIN_RICHNESS = 0.1f;
      static constexpr float MAX_RICHNESS = 0.3f;
      static constexpr float MAX_RICHNESS_THRESHOLD = 0.6f;
      static constexpr float CHANCE_OF_RAW_ORE_BLOCK = 0.02f;
      static constexpr float SKIP_ORE_IF_GAP_NOISE_IS_BELOW = -0.3f;

      // SSBO binding 索引
      uint32_t oreVeinOutputBinding = 11;
    };

    // ============================================================================
    // GLSL 代码生成函数
    // ============================================================================

    /**
     * @brief 获取 OreVein GLSL 常量定义
     */
    inline std::string getOreVeinConstants()
    {
      return R"GLSL(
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

// 输出方块类型 (用于后续映射到实际方块ID)
const uint VEIN_NONE = 0u;           // 不生成矿脉
const uint VEIN_COPPER_ORE = 1u;     // 铜矿石 (copper_ore)
const uint VEIN_COPPER_RAW = 2u;     // 粗铜块 (raw_copper_block)
const uint VEIN_GRANITE = 3u;        // 花岗岩 (granite) - 铜矿脉填充
const uint VEIN_IRON_ORE = 4u;       // 深层铁矿石 (deepslate_iron_ore)
const uint VEIN_IRON_RAW = 5u;       // 粗铁块 (raw_iron_block)
const uint VEIN_TUFF = 6u;           // 凝灰岩 (tuff) - 铁矿脉填充

)GLSL";
    }

    /**
     * @brief 获取 OreVein 随机数函数
     *
     * 精确实现 Java XoroshiroRandomSource (Xoroshiro128++)
     * 主世界使用 XOROSHIRO 而非 LEGACY 随机源
     *
     * Java 原版算法:
     *   XoroshiroPositionalRandomFactory.at(x, y, z):
     *     long i = Mth.getSeed(x, y, z);
     *     long j = i ^ this.seedLo;
     *     return new XoroshiroRandomSource(j, this.seedHi);
     *
     *   Xoroshiro128PlusPlus.nextLong():
     *     long k = rotateLeft(seedLo + seedHi, 17) + seedLo;
     *     seedHi ^= seedLo;
     *     seedLo = rotateLeft(seedLo, 49) ^ seedHi ^ (seedHi << 21);
     *     seedHi = rotateLeft(seedHi, 28);
     *     return k;
     *
     *   nextFloat: (nextLong() >>> 40) * 5.9604645E-8f
     *             即取高 24 位
     */
    inline std::string getOreVeinRandom()
    {
      return R"GLSL(
// ============================================================================
// OreVein 随机数生成 - 精确匹配 Java XoroshiroRandomSource (Xoroshiro128++)
// ============================================================================

// 64 位整数用 uvec2 表示: x = 低 32 位, y = 高 32 位

// 64 位加法
uvec2 add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = (lo < a.x) ? 1u : 0u;
    uint hi = a.y + b.y + carry;
    return uvec2(lo, hi);
}

// 64 位 XOR
uvec2 xor64(uvec2 a, uvec2 b) {
    return uvec2(a.x ^ b.x, a.y ^ b.y);
}

// 64 位左移 (shift < 32)
uvec2 shl64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    if (shift >= 32u) {
        return uvec2(0u, a.x << (shift - 32u));
    }
    uint hi = (a.y << shift) | (a.x >> (32u - shift));
    uint lo = a.x << shift;
    return uvec2(lo, hi);
}

// 64 位右移 (shift < 64) - 邏輯右移 (無符號)
uvec2 shr64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    if (shift >= 32u) {
        return uvec2(a.y >> (shift - 32u), 0u);
    }
    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    return uvec2(lo, hi);
}

// 64 位算術右移 (有符號) - 負數時高位補 1
uvec2 sar64(uvec2 a, uint shift) {
    if (shift == 0u) return a;
    
    // 檢查符號位 (最高位)
    bool negative = (a.y & 0x80000000u) != 0u;
    
    if (shift >= 64u) {
        // 全部移出，返回全 1 (負) 或全 0 (正)
        return negative ? uvec2(0xFFFFFFFFu, 0xFFFFFFFFu) : uvec2(0u, 0u);
    }
    
    if (shift >= 32u) {
        // 高 32 位移到低 32 位
        uint lo = a.y >> (shift - 32u);
        uint hi = negative ? 0xFFFFFFFFu : 0u;
        // 對低位部分也需要符號擴展
        if (negative && shift > 32u) {
            lo |= (0xFFFFFFFFu << (64u - shift));
        }
        return uvec2(lo, hi);
    }
    
    // shift < 32
    uint lo = (a.x >> shift) | (a.y << (32u - shift));
    uint hi = a.y >> shift;
    // 如果是負數，高位補 1
    if (negative) {
        hi |= (0xFFFFFFFFu << (32u - shift));
    }
    return uvec2(lo, hi);
}

// 64 位左旋转
uvec2 rotl64(uvec2 a, uint k) {
    // rotl(x, k) = (x << k) | (x >> (64 - k))
    uvec2 left = shl64(a, k);
    uvec2 right = shr64(a, 64u - k);
    return uvec2(left.x | right.x, left.y | right.y);
}

// Xoroshiro128++ 状态
struct Xoroshiro128 {
    uvec2 s0;  // seedLo (64 位)
    uvec2 s1;  // seedHi (64 位)
};

// Xoroshiro128++ nextLong()
// Java: long k = rotateLeft(s0 + s1, 17) + s0;
//       s1 ^= s0;
//       s0 = rotateLeft(s0, 49) ^ s1 ^ (s1 << 21);
//       s1 = rotateLeft(s1, 28);
//       return k;
uvec2 xoro_nextLong(inout Xoroshiro128 state) {
    uvec2 s0 = state.s0;
    uvec2 s1 = state.s1;
    
    // result = rotl(s0 + s1, 17) + s0
    uvec2 sum = add64(s0, s1);
    uvec2 rotated = rotl64(sum, 17u);
    uvec2 result = add64(rotated, s0);
    
    // s1 ^= s0
    s1 = xor64(s1, s0);
    
    // s0 = rotl(s0, 49) ^ s1 ^ (s1 << 21)
    uvec2 s0_rot = rotl64(s0, 49u);
    uvec2 s1_shl = shl64(s1, 21u);
    state.s0 = xor64(xor64(s0_rot, s1), s1_shl);
    
    // s1 = rotl(s1, 28)
    state.s1 = rotl64(s1, 28u);
    
    return result;
}

// nextFloat: (nextLong() >>> 40) * 5.9604645E-8f
// 即取高 24 位
float xoro_nextFloat(inout Xoroshiro128 state) {
    uvec2 val = xoro_nextLong(state);
    // >>> 40: 取高 24 位
    // 高 32 位右移 8 位即可
    uint bits = val.y >> 8;  // 高 24 位
    return float(bits) * 5.9604645e-8;  // = 1.0 / 2^24
}

// Mth.getSeed(x, y, z) - 位置哈希
// Java: long i = x * 3129871 ^ z * 116129781L ^ y;
//       i = i * i * 42317861L + i * 11L;
//       return i >> 16;
//
// 需要 64 位运算

// 64 位乘以 32 位常数
uvec2 mul64_const(uvec2 a, uint b) {
    // 分块乘法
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
    
    // 加上 a_hi * b
    result_hi += a_hi * b;
    
    return uvec2(result_lo, result_hi);
}

// 有符号扩展到 64 位
uvec2 signExtend64(int x) {
    return uvec2(uint(x), (x < 0) ? 0xFFFFFFFFu : 0u);
}

// Mth.getSeed 完整实现 - 精确匹配 Java
// Java 原版:
//   long i = (long)(x * 3129871) ^ (long)z * 116129781L ^ (long)y;
//   i = i * i * 42317861L + i * 11L;
//   return i >> 16;
//
// 关键点: x * 3129871 是 **int 乘法** (没有 L 后缀)!
// 这意味着它在 32 位范围内计算，可能溢出，然后符号扩展到 long。
uvec2 mthGetSeed(int x, int y, int z) {
    // term_x: (long)(x * 3129871) - int 乘法后符号扩展
    int temp_x = x * 3129871;  // int 乘法，32 位溢出行为
    uvec2 term_x = signExtend64(temp_x);
    
    // term_z: (long)z * 116129781L - long 乘法
    uvec2 term_z = mul64_const(signExtend64(z), 116129781u);
    
    // term_y: (long)y - 直接符号扩展
    uvec2 term_y = signExtend64(y);
    
    uvec2 i = xor64(xor64(term_x, term_z), term_y);
    
    // i = i * i * 42317861 + i * 11
    // 首先计算 i * i (需要 64x64 -> 64 位结果)
    // 简化: (i_hi * 2^32 + i_lo)^2 的低 64 位
    uint i_lo = i.x;
    uint i_hi = i.y;
    
    // i_lo^2 (完整 64 位)
    uvec2 lo_sq = mul64_const(uvec2(i_lo, 0u), i_lo);
    // 2 * i_hi * i_lo (贡献到高 32 位)
    uint cross = i_hi * i_lo;
    lo_sq.y += cross * 2u;
    
    // lo_sq 就是 i*i 的低 64 位
    uvec2 i_squared = lo_sq;
    
    // i_squared * 42317861
    uvec2 part1 = mul64_const(i_squared, 42317861u);
    
    // i * 11
    uvec2 part2 = mul64_const(i, 11u);
    
    // result = part1 + part2
    uvec2 result = add64(part1, part2);
    
    // >> 16 (算術右移，保留符號位！)
    // Java 的 >> 是算術右移，負數時高位補 1
    result = sar64(result, 16u);
    
    return result;
}

// 为给定位置创建 RNG 状态
// 匹配 XoroshiroPositionalRandomFactory.at(x, y, z) - 來源: XoroshiroRandomSource.java 第 119-123 行:
//   public RandomSource at(int x, int y, int z) {
//       long i = Mth.getSeed(x, y, z);
//       long j = i ^ this.seedLo;
//       return new XoroshiroRandomSource(j, this.seedHi);  // 注意: seedHi 不做 XOR！
//   }
Xoroshiro128 oreVeinCreateRNG(int x, int y, int z, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    uvec2 posHash = mthGetSeed(x, y, z);
    uvec2 seedLo = xor64(posHash, factorySeedLo);
    uvec2 seedHi = factorySeedHi;  // 修正: seedHi 直接使用，不做 XOR！
    
    Xoroshiro128 state;
    state.s0 = seedLo;
    state.s1 = seedHi;
    
    // Xoroshiro 特殊处理: 如果两个种子都是 0，使用默认值
    if ((state.s0.x | state.s0.y | state.s1.x | state.s1.y) == 0u) {
        // -7046029254386353131L = 0x9E3779B97F4A7C15
        state.s0 = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        // 7640891576956012809L = 0x6A09E667F3BCC909
        state.s1 = uvec2(0xF3BCC909u, 0x6A09E667u);
    }
    
    return state;
}

)GLSL";
    }

    /**
     * @brief 获取矿脉类型计算函数
     *
     * 根据 veinToggle 值和 Y 坐标判断矿脉类型
     */
    inline std::string getOreVeinTypeCalc()
    {
      return R"GLSL(
// ============================================================================
// 矿脉类型计算
// ============================================================================

// 矿脉类型枚举
const uint VEIN_TYPE_NONE = 0u;
const uint VEIN_TYPE_COPPER = 1u;
const uint VEIN_TYPE_IRON = 2u;

// 判断矿脉类型和有效性
// 返回: 0 = 无效, 1 = 铜, 2 = 铁
uint getVeinType(float veinToggle, int blockY) {
    // veinToggle > 0 表示铜矿脉, < 0 表示铁矿脉
    bool isCopper = veinToggle > 0.0;
    
    int minY = isCopper ? COPPER_MIN_Y : IRON_MIN_Y;
    int maxY = isCopper ? COPPER_MAX_Y : IRON_MAX_Y;
    
    // Y 范围检查
    if (blockY < minY || blockY > maxY) {
        return VEIN_TYPE_NONE;
    }
    
    return isCopper ? VEIN_TYPE_COPPER : VEIN_TYPE_IRON;
}

// 计算到 Y 边界的最小距离 (用于边缘衰减)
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

// clampedMap: 与 Java Mth.clampedMap 一致
// map value from [inMin, inMax] to [outMin, outMax], clamped
float clampedMap(float value, float inMin, float inMax, float outMin, float outMax) {
    float t = clamp((value - inMin) / (inMax - inMin), 0.0, 1.0);
    return mix(outMin, outMax, t);
}

)GLSL";
    }

    /**
     * @brief 获取 OreVein 主计算函数
     *
     * 实现完整的矿脉判断逻辑
     */
    inline std::string getOreVeinMainFunction()
    {
      return R"GLSL(
// ============================================================================
// OreVein 主计算函数
// ============================================================================

// 计算矿脉方块类型
// 
// 输入:
//   blockX, blockY, blockZ: 方块坐标
//   veinToggle: veinToggle 噪声值 (IR 13)
//   veinRidged: veinRidged 噪声值 (IR 14)
//   veinGap: veinGap 噪声值 (IR 15)
//   factorySeedLo, factorySeedHi: oreRandom 工厂种子 (128位 Xoroshiro)
// 
// 返回:
//   VEIN_NONE (0) = 不生成矿脉
//   VEIN_COPPER_ORE (1) = 铜矿石
//   VEIN_COPPER_RAW (2) = 粗铜块
//   VEIN_GRANITE (3) = 花岗岩
//   VEIN_IRON_ORE (4) = 深层铁矿石
//   VEIN_IRON_RAW (5) = 粗铁块
//   VEIN_TUFF (6) = 凝灰岩
uint computeOreVein(
    int blockX, int blockY, int blockZ,
    float veinToggle,
    float veinRidged,
    float veinGap,
    uvec2 factorySeedLo,
    uvec2 factorySeedHi
) {
    // 1. 判断矿脉类型
    uint veinType = getVeinType(veinToggle, blockY);
    if (veinType == VEIN_TYPE_NONE) {
        return VEIN_NONE;
    }
    
    // 2. 计算矿脉强度 (取绝对值)
    float veininess = abs(veinToggle);
    
    // 3. 边缘衰减
    int edgeDist = getEdgeDistance(veinType, blockY);
    float edgeRoundoff = clampedMap(float(edgeDist), 0.0, EDGE_ROUNDOFF_BEGIN, -MAX_EDGE_ROUNDOFF, 0.0);
    
    // 4. 强度检查: veininess + edgeRoundoff < 0.4 则跳过
    if (veininess + edgeRoundoff < VEININESS_THRESHOLD) {
        return VEIN_NONE;
    }
    
    // 5. 创建位置相关的 RNG (精确匹配 Java XoroshiroRandomSource)
    Xoroshiro128 rng = oreVeinCreateRNG(blockX, blockY, blockZ, factorySeedLo, factorySeedHi);
    
    // 6. 随机稀疏化 (30% 的点直接跳过)
    float rand1 = xoro_nextFloat(rng);
    if (rand1 > VEIN_SOLIDNESS) {
        return VEIN_NONE;
    }
    
    // 7. veinRidged 检查 (矿脉形状边界)
    if (veinRidged >= 0.0) {
        return VEIN_NONE;
    }
    
    // 8. 矿石富集度计算
    // richness = clampedMap(veininess, 0.4, 0.6, 0.1, 0.3)
    float richness = clampedMap(veininess, VEININESS_THRESHOLD, MAX_RICHNESS_THRESHOLD, MIN_RICHNESS, MAX_RICHNESS);
    
    // 9. 判断是矿石还是填充物
    float rand2 = xoro_nextFloat(rng);
    
    if (rand2 < richness && veinGap > SKIP_ORE_IF_GAP_NOISE_IS_BELOW) {
        // 生成矿石
        float rand3 = xoro_nextFloat(rng);
        if (rand3 < CHANCE_OF_RAW_ORE_BLOCK) {
            // 2% 概率生成粗矿块
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_RAW : VEIN_IRON_RAW;
        } else {
            // 98% 概率生成矿石
            return (veinType == VEIN_TYPE_COPPER) ? VEIN_COPPER_ORE : VEIN_IRON_ORE;
        }
    } else {
        // 生成填充物 (花岗岩/凝灰岩)
        return (veinType == VEIN_TYPE_COPPER) ? VEIN_GRANITE : VEIN_TUFF;
    }
}

)GLSL";
    }

    /**
     * @brief 获取批量处理版本 (用于整个 Section)
     *
     * 适用于 compute shader，处理整个 Section 的矿脉计算
     */
    inline std::string getOreVeinBatchFunction()
    {
      return R"GLSL(
// ============================================================================
// OreVein 批量计算 (Compute Shader 入口)
// ============================================================================

// 用于批量处理时的条件检查
// 只有当 finalDensity > 0 (实心方块) 时才考虑矿脉替换
// 
// 返回: true = 需要检查矿脉, false = 跳过
bool shouldCheckOreVein(float finalDensity, int blockY) {
    // 只在实心方块位置考虑矿脉
    if (finalDensity <= 0.0) {
        return false;
    }
    
    // 快速 Y 范围检查 (矿脉只在 -60 到 50 之间)
    if (blockY < IRON_MIN_Y || blockY > COPPER_MAX_Y) {
        return false;
    }
    
    return true;
}

// 将矿脉类型转换为方块 ID
// 需要外部提供方块 ID 映射
// 这是一个模板函数，实际 ID 由调用者定义
/*
uint oreVeinToBlockId(uint veinResult, uint stoneBlockId) {
    switch (veinResult) {
        case VEIN_NONE:       return stoneBlockId;  // 保持原方块
        case VEIN_COPPER_ORE: return BLOCK_COPPER_ORE;
        case VEIN_COPPER_RAW: return BLOCK_RAW_COPPER_BLOCK;
        case VEIN_GRANITE:    return BLOCK_GRANITE;
        case VEIN_IRON_ORE:   return BLOCK_DEEPSLATE_IRON_ORE;
        case VEIN_IRON_RAW:   return BLOCK_RAW_IRON_BLOCK;
        case VEIN_TUFF:       return BLOCK_TUFF;
        default:              return stoneBlockId;
    }
}
*/

)GLSL";
    }

    /**
     * @brief 获取完整的 OreVein GLSL 库代码
     *
     * 依赖:
     * - veinToggle 噪声值 (由 IR 编译器计算)
     * - veinRidged 噪声值 (由 IR 编译器计算)
     * - veinGap 噪声值 (由 IR 编译器计算)
     *
     * 使用方式:
     * 1. 在 compute shader 中导入此库
     * 2. 计算 veinToggle, veinRidged, veinGap 噪声值
     * 3. 调用 computeOreVein() 获取方块类型
     * 4. 根据返回值替换方块
     */
    inline std::string getOreVeinLibraryGLSL()
    {
      return getOreVeinConstants() +
             getOreVeinRandom() +
             getOreVeinTypeCalc() +
             getOreVeinMainFunction() +
             getOreVeinBatchFunction();
    }

    // ============================================================================
    // 方块 ID 映射参考 (需要与 Java 端同步)
    // ============================================================================

    /**
     * @brief 默认方块 ID 常量 (示例，实际值需要从运行时获取)
     *
     * 这些 ID 需要在初始化时从 Minecraft 的 Block Registry 获取
     */
    struct OreVeinBlockIds
    {
      uint32_t copperOre = 0;        // minecraft:copper_ore
      uint32_t rawCopperBlock = 0;   // minecraft:raw_copper_block
      uint32_t granite = 0;          // minecraft:granite
      uint32_t deepslateIronOre = 0; // minecraft:deepslate_iron_ore
      uint32_t rawIronBlock = 0;     // minecraft:raw_iron_block
      uint32_t tuff = 0;             // minecraft:tuff

      // 生成 GLSL 常量定义
      std::string toGLSL() const
      {
        std::ostringstream ss;
        ss << "// 方块 ID 常量 (运行时初始化)\n";
        ss << "const uint BLOCK_COPPER_ORE = " << copperOre << "u;\n";
        ss << "const uint BLOCK_RAW_COPPER_BLOCK = " << rawCopperBlock << "u;\n";
        ss << "const uint BLOCK_GRANITE = " << granite << "u;\n";
        ss << "const uint BLOCK_DEEPSLATE_IRON_ORE = " << deepslateIronOre << "u;\n";
        ss << "const uint BLOCK_RAW_IRON_BLOCK = " << rawIronBlock << "u;\n";
        ss << "const uint BLOCK_TUFF = " << tuff << "u;\n";
        return ss.str();
      }
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
