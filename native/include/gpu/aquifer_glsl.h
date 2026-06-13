/**
 * @file aquifer_glsl.h
 * @brief Aquifer 系统 GPU GLSL 代码生成
 *
 * 实现 Minecraft Aquifer (含水层) 系统的 GPU 版本。
 *
 * Aquifer 系统特性:
 * 1. 低分辨率网格 (16×12×16 块) 的水体中心点
 * 2. 基于 positionalRandom 的伪随机偏移
 * 3. 三个最近水体中心的距离比较
 * 4. barrierNoise 控制水体边界
 * 5. floodedness/spread 控制水位
 * 6. lavaNoise 控制岩浆生成
 *
 * 依赖的 DensityFunctions (IR):
 * - barrierNoise (IR 11): 水体边界噪声
 * - fluidLevelFloodednessNoise (IR 10): 淹没程度
 * - fluidLevelSpreadNoise (IR 12): 水位扩散
 * - lavaNoise (IR 9): 岩浆生成
 * - erosion (IR 3): 侵蚀度 (用于 DeepDark 判断)
 * - depth (IR 4): 深度 (用于 DeepDark 判断)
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
    // Aquifer 配置
    // ============================================================================

    /**
     * @brief Aquifer 系统配置
     *
     * 注意: 世界参数必须由 WorldgenPipelineSpec 派生后显式设置
     */
    struct AquiferConfig
    {
      // 网格参数 (Minecraft 原版固定值)
      static constexpr int X_SPACING = 16;
      static constexpr int Y_SPACING = 12;
      static constexpr int Z_SPACING = 16;
      static constexpr int X_RANGE = 10; // 随机偏移范围
      static constexpr int Y_RANGE = 9;
      static constexpr int Z_RANGE = 10;

      // 流体常量 - 必須設置
      int seaLevel;  // 海平面
      int lavaLevel; // 岩浆层
      int minY;      // 世界最低 Y
      int maxY;      // 世界最高 Y

      // SSBO binding 索引
      uint32_t aquiferStateBinding = 10; // AquiferState 输出

      // IR 缓存索引 (对应 2D/3D 缓存系统)
      // 这些值从 Cache2D SSBO 读取
      bool hasBarrierNoise = false;
      bool hasFloodedness = false;
      bool hasFluidSpread = false;
      bool hasLavaNoise = false;
      bool hasErosion = false;
      bool hasDepth = false;
    };

    // ============================================================================
    // GLSL 代码生成函数
    // ============================================================================

    /**
     * @brief 获取 Aquifer GLSL 常量定义
     *
     * @param config Aquifer 配置，提供 seaLevel 和 lavaLevel 等參數
     * 網格參數是 Minecraft 原版固定常量
     */
    inline std::string getAquiferConstants(const AquiferConfig &config)
    {
      std::ostringstream ss;
      ss << R"GLSL(
// ============================================================================
// Aquifer 常量定义 (Minecraft 原版固定值)
// ============================================================================

// 网格参数 - 来自 Aquifer.java private static final
const int AQUIFER_X_SPACING = 16;
const int AQUIFER_Y_SPACING = 12;
const int AQUIFER_Z_SPACING = 16;
const int AQUIFER_X_RANGE = 10;
const int AQUIFER_Y_RANGE = 9;
const int AQUIFER_Z_RANGE = 10;

)GLSL";
      // 從配置獲取流體參數
      ss << "// 流体参数 - 从 WorldgenPipelineSpec 派生\n";
      ss << "const int SEA_LEVEL = " << config.seaLevel << ";\n";
      ss << "const int LAVA_LEVEL = " << config.lavaLevel << ";\n";
      ss << "// WAY_BELOW_MIN_Y = MIN_Y << 4, where MIN_Y = -2032 (from DimensionType.java)\n";
      ss << "// = -2032 * 16 = -32512\n";
      ss << "const int WAY_BELOW_MIN_Y = -32512;\n\n";
      ss << R"GLSL(
// 流体类型常量
const uint FLUID_WATER = 0u;
const uint FLUID_LAVA = 1u;
const uint FLUID_AIR = 2u;
const uint FLUID_NONE = 3u;  // 表示保持原密度（不是流体）

// 表面采样偏移 (13 个采样点，相对于当前 chunk 的 chunk 偏移)
// SURFACE_SAMPLING_OFFSETS_IN_CHUNKS from Aquifer.java
const ivec2 SURFACE_SAMPLING_OFFSETS[13] = ivec2[13](
    ivec2(0, 0),    // [0] 当前位置
    ivec2(-2, -1),  // [1]
    ivec2(-1, -1),  // [2]
    ivec2(0, -1),   // [3]
    ivec2(1, -1),   // [4]
    ivec2(-3, 0),   // [5]
    ivec2(-2, 0),   // [6]
    ivec2(-1, 0),   // [7]
    ivec2(1, 0),    // [8]
    ivec2(-2, 1),   // [9]
    ivec2(-1, 1),   // [10]
    ivec2(0, 1),    // [11]
    ivec2(1, 1)     // [12]
);

)GLSL";
      return ss.str();
    }

    /**
     * @brief 获取数学辅助函数
     *
     * 包含 floorDiv 等与 Java 语义一致的数学函数
     */
    inline std::string getAquiferMathUtils()
    {
      return R"GLSL(
// ============================================================================
// 数学辅助函数 (与 Java 语义一致)
// ============================================================================

// Java Math.floorDiv 的正确实现
// GLSL 整数除法是 truncation (向零取整)，Java floorDiv 是向负无穷取整
// 例: floorDiv(-25, 16) = -2，但 GLSL (-25 / 16) = -1
int floorDiv(int a, int b) {
    int q = a / b;
    // 修正: 如果符号不同且有余数，向下调整
    int r = a - q * b;
    // (r != 0) && ((r ^ b) < 0) 表示余数非零且符号不同
    return q - int((r != 0) && ((r ^ b) < 0));
}

// Java Math.floorMod
int floorMod(int a, int b) {
    return a - floorDiv(a, b) * b;
}

)GLSL";
    }

    /**
     * @brief 获取 Xoroshiro128++ 随机数生成器 (纯 32 位实现)
     *
     * 策略: 使用两个 32 位值模拟 64 位状态
     * 与 Java net.minecraft.world.level.levelgen.Xoroshiro128PlusPlus 结果一致
     */
    inline std::string getAquiferXoroshiroRNG()
    {
      return R"GLSL(
// ============================================================================
// Xoroshiro128++ 随机数生成器 (精确匹配 Java)
// ============================================================================
// 使用 uvec2 模拟 64 位: .x = 低 32 位, .y = 高 32 位

// 64 位加法 (uvec2 模拟)
uvec2 aquifer_add64(uvec2 a, uvec2 b) {
    uint lo = a.x + b.x;
    uint carry = uint(lo < a.x);  // 检测进位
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
// Java 原版:
//   long i = (long)(x * 3129871) ^ (long)z * 116129781L ^ (long)y;
//   i = i * i * 42317861L + i * 11L;
//   return i >> 16;
// 
// 关键点: x * 3129871 是 **int 乘法** (没有 L 后缀)!
// 这意味着它在 32 位范围内计算，可能溢出，然后符号扩展到 long。
// z * 116129781L 是 **long 乘法** (有 L 后缀)!
uvec2 aquifer_mthGetSeed(int x, int y, int z) {
    // term_x: (long)(x * 3129871) - int 乘法后符号扩展
    // 先做 32 位乘法 (可能溢出)，然后符号扩展到 64 位
    int temp_x = x * 3129871;  // int 乘法，32 位溢出行为
    uvec2 term_x = aquifer_signExtend64(temp_x);
    
    // term_z: (long)z * 116129781L - long 乘法
    // z 先符号扩展到 64 位，然后做 64 位乘法
    uvec2 term_z = aquifer_mul64_const(aquifer_signExtend64(z), 116129781u);
    
    // term_y: (long)y - 直接符号扩展
    uvec2 term_y = aquifer_signExtend64(y);
    
    // i = term_x ^ term_z ^ term_y
    uvec2 i = aquifer_xor64(aquifer_xor64(term_x, term_z), term_y);
    
    // i * i (64x64 -> 64 位低位)
    uint i_lo = i.x;
    uint i_hi = i.y;
    uvec2 lo_sq = aquifer_mul64_const(uvec2(i_lo, 0u), i_lo);
    uint cross = i_hi * i_lo;
    lo_sq.y += cross * 2u;
    
    uvec2 i_squared = lo_sq;
    uvec2 part1 = aquifer_mul64_const(i_squared, 42317861u);
    uvec2 part2 = aquifer_mul64_const(i, 11u);
    
    uvec2 result = aquifer_add64(part1, part2);
    
    // >> 16 (算术右移，保留符号位！)
    result = aquifer_sar64(result, 16u);
    
    return result;
}

// Xoroshiro128++ 状态 (使用 uvec4 存储两个 64 位值)
// .xy = seedLo (低 64 位), .zw = seedHi (高 64 位)

// Xoroshiro128++ nextLong (返回 uvec2)
uvec2 xoroshiroNextLong(inout uvec4 state) {
    uvec2 lo = state.xy;
    uvec2 hi = state.zw;
    
    // result = rotl(lo + hi, 17) + lo
    uvec2 sum = aquifer_add64(lo, hi);
    uvec2 result = aquifer_add64(aquifer_rotl64(sum, 17u), lo);
    
    // hi ^= lo
    hi = aquifer_xor64(hi, lo);
    
    // state.lo = rotl(lo, 49) ^ hi ^ (hi << 21)
    state.xy = aquifer_xor64(aquifer_xor64(aquifer_rotl64(lo, 49u), hi), aquifer_shl64(hi, 21u));
    
    // state.hi = rotl(hi, 28)
    state.zw = aquifer_rotl64(hi, 28u);
    
    return result;
}

// 初始化 Xoroshiro128++ 状态 (精确匹配 Java XoroshiroPositionalRandomFactory.at)
// factorySeedLo/Hi: CPU 预计算的 positionalRandomFactory 种子
// gridX, gridY, gridZ: 网格坐标
// 
// Java: long i = Mth.getSeed(x, y, z);
//       long j = i ^ this.seedLo;
//       return new XoroshiroRandomSource(j, this.seedHi);  // 注意: seedHi 没有 XOR!
uvec4 xoroshiroInit(int gridX, int gridY, int gridZ, uvec2 factorySeedLo, uvec2 factorySeedHi) {
    // 计算完整 64 位位置哈希
    uvec2 posHash = aquifer_mthGetSeed(gridX, gridY, gridZ);
    
    // 只有 lo 与 posHash XOR，hi 直接使用 factorySeedHi
    uvec2 lo = aquifer_xor64(posHash, factorySeedLo);
    uvec2 hi = factorySeedHi;  // 修复: hi 直接使用 factorySeedHi
    
    // 如果两个种子都为 0，使用默认值
    if ((lo.x | lo.y | hi.x | hi.y) == 0u) {
        lo = uvec2(0x7F4A7C15u, 0x9E3779B9u); // -7046029254386353131L
        hi = uvec2(0xF3BCC909u, 0x6A09E667u); // 7640891576956012809L
    }
    
    return uvec4(lo, hi);
}

// nextInt(bound) - 精确匹配 Java RandomSource.nextInt
// Java 实现:
//   public int nextInt() {
//       return (int)this.randomNumberGenerator.nextLong();  // 低 32 位!
//   }
//   public int nextInt(int bound) {
//       long i = Integer.toUnsignedLong(this.nextInt());  // 低 32 位，无符号扩展
//       long j = i * bound;
//       long k = j & 4294967295L;  // j 的低 32 位
//       if (k < bound) {
//           for (int l = Integer.remainderUnsigned(~bound + 1, bound); k < l; ...) {
//               // rejection loop
//           }
//       }
//       return (int)(j >> 32);  // j 的高 32 位
//   }
int xoroshiroNextInt(inout uvec4 state, int bound) {
    if (bound <= 0) return 0;
    
    // nextInt() = (int)nextLong()，即取低 32 位
    // 注意: Java 的 (int)long 取的是低 32 位，不是高 32 位!
    uvec2 longVal = xoroshiroNextLong(state);
    uint i = longVal.x;  // 低 32 位作为无符号 32 位 (Integer.toUnsignedLong)
    
    // j = i * bound (64 位结果)
    // 使用 64 位乘法: i (32 位无符号) * bound
    uvec2 j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
    
    // k = j & 0xFFFFFFFF (低 32 位)
    uint k = j.x;
    
    // Rejection sampling: 如果 k < bound，可能需要重新采样
    // threshold = Integer.remainderUnsigned(~bound + 1, bound)
    //           = (-bound) % bound (无符号)
    //           = (2^32 - bound) % bound
    // 对于小 bound (9, 10)，这个 threshold 很小，几乎不会触发 rejection
    if (k < uint(bound)) {
        uint negBound = uint(-bound);  // 2^32 - bound (无符号溢出)
        uint threshold = negBound % uint(bound);
        
        // Rejection loop
        while (k < threshold) {
            longVal = xoroshiroNextLong(state);
            i = longVal.x;  // 低 32 位
            j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
            k = j.x;
        }
    }
    
    // 返回 j >> 32 (高 32 位)
    return int(j.y);
}

)GLSL";
    }

    /**
     * @brief 获取 Aquifer 中心点生成函数
     *
     * 使用纯 32 位 RNG，与原版结果相近（非精确，但视觉等效）
     */
    inline std::string getAquiferCenterGeneration()
    {
      return R"GLSL(
// ============================================================================
// Aquifer 中心点生成
// ============================================================================

// 生成 aquifer 中心点位置
// gridX, gridY, gridZ 是 floorDiv 后的网格坐标
// factorySeedLo/Hi: CPU 预计算的 positionalRandomFactory 种子 (uvec2 模拟 64 位)
// 
// 与原版 Aquifer.java:200-203 等效:
//   RandomSource randomsource = this.positionalRandomFactory.at(l3, i4, j4);
//   l4 = BlockPos.asLong(
//       l3 * 16 + randomsource.nextInt(10),
//       i4 * 12 + randomsource.nextInt(9),
//       j4 * 16 + randomsource.nextInt(10)
//   );
ivec3 getAquiferCenter(int gridX, int gridY, int gridZ, 
                        uvec2 factorySeedLo, uvec2 factorySeedHi) {
    // 初始化 RNG 状态 (使用完整 64 位位置哈希)
    uvec4 rng = xoroshiroInit(gridX, gridY, gridZ, factorySeedLo, factorySeedHi);
    
    // 与原版顺序完全一致: X, Y, Z
    int offsetX = xoroshiroNextInt(rng, AQUIFER_X_RANGE);  // nextInt(10)
    int offsetY = xoroshiroNextInt(rng, AQUIFER_Y_RANGE);  // nextInt(9)
    int offsetZ = xoroshiroNextInt(rng, AQUIFER_Z_RANGE);  // nextInt(10)
    
    return ivec3(
        gridX * AQUIFER_X_SPACING + offsetX,
        gridY * AQUIFER_Y_SPACING + offsetY,
        gridZ * AQUIFER_Z_SPACING + offsetZ
    );
}

)GLSL";
    }

    /**
     * @brief 获取无分支 preliminarySurfaceLevel 计算函数
     *
     * 与原版 NoiseChunk.computePreliminarySurfaceLevel 完全一致
     */
    inline std::string getAquiferSurfaceLevelCalc()
    {
      return R"GLSL(
// ============================================================================
// preliminarySurfaceLevel 计算 (与原版 NoiseChunk.java:200-210 一致)
// ============================================================================

// 原版阈值: density > 0.390625 表示地表以下
const float SURFACE_DENSITY_THRESHOLD = 0.390625;

// 注意: NOISE_MIN_Y, NOISE_HEIGHT, NOISE_CELL_HEIGHT 由外部 (block_generator_glsl.h) 定义
// 这避免了常量重复定义错误

// 计算单点的 preliminarySurfaceLevel (实时计算版本 - 仅作为 fallback)
// 与原版 NoiseChunk.java:200-210 完全一致:
//   int i = QuartPos.toBlock(QuartPos.fromBlock(x));  // = (x >> 2) << 2 = x & ~3
//   int j = QuartPos.toBlock(QuartPos.fromBlock(z));
//   int k = this.noiseSettings.minY();
//   for (int l = k + this.noiseSettings.height(); l >= k; l -= this.cellHeight) {
//       if (this.initialDensityNoJaggedness.compute(...) > 0.390625) {
//           return l;
//       }
//   }
//   return Integer.MAX_VALUE;
int computePreliminarySurfaceLevelFallback(int worldX, int worldZ) {
    // QuartPos 对齐 (4 block 粒度)
    // QuartPos.toBlock(QuartPos.fromBlock(x)) = (x >> 2) << 2
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;
    
    int minY = NOISE_MIN_Y;
    int maxY = minY + NOISE_HEIGHT;
    
    // 从高到低扫描，步长 cellHeight (原版是 8)
    // 注意: 原版是 l = k + height 开始，但实际是从 maxY 开始向下
    for (int y = maxY; y >= minY; y -= NOISE_CELL_HEIGHT) {
        // 计算该高度的 initialDensityWithoutJaggedness
        // 注意: 这里需要外部提供的 computeInitialDensity 函数
        float density = computeInitialDensity(float(qx), float(y), float(qz));
        
        if (density > SURFACE_DENSITY_THRESHOLD) {
            return y;
        }
    }
    
    // 如果从未找到 (全空气列)，返回 MAX_INT
    return 2147483647;
}

// 重载版本: 接受 float 参数 (fallback)
int computePreliminarySurfaceLevelFallback(float worldX, float worldZ) {
    return computePreliminarySurfaceLevelFallback(int(floor(worldX)), int(floor(worldZ)));
}

// 别名保持向后兼容 (使用 fallback 版本)
int computePreliminarySurfaceLevel(int worldX, int worldZ) {
    return computePreliminarySurfaceLevelFallback(worldX, worldZ);
}

int computePreliminarySurfaceLevel(float worldX, float worldZ) {
    return computePreliminarySurfaceLevelFallback(worldX, worldZ);
}

)GLSL";
    }

    /**
     * @brief 获取使用 Region Cache 的 preliminarySurfaceLevel 查询函数
     *
     * 从 Region Pool 读取预计算的表面高度，避免实时计算
     * 需要 RegionSlotParams 参数传递 Region slot 信息
     */
    inline std::string getAquiferSurfaceLevelCalcCached()
    {
      return R"GLSL(
// ============================================================================
// preliminarySurfaceLevel 缓存查询 (使用 Region Pool)
// ============================================================================

// 从 Region Cache 读取表面高度 (主要版本)
// worldX, worldZ: 世界坐标 (block)
// regionParams: Region 访问参数 (包含 slot 信息)
// 
// 内部处理:
// 1. 世界坐标 → QuartPos 索引 (0-3)
// 2. 世界坐标 → Chunk 坐标
// 3. 从 Region Pool 读取缓存的表面高度
int computePreliminarySurfaceLevelCached(int worldX, int worldZ, RegionSlotParams regionParams) {
    // 计算 Chunk 坐标
    int chunkX = floorDiv(worldX, 16);
    int chunkZ = floorDiv(worldZ, 16);
    
    // QuartPos 对齐后的坐标
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;
    
    // 计算 QuartPos 在 Chunk 内的索引 (0-3)
    // QuartPos = worldX >> 2, Chunk 内偏移 = QuartPos & 3
    uint quartX = uint((qx >> 2) & 3);
    uint quartZ = uint((qz >> 2) & 3);
    
    // 使用 region_cache2d_glsl.h 提供的函数读取缓存
    return readRegionSurfaceHeightWithParams(chunkX, chunkZ, quartX, quartZ, regionParams);
}

// 重载版本: float 参数
int computePreliminarySurfaceLevelCached(float worldX, float worldZ, RegionSlotParams regionParams) {
    return computePreliminarySurfaceLevelCached(int(floor(worldX)), int(floor(worldZ)), regionParams);
}

// 使用 Chunk 偏移读取邻居表面高度 (Aquifer 13 点采样专用)
// baseX, baseZ: 当前块的世界坐标
// chunkOffsetX, chunkOffsetZ: Chunk 偏移 (来自 SURFACE_SAMPLING_OFFSETS)
// regionParams: Region 参数
int getNeighborPreliminarySurfaceLevel(int baseX, int baseZ, int chunkOffsetX, int chunkOffsetZ, 
                                        RegionSlotParams regionParams) {
    // 采样点世界坐标 = 当前坐标 + chunk 偏移 * 16
    int sampleX = baseX + chunkOffsetX * 16;
    int sampleZ = baseZ + chunkOffsetZ * 16;
    return computePreliminarySurfaceLevelCached(sampleX, sampleZ, regionParams);
}

)GLSL";
    }

    /**
     * @brief 获取 FluidStatus 结构和辅助函数
     */
    inline std::string getAquiferFluidStatus()
    {
      return R"GLSL(
// ============================================================================
// FluidStatus 结构
// ============================================================================

struct FluidStatus {
    int fluidLevel;     // 水位高度
    uint fluidType;     // 流体类型 (FLUID_WATER, FLUID_LAVA, FLUID_AIR)
};

// 根据 Y 坐标判断返回的方块类型
// 返回: 0 = 空气, 1 = 水, 2 = 岩浆
uint fluidStatusAt(FluidStatus status, int y) {
    if (y < status.fluidLevel) {
        return status.fluidType;
    }
    return FLUID_AIR;
}

// 全局流体选择器 (模拟 globalFluidPicker, 使用编译时常量)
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

// 原版 Aquifer.java:337-345:
//   protected int gridX(int x) { return Math.floorDiv(x, 16); }
//   protected int gridY(int y) { return Math.floorDiv(y, 12); }
//   protected int gridZ(int z) { return Math.floorDiv(z, 16); }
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

// 比较两个距离，返回相似度
// Java 原版: return 1.0 - (secondDistance - firstDistance) / 25.0;
// 注意: 没有使用 abs()! 这是故意的设计:
// - 当 dist1 < dist2 时, similarity < 1.0
// - 当 dist1 > dist2 时, similarity > 1.0 (可能会大于 1.0!)
float aquiferSimilarity(int dist1, int dist2) {
    return 1.0 - float(dist2 - dist1) / 25.0;  // 与 Java 一致，不使用 abs()
}

// ============================================================================
// 压力计算 (calculatePressure)
// ============================================================================

// 计算两个水体之间的压力值
// 用于判断是否在水体边界形成屏障
float calculateAquiferPressure(
    int blockY,
    FluidStatus fluid1,
    FluidStatus fluid2,
    float barrierNoise
) {
    // 水和岩浆交界处总是形成屏障
    uint type1 = fluidStatusAt(fluid1, blockY);
    uint type2 = fluidStatusAt(fluid2, blockY);
    
    if ((type1 == FLUID_LAVA && type2 == FLUID_WATER) ||
        (type1 == FLUID_WATER && type2 == FLUID_LAVA)) {
        return 2.0;
    }
    
    // 水位差
    int levelDiff = abs(fluid1.fluidLevel - fluid2.fluidLevel);
    if (levelDiff == 0) {
        return 0.0;
    }
    
    // 计算到两水位中点的距离
    float midLevel = 0.5 * float(fluid1.fluidLevel + fluid2.fluidLevel);
    float distToMid = float(blockY) + 0.5 - midLevel;
    float halfDiff = float(levelDiff) / 2.0;
    
    // 基于位置的压力贡献
    float d9 = halfDiff - abs(distToMid);
    float pressure;
    
    if (distToMid > 0.0) {
        // 上方区域
        float d11 = 0.0 + d9;
        if (d11 > 0.0) {
            pressure = d11 / 1.5;
        } else {
            pressure = d11 / 2.5;
        }
    } else {
        // 下方区域
        float d15 = 3.0 + d9;
        if (d15 > 0.0) {
            pressure = d15 / 3.0;
        } else {
            pressure = d15 / 10.0;
        }
    }
    
    // 如果压力在合理范围内，加入 barrierNoise
    float finalBarrier;
    if (pressure >= -2.0 && pressure <= 2.0) {
        finalBarrier = barrierNoise;
    } else {
        finalBarrier = 0.0;
    }
    
    return 2.0 * (finalBarrier + pressure);
}

)GLSL";
    }

    /**
     * @brief 获取 computeFluid 辅助函数 (共用版本)
     * 包含 computeSurfaceLevel, computeFluidType 等缓存和非缓存版本都需要的函数
     */
    inline std::string getAquiferComputeFluidHelpers()
    {
      return R"GLSL(
// ============================================================================
// 水体状态计算辅助函数 (缓存和非缓存版本共用)
// ============================================================================

// 判断是否为 Deep Dark 区域
bool isDeepDarkRegion(float erosion, float depth) {
    return erosion < -0.225 && depth > 0.9;
}

// 计算随机化的水位
int computeRandomizedFluidSurfaceLevel(int x, int y, int z, int maxSurfaceLevel, float spreadNoise) {
    int gridY = floorDiv(y, 40);
    int baseLevel = gridY * 40 + 20;
    float d0 = spreadNoise * 10.0;
    int spreadOffset = int(floor(d0 / 3.0)) * 3;
    int finalLevel = baseLevel + spreadOffset;
    return min(maxSurfaceLevel, finalLevel);
}

// 计算表面水位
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

// 计算流体类型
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

)GLSL";
    }

    /**
     * @brief 获取 computeFluid 缓存版本
     * 仅包含使用 Region Cache 的 computeAquiferFluidCached
     */
    inline std::string getAquiferComputeFluidCached()
    {
      return R"GLSL(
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

)GLSL";
    }

    /**
     * @brief 获取 computeFluid 和水体状态计算函数 (非缓存版本，与原版完全一致)
     */
    inline std::string getAquiferComputeFluid()
    {
      return R"GLSL(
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
    
    int minSurfaceLevel = 2147483647;  // Integer.MAX_VALUE
    int j = y + 12;   // 上方检测边界
    int k = y - 12;   // 下方检测边界
    bool fluidPresent = false;  // flag
    
    // 遍历 13 个表面采样点 (与原版 Aquifer.java:391-414 完全一致)
    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];
        
        // 计算采样坐标 (chunk 偏移转 block 偏移)
        // 原版: int l = x + SectionPos.sectionToBlockCoord(aint[0]);
        // SectionPos.sectionToBlockCoord = chunk * 16
        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;
        
        // 计算该采样点的 preliminarySurfaceLevel
        int surfaceY = computePreliminarySurfaceLevel(float(sampleX), float(sampleZ));
        int surfaceYPlus8 = surfaceY + 8;
        
        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);
        
        // 当前点特殊检查: 如果下边界在地表之上，直接返回全局状态
        // 原版: if (flag1 && k > k1) return aquifer$fluidstatus;
        if (isCurrentPoint && k > surfaceYPlus8) {
            return globalStatus;
        }
        
        // 检查上边界是否在地表之上
        bool aboveSurface = (j > surfaceYPlus8);
        
        if (aboveSurface || isCurrentPoint) {
            // 获取该采样点表面处的全局流体状态
            FluidStatus surfaceFluid = getGlobalFluidStatus(sampleX, surfaceYPlus8, sampleZ);
            
            // 如果表面处不是空气
            // 原版: if (!aquifer$fluidstatus1.at(k1).isAir())
            if (fluidStatusAt(surfaceFluid, surfaceYPlus8) != FLUID_AIR) {
                if (isCurrentPoint) {
                    fluidPresent = true;
                }
                
                // 如果在地表之上且有流体，直接返回该流体
                if (aboveSurface) {
                    return surfaceFluid;
                }
            }
        }
        
        // 更新最小表面高度
        minSurfaceLevel = min(minSurfaceLevel, surfaceY);
    }
    
    // 计算水位和流体类型 (与原版 Aquifer.java:416-419)
    int computedLevel = computeSurfaceLevel(x, y, z, globalStatus, minSurfaceLevel, fluidPresent,
                                             floodednessNoise, spreadNoise, erosion, depth);
    uint computedType = computeFluidType(x, y, z, globalStatus, computedLevel, lavaNoise);
    
    FluidStatus result;
    result.fluidLevel = computedLevel;
    result.fluidType = computedType;
    return result;
}

)GLSL";
    }

    /**
     * @brief 获取 Aquifer 主计算函数 (更新版：无需外部 preliminarySurfaceLevel)
     *
     * 需要外部传入 factorySeedLo, factorySeedHi 用于随机数生成 (uvec2 模拟 64 位)
     */
    inline std::string getAquiferMainFunction()
    {
      return R"GLSL(
// ============================================================================
// Aquifer 主计算函数 (实时计算表面高度版本)
// ============================================================================

// 计算或从缓存获取水体状态 (现在内部计算表面高度)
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

// Aquifer 主函数: 根据密度和位置计算最终方块状态
// 返回: 0 = 保持原密度(石头或空气), 1 = 水, 2 = 岩浆
// modifiedDensity: 输出参数，可能被修改的密度值
// 
// factorySeedLo, factorySeedHi: positionalRandomFactory 的种子 (uvec2 模拟 64 位)
//   由 CPU 预计算并传入，从世界种子派生
// 
// 注意: 此函数不再需要外部传入 preliminarySurfaceLevel
// 表面高度在内部通过 computePreliminarySurfaceLevel 实时计算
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
    
    // 密度 > 0 表示实心，不处理（保持原密度）
    if (density > 0.0) {
        return FLUID_NONE;
    }
    
    // 获取全局流体状态
    FluidStatus globalStatus = getGlobalFluidStatus(blockX, blockY, blockZ);
    
    // 如果在海平面以下的岩浆区域，直接返回岩浆
    if (fluidStatusAt(globalStatus, blockY) == FLUID_LAVA) {
        return FLUID_LAVA;
    }
    
    // 计算网格坐标 (使用 floorDiv，与原版一致)
    // 原版 Aquifer.java:175-177:
    //   int l = Math.floorDiv(i - 5, 16);
    //   int i1 = Math.floorDiv(j + 1, 12);
    //   int j1 = Math.floorDiv(k - 5, 16);
    int gridX = floorDiv(blockX - 5, AQUIFER_X_SPACING);
    int gridY = floorDiv(blockY + 1, AQUIFER_Y_SPACING);
    int gridZ = floorDiv(blockZ - 5, AQUIFER_Z_SPACING);
    
    // 寻找最近的 3 个水体中心
    int dist1 = 2147483647;  // MAX_INT
    int dist2 = 2147483647;
    int dist3 = 2147483647;
    ivec3 center1, center2, center3;
    
    // 遍历 2×3×2 的网格邻域 (与原版一致)
    for (int dx = 0; dx <= 1; dx++) {
        for (int dy = -1; dy <= 1; dy++) {
            for (int dz = 0; dz <= 1; dz++) {
                int gx = gridX + dx;
                int gy = gridY + dy;
                int gz = gridZ + dz;
                
                // 使用正确的随机数生成
                ivec3 center = getAquiferCenter(gx, gy, gz, factorySeedLo, factorySeedHi);
                
                int deltaX = center.x - blockX;
                int deltaY = center.y - blockY;
                int deltaZ = center.z - blockZ;
                int distSq = deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ;
                
                // 维护前 3 个最近的中心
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
    
    // 计算最近水体的状态 (内部会计算 13 点表面采样)
    FluidStatus status1 = getOrComputeAquiferStatus(
        center1, floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth
    );
    
    // 计算相似度
    float similarity12 = aquiferSimilarity(dist1, dist2);
    uint blockAtY = fluidStatusAt(status1, blockY);
    
    // 如果相似度 <= 0，直接返回第一个水体的状态
    if (similarity12 <= 0.0) {
        return blockAtY;
    }
    
    // 水和下方岩浆的特殊处理
    if (blockAtY == FLUID_WATER) {
        FluidStatus belowStatus = getGlobalFluidStatus(blockX, blockY - 1, blockZ);
        if (fluidStatusAt(belowStatus, blockY - 1) == FLUID_LAVA) {
            return FLUID_WATER;
        }
    }
    
    // 计算第二个水体的压力
    FluidStatus status2 = getOrComputeAquiferStatus(
        center2, floodednessNoise, spreadNoise, lavaNoise,
        erosion, depth
    );
    
    float pressure12 = similarity12 * calculateAquiferPressure(
        blockY, status1, status2, barrierNoise
    );
    
    if (density + pressure12 > 0.0) {
        modifiedDensity = density + pressure12;
        return FLUID_NONE;  // 形成屏障 (石头)
    }
    
    // 检查第三个水体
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
    
    // 没有形成屏障，返回流体
    return blockAtY;
}

)GLSL";
    }

    /**
     * @brief 获取使用 Region Cache 的 Aquifer 主计算函数
     *
     * 从 Region Pool 读取预计算的表面高度，避免实时计算
     * 需要 RegionSlotParams 参数传递 Region slot 信息
     */
    inline std::string getAquiferMainFunctionCached()
    {
      return R"GLSL(
// ============================================================================
// Aquifer 主计算函数 (使用 Region Cache 版本)
// ============================================================================

// 使用缓存的水体状态计算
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

// Aquifer 主函数 (使用 Region Cache 版本)
// 与 computeAquiferBlock 相同，但使用预计算的表面高度缓存
// 包含 skipSamplingAboveY 优化：当 blockY 高于阈值时跳过完整采样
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
    
    // 密度 > 0 表示实心，不处理（保持原密度）
    if (density > 0.0) {
        return FLUID_NONE;
    }
    
    FluidStatus globalStatus = getGlobalFluidStatus(blockX, blockY, blockZ);
    
    // ========================================================================
    // skipSamplingAboveY 优化 (来自 Java 原版 Aquifer.java line 175)
    // 当 blockY 高于阈值时，跳过完整的 Aquifer 采样，直接使用全局流体状态
    // ========================================================================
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
    
    // 使用缓存版本计算水体状态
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
        return FLUID_NONE;  // 形成屏障 (石头)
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

)GLSL";
    }

    /**
     * @brief 获取完整的 Aquifer GLSL 库代码 (实时计算版本)
     *
     * @param config Aquifer 配置
     *
     * 注意: 此库依赖外部定义的 computeInitialDensity(x, y, z) 函数
     * 该函数应由 IR 编译器生成，用于计算 initialDensityWithoutJaggedness
     *
     * 噪声采样坐标要求 (调用者必须使用正确的坐标):
     * - barrierNoise: 使用原始 (x, y, z) 坐标
     * - floodednessNoise: 使用原始 (x, y, z) 坐标
     * - spreadNoise: 使用 (floorDiv(x, 16), floorDiv(y, 40), floorDiv(z, 16)) 坐标
     * - lavaNoise: 使用 (floorDiv(x, 64), floorDiv(y, 40), floorDiv(z, 64)) 坐标
     * - erosion, depth: 使用原始 (x, y, z) 坐标
     */
    inline std::string getAquiferLibraryGLSL(const AquiferConfig &config)
    {
      return getAquiferConstants(config) +
             getAquiferMathUtils() +        // floorDiv, floorMod
             getAquiferXoroshiroRNG() +     // Xoroshiro128++, mthGetSeed
             getAquiferCenterGeneration() + // getAquiferCenter
             getAquiferSurfaceLevelCalc() + // 表面高度计算 (fallback)
             getAquiferFluidStatus() +
             getAquiferComputeFluid() +
             getAquiferMainFunction();
    }

    /**
     * @brief 获取使用 Region Cache 的 Aquifer GLSL 库代码
     *
     * @param config Aquifer 配置
     *
     * 此版本使用预计算的表面高度缓存，避免实时计算 initialDensityWithoutJaggedness
     * 需要在 shader 中包含 region_cache2d_glsl.h 生成的代码
     *
     * 使用方法:
     * 1. 先生成 Region Cache 代码: getRegionCache2DGlsl()
     * 2. 然后生成此库: getAquiferLibraryGLSLCached()
     * 3. 在 main 函数中使用 computeAquiferBlockCached() 替代 computeAquiferBlock()
     */
    inline std::string getAquiferLibraryGLSLCached(const AquiferConfig &config)
    {
      // 纯缓存版本 - 不包含需要 computeInitialDensity 的 fallback 代码
      return getAquiferConstants(config) +
             getAquiferMathUtils() +
             getAquiferXoroshiroRNG() +
             getAquiferCenterGeneration() +
             // 跳过 getAquiferSurfaceLevelCalc() (需要 computeInitialDensity)
             getAquiferSurfaceLevelCalcCached() + // 缓存版本的表面高度计算
             getAquiferFluidStatus() +            // FluidStatus 结构和辅助函数
             getAquiferComputeFluidHelpers() +    // computeSurfaceLevel, computeFluidType (共用)
             getAquiferComputeFluidCached() +     // 缓存版本的 computeAquiferFluidCached
             // 跳过 getAquiferMainFunction() (需要非缓存函数)
             getAquiferMainFunctionCached(); // 缓存版本的主函数
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
