/**
 * @file aquifer_grid_glsl.h
 * @brief Phase 2.5 Aquifer Grid GLSL 代碼生成
 *
 * =============================================================================
 * 功能
 * =============================================================================
 *
 * 為 Aquifer Grid 計算生成 GLSL Compute Shader:
 * 1. 遍歷 Aquifer 網格點 (16×12×16 間距)
 * 2. 使用 positionalRandom 生成隨機偏移的中心點
 * 3. 在中心點計算 FluidStatus (floodedness, spread, lava, erosion, depth)
 * 4. 輸出到 SSBO 供 Phase 3 讀取
 *
 * =============================================================================
 * Aquifer 網格結構
 * =============================================================================
 *
 * 對於一個 Chunk (16×384×16):
 * - X 方向: 需要覆蓋 chunk-1 到 chunk+1 的範圍 → 約 3 個網格
 * - Y 方向: 384/12 = 32 個網格
 * - Z 方向: 同 X
 *
 * 每個 Section 需要訪問的網格點約 3×3×3 = 27 個
 *
 * =============================================================================
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>
#include <cstdint>
#include "region_cache2d_glsl.h" // for getRegionSlotParamsStructGLSL
#include "glsl_math_utils.h"     // for getMathUtilsGLSL

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Region Pool 常量 (與 region_cache2d_glsl.h 保持一致)
    // ============================================================================

    /// Region 尺寸常量
    constexpr uint32_t AQUIFER_REGION_SIZE = 4;
    constexpr uint32_t AQUIFER_CHUNKS_PER_REGION = 16;
    constexpr uint32_t AQUIFER_SURFACE_HEIGHTS_PER_CHUNK = 16; // 4×4 QuartPos
    constexpr uint32_t AQUIFER_SKIP_SAMPLING_Y_PER_CHUNK = 1;  // 每 Chunk 一個

    /// skipSamplingAboveY 未計算標誌值 (INT32_MIN)
    constexpr int32_t AQUIFER_SKIP_SAMPLING_Y_UNCOMPUTED = -2147483648;

    /**
     * @brief Aquifer Grid Shader 配置
     */
    struct AquiferGridShaderConfig
    {
      // 世界參數
      int32_t minWorldY = -64;
      int32_t maxWorldY = 320;
      int32_t seaLevel = 63;
      int32_t lavaLevel = -54;

      // Aquifer positionalRandomFactory 種子
      uint32_t factorySeedLoX = 0;
      uint32_t factorySeedLoY = 0;
      uint32_t factorySeedHiX = 0;
      uint32_t factorySeedHiY = 0;

      // Region Pool 配置 (必須與實際 GpuRegionCache2DPool 一致)
      // 注意: 必須設置為 Region Pool 的 (builtin_noise_count + custom_noise_count)
      // builtin_noise_count = 11 (7 標準 + 4 Large Biomes)
      // custom_noise_count 從 VE Compiler 獲取
      uint32_t regionBuiltinNoiseCount = 11; // 內置噪聲數量
      uint32_t regionCustomNoiseCount = 0;   // 自定義噪聲數量 (從 Region Pool 獲取)
      uint32_t regionPointsPerNoise = 16;    // 每種噪聲的採樣點數 (4×4, 與 GLSL_POINTS_PER_NOISE 一致)

      /// 總噪聲數量
      uint32_t regionNoiseCount() const
      {
        return regionBuiltinNoiseCount + regionCustomNoiseCount;
      }

      // 所有 Aquifer 噪聲都通過 IR 編譯模式評估
      // 噪聲偏移量由 IRCompiler 內部處理 (使用 irNoiseOffsets[IRType::X])
      // 編譯後的 GLSL 代碼在 generateAquiferGridShader() 中注入

      // SSBO bindings
      uint32_t taskSSBOBinding = 0;
      uint32_t prefixSumSSBOBinding = 1;
      uint32_t outputSSBOBinding = 2;
      uint32_t regionPoolBinding = 3;
      uint32_t noiseDataBinding = 4;  // Set 0 binding 4 (同一 set 中)
      uint32_t columnInfoBinding = 5; // Set 0 binding 5 (ColumnInfo SSBO)

      // 工作組大小
      uint32_t localSize = 64;

      // ========================================================================
      // 計算輔助函數 (與 region_cache2d_glsl.h 保持一致)
      // ========================================================================

      /// 每 Chunk 的 Cache2D float 數量
      uint32_t floatsPerChunk() const
      {
        return regionNoiseCount() * regionPointsPerNoise;
      }

      /// 每 Region 的 Cache2D float 數量
      uint32_t floatsPerRegion() const
      {
        return AQUIFER_CHUNKS_PER_REGION * floatsPerChunk();
      }

      /// 計算 Slot 大小 (bytes)
      size_t slotSizeBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        size_t skipSamplingYBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SKIP_SAMPLING_Y_PER_CHUNK * sizeof(int32_t);
        // 對齊到 4 bytes
        return ((cache2dBytes + surfaceBytes + skipSamplingYBytes + 3) / 4) * 4;
      }

      /// skipSamplingAboveY 在 Slot 內的偏移 (bytes)
      size_t skipSamplingYOffsetBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        // 對齊到 4 bytes
        return ((cache2dBytes + surfaceBytes + 3) / 4) * 4;
      }
    };

    // ============================================================================
    // GLSL 常量生成
    // ============================================================================

    inline std::string getAquiferGridConstantsGLSL(const AquiferGridShaderConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Aquifer Grid 常量\n";
      ss << "// ============================================================================\n\n";

      // 網格參數 (與 Minecraft Aquifer.java 一致)
      ss << "const int AQUIFER_X_SPACING = 16;\n";
      ss << "const int AQUIFER_Y_SPACING = 12;\n";
      ss << "const int AQUIFER_Z_SPACING = 16;\n";
      ss << "const int AQUIFER_X_RANGE = 10;\n";
      ss << "const int AQUIFER_Y_RANGE = 9;\n";
      ss << "const int AQUIFER_Z_RANGE = 10;\n\n";

      // 世界參數
      ss << "const int WORLD_MIN_Y = " << config.minWorldY << ";\n";
      ss << "const int WORLD_MAX_Y = " << config.maxWorldY << ";\n";
      ss << "const int SEA_LEVEL = " << config.seaLevel << ";\n";
      ss << "const int LAVA_LEVEL = " << config.lavaLevel << ";\n";
      // WAY_BELOW_MIN_Y = MIN_Y << 4, where MIN_Y = -2032 (from DimensionType.java)
      // = -2032 * 16 = -32512
      ss << "const int WAY_BELOW_MIN_Y = -32512;\n\n";

      // 流體類型
      ss << "const uint FLUID_WATER = 0u;\n";
      ss << "const uint FLUID_LAVA = 1u;\n";
      ss << "const uint FLUID_AIR = 2u;\n";
      ss << "const uint FLUID_NONE = 3u;\n\n";

      // Aquifer positionalRandomFactory 種子
      ss << "// Aquifer positionalRandomFactory 種子 (Xoroshiro128++)\n";
      ss << "const uvec2 AQUIFER_FACTORY_SEED_LO = uvec2("
         << config.factorySeedLoX << "u, " << config.factorySeedLoY << "u);\n";
      ss << "const uvec2 AQUIFER_FACTORY_SEED_HI = uvec2("
         << config.factorySeedHiX << "u, " << config.factorySeedHiY << "u);\n\n";

      // 所有 Aquifer 噪聲通過 IR 編譯函數評估
      ss << "// 所有 Aquifer 噪聲通過 IR 編譯函數評估:\n";
      ss << "// computeLavaNoise(), computeFloodedness(), computeBarrierNoise(),\n";
      ss << "// computeFluidSpread(), computeErosion(), computeDepth()\n\n";

      // 工作組大小
      ss << "const uint LOCAL_SIZE = " << config.localSize << "u;\n\n";

      // 注意: Region Pool 相關常量 (CACHE2D_SLOT_SIZE_UINTS, REGION_SKIP_SAMPLING_Y_OFFSET_UINTS)
      // 已由 getRegionConstantsGLSL() 定義，這裡不再重複定義

      return ss.str();
    }

    // ============================================================================
    // GLSL 結構體生成
    // ============================================================================

    inline std::string getAquiferGridStructsGLSL()
    {
      return R"GLSL(
// ============================================================================
// Aquifer Grid 結構體 (64 bytes) - 優化後
// RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取
// ============================================================================

struct AquiferGridTask {
    // Group 1: 基本任務信息 (16 bytes)
    uint columnIdx;            // Column 索引 (用于访问 ColumnInfo.regionParams)
    uint gridPointCount;
    uint sectionMask;
    uint gridOutputOffset;     // FluidStatus 輸出 SSBO 偏移
    
    // Group 2: Y 區間信息 (16 bytes)
    int minGridY;              // floorDiv(minBlockY + 1, 12) - 1
    int maxGridY;              // floorDiv(maxBlockY + 1, 12) + 1
    uint _reserved0;
    uint _reserved1;
    
    // Group 3: 高精度坐標 - 整數部分 (16 bytes)
    int absIntX;
    int absIntY;
    int absIntZ;
    int _padInt;
    
    // Group 4: 高精度坐標 - 小數部分 (16 bytes)
    float absFracX;
    float absFracY;
    float absFracZ;
    float _padFrac;
};

// ColumnInfo 結構 (144 bytes) - 與 FlatTaskStructures.h 一致 (6 Slot 版本)
struct ColumnInfo {
    // Interp 佈局信息 (32 bytes)
    uint cornerOutputOffset;
    uint minCellY;
    uint activeCellCountY;
    uint sliceSize;
    uint totalSlices;
    uint interpNodeCount;
    uint cellWidth;
    uint cellHeight;
    // Region Slot 訪問參數 (112 bytes)
    RegionSlotParams regionParams;
};

struct AquiferGridPoint {
    int centerX;
    int centerY;
    int centerZ;
    int fluidLevel;
    uint fluidType;
    int gridX;    // 可為負數
    int gridY;    // 可為負數
    int gridZ;    // 可為負數
};

struct FluidStatus {
    int fluidLevel;
    uint fluidType;
};

)GLSL";
    }

    // ============================================================================
    // GLSL SSBO 布局
    // ============================================================================

    inline std::string getAquiferGridSSBOLayoutGLSL(const AquiferGridShaderConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Aquifer Grid SSBO 布局\n";
      ss << "// ============================================================================\n\n";

      // Task SSBO
      ss << "layout(set = 0, binding = " << config.taskSSBOBinding << ") readonly buffer TaskSSBO {\n";
      ss << "    AquiferGridTask tasks[];\n";
      ss << "} uTasks;\n\n";

      // PrefixSum SSBO
      ss << "layout(set = 0, binding = " << config.prefixSumSSBOBinding << ") readonly buffer PrefixSumSSBO {\n";
      ss << "    uint taskCount;\n";
      ss << "    uint totalItems;\n";
      ss << "    uint prefixSum[];\n";
      ss << "} uPrefixSum;\n\n";

      // Output SSBO
      ss << "layout(set = 0, binding = " << config.outputSSBOBinding << ") buffer OutputSSBO {\n";
      ss << "    AquiferGridPoint gridPoints[];\n";
      ss << "} uOutput;\n\n";

      // Region Pool SSBO (從 region_cache2d_glsl.h 獲取)
      ss << "layout(set = 0, binding = " << config.regionPoolBinding << ") coherent buffer RegionCache2DPool {\n";
      ss << "    uint data[];\n";
      ss << "} uRegionPool;\n\n";

      // ColumnInfo SSBO (用于访问 regionParams)
      ss << "// ColumnInfo SSBO (用于通过 columnIdx 访问 regionParams)\n";
      ss << "layout(set = 0, binding = " << config.columnInfoBinding << ") readonly buffer ColumnInfoBuffer {\n";
      ss << "    ColumnInfo columns[];\n";
      ss << "} uColumnInfo;\n\n";

      return ss.str();
    }

    // ============================================================================
    // 二分查找函數
    // ============================================================================

    inline std::string getAquiferGridBinarySearchGLSL()
    {
      return R"GLSL(
// ============================================================================
// 二分查找 (與 Phase 1/2/3 相同)
// ============================================================================

uint binarySearchTask(uint globalId) {
    uint left = 0u;
    uint right = uPrefixSum.taskCount;
    
    while (left < right) {
        uint mid = (left + right) / 2u;
        if (uPrefixSum.prefixSum[mid + 1u] <= globalId) {
            left = mid + 1u;
        } else {
            right = mid;
        }
    }
    return left;
}

)GLSL";
    }

    // ============================================================================
    // 數學輔助函數 (Aquifer 特有)
    // 注意: floorDivInt/floorModInt 現在由 glsl_math_utils.h 統一提供
    // ============================================================================

    inline std::string getAquiferGridMathUtilsGLSL()
    {
      return R"GLSL(
// ============================================================================
// Aquifer 網格坐標轉換函數
// ============================================================================

// 網格坐標轉換 (依賴 floorDivInt，已由 getMathUtilsGLSL 提供)
int aquiferGridX(int x) { return floorDivInt(x - 5, AQUIFER_X_SPACING); }
int aquiferGridY(int y) { return floorDivInt(y + 1, AQUIFER_Y_SPACING); }
int aquiferGridZ(int z) { return floorDivInt(z - 5, AQUIFER_Z_SPACING); }

// 從網格坐標轉回世界坐標
int fromGridX(int gridX, int offset) { return gridX * AQUIFER_X_SPACING + offset; }
int fromGridY(int gridY, int offset) { return gridY * AQUIFER_Y_SPACING + offset; }
int fromGridZ(int gridZ, int offset) { return gridZ * AQUIFER_Z_SPACING + offset; }

)GLSL";
    }

    // ============================================================================
    // Xoroshiro128++ 隨機數生成器 (與 aquifer_glsl.h 相同)
    // ============================================================================

    inline std::string getAquiferGridXoroshiroGLSL()
    {
      // 從 aquifer_glsl.h 複製相同的實現
      return R"GLSL(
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
    uvec2 term_x = aquifer_mul64_const(aquifer_signExtend64(x), 3129871u);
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
    // 注意：只有 lo 被 XOR，hi 直接使用 seedHi！
    uvec2 lo = aquifer_xor64(posHash, factorySeedLo);
    uvec2 hi = factorySeedHi;  // 修復: hi 直接使用 factorySeedHi，不需要 XOR
    if ((lo.x | lo.y | hi.x | hi.y) == 0u) {
        lo = uvec2(0x7F4A7C15u, 0x9E3779B9u);
        hi = uvec2(0xF3BCC909u, 0x6A09E667u);
    }
    return uvec4(lo, hi);
}

int xoroshiroNextInt(inout uvec4 state, int bound) {
    if (bound <= 0) return 0;
    uvec2 longVal = xoroshiroNextLong(state);
    // Java: (int)nextLong() 取低 32 位，不是高 32 位!
    // Integer.toUnsignedLong 將低 32 位作為無符號數擴展
    uint i = longVal.x;  // 修復: 使用低 32 位 (與 aquifer_glsl.h 一致)
    uvec2 j = aquifer_mul64_const(uvec2(i, 0u), uint(bound));
    uint k = j.x;
    if (k < uint(bound)) {
        uint negBound = uint(-bound);
        uint threshold = negBound % uint(bound);
        while (k < threshold) {
            longVal = xoroshiroNextLong(state);
            i = longVal.x;  // 修復: 使用低 32 位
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

)GLSL";
    }

    // ============================================================================
    // 全局流體狀態
    // ============================================================================

    inline std::string getAquiferGridFluidStatusGLSL()
    {
      return R"GLSL(
// ============================================================================
// 全局流體狀態
// ============================================================================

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

uint fluidStatusAt(FluidStatus status, int y) {
    if (y < status.fluidLevel) {
        return status.fluidType;
    }
    return FLUID_AIR;
}

// 表面採樣偏移 (13 個採樣點)
const ivec2 SURFACE_SAMPLING_OFFSETS[13] = ivec2[13](
    ivec2(0, 0), ivec2(-2, -1), ivec2(-1, -1), ivec2(0, -1), ivec2(1, -1),
    ivec2(-3, 0), ivec2(-2, 0), ivec2(-1, 0), ivec2(1, 0),
    ivec2(-2, 1), ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1)
);

)GLSL";
    }

    // ============================================================================
    // NoiseData SSBO 布局
    // ============================================================================

    inline std::string getAquiferGridNoiseSSBOGLSL(const AquiferGridShaderConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Set 1: NoiseData SSBO (與 Phase 2 共享同一個合併 buffer)\n";
      ss << "// ============================================================================\n\n";

      // PerlinNoise 定義結構
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "};\n\n";

      // NormalNoise 定義結構
      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "};\n\n";

      // NoiseData SSBO
      // 注意: AquiferGrid 使用單一 Set 0，所有 binding 都在 Set 0
      ss << "layout(std430, set = 0, binding = " << config.noiseDataBinding << ") buffer NoiseDataSSBO {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // 直接採樣噪聲偏移量 (barrier, flood, spread, lava)
      // 這些在 Aquifer Grid 專用區域 (Phase 1/2 之後的額外複製)
      ss << "// 直接採樣噪聲偏移量 (獨立複製)\n";
      ss << "// 注意: erosion/depth 通過 IR 編譯函數評估，偏移量由編譯器內部處理\n\n";

      return ss.str();
    }

    // ============================================================================
    // 噪聲採樣函數庫
    // ============================================================================

    inline std::string getAquiferGridNoiseLibraryGLSL()
    {
      return R"GLSL(
// ============================================================================
// 噪聲訪問函數 (與 block_generator_glsl.h 相同)
// ============================================================================

PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {
    PerlinNoiseDef def;
    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];
    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];
    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);
    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);
    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);
    return def;
}

NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {
    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;
    uint idx = baseOffset + noiseIdx * 20u;
    NormalNoiseDef def;
    def.first = getPerlinNoiseDef(idx);
    def.second = getPerlinNoiseDef(idx + 8u);
    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);
    return def;
}

int getOctavePerm(uint octaveIdx, int permIdx) {
    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;
    uint octaveBase = baseOffset + octaveIdx * 256u;
    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);
}

vec4 getOctaveData(uint octaveIdx) {
    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;
    uint metaBase = baseOffset + octaveIdx * 4u;
    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);
    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);
    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);
    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);
    return vec4(xo, yo, zo, amplitude);
}

// ============================================================================
// Perlin 噪聲採樣
// ============================================================================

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

float gradDot(int hash, float x, float y, float z) {
    switch(hash & 0xF) {
        case 0x0: return  x + y;
        case 0x1: return -x + y;
        case 0x2: return  x - y;
        case 0x3: return -x - y;
        case 0x4: return  x + z;
        case 0x5: return -x + z;
        case 0x6: return  x - z;
        case 0x7: return -x - z;
        case 0x8: return  y + z;
        case 0x9: return -y + z;
        case 0xA: return  y - z;
        case 0xB: return -y - z;
        case 0xC: return  y + x;
        case 0xD: return -y + z;
        case 0xE: return  y - x;
        default:  return -y - z;
    }
}

float sampleOctave(uint octaveIdx, float x, float y, float z) {
    vec4 octaveData = getOctaveData(octaveIdx);
    float xi = x + octaveData.x;
    float yi = y + octaveData.y;
    float zi = z + octaveData.z;
    
    int X = int(floor(xi));
    int Y = int(floor(yi));
    int Z = int(floor(zi));
    
    float fx = xi - float(X);
    float fy = yi - float(Y);
    float fz = zi - float(Z);
    
    float u = fade(fx);
    float v = fade(fy);
    float w = fade(fz);
    
    int A = getOctavePerm(octaveIdx, X) + Y;
    int AA = getOctavePerm(octaveIdx, A) + Z;
    int AB = getOctavePerm(octaveIdx, A + 1) + Z;
    int B = getOctavePerm(octaveIdx, X + 1) + Y;
    int BA = getOctavePerm(octaveIdx, B) + Z;
    int BB = getOctavePerm(octaveIdx, B + 1) + Z;
    
    float x0 = noiseLerp(
        gradDot(getOctavePerm(octaveIdx, AA), fx, fy, fz),
        gradDot(getOctavePerm(octaveIdx, BA), fx - 1.0, fy, fz),
        u
    );
    float x1 = noiseLerp(
        gradDot(getOctavePerm(octaveIdx, AB), fx, fy - 1.0, fz),
        gradDot(getOctavePerm(octaveIdx, BB), fx - 1.0, fy - 1.0, fz),
        u
    );
    float y0 = noiseLerp(x0, x1, v);
    
    float x2 = noiseLerp(
        gradDot(getOctavePerm(octaveIdx, AA + 1), fx, fy, fz - 1.0),
        gradDot(getOctavePerm(octaveIdx, BA + 1), fx - 1.0, fy, fz - 1.0),
        u
    );
    float x3 = noiseLerp(
        gradDot(getOctavePerm(octaveIdx, AB + 1), fx, fy - 1.0, fz - 1.0),
        gradDot(getOctavePerm(octaveIdx, BB + 1), fx - 1.0, fy - 1.0, fz - 1.0),
        u
    );
    float y1 = noiseLerp(x2, x3, v);
    
    return noiseLerp(y0, y1, w);
}

float samplePerlinNoise(PerlinNoiseDef def, float x, float y, float z) {
    float result = 0.0;
    float inputFactor = def.lowestFreqInputFactor;
    float valueFactor = def.lowestFreqValueFactor;
    
    for (uint i = 0u; i < def.octaveCount; i++) {
        uint octaveIdx = def.octaveOffset + i;
        vec4 octaveData = getOctaveData(octaveIdx);
        float amplitude = octaveData.w;
        
        if (amplitude != 0.0) {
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

const float NORMAL_NOISE_INPUT_FACTOR = 1.0181268882175227;

float sampleNormalNoise(uint noiseIdx, float x, float y, float z) {
    NormalNoiseDef def = getNormalNoiseDef(noiseIdx);
    
    float firstVal = samplePerlinNoise(def.first, x, y, z);
    float secondVal = samplePerlinNoise(def.second,
                                        x * NORMAL_NOISE_INPUT_FACTOR,
                                        y * NORMAL_NOISE_INPUT_FACTOR,
                                        z * NORMAL_NOISE_INPUT_FACTOR);
    
    return (firstVal + secondVal) * def.valueFactor;
}

)GLSL";
    }

    /**
     * @brief 生成所有 Aquifer IR 評估函數
     *
     * 實際實現需要在 AquiferGridGpuExecutor 初始化時
     * 使用 IRCompiler 編譯所有 Aquifer IR，
     * 然後將編譯結果注入到此處。
     *
     * 所有 IR 使用獨立編譯模式 (m_inPhase2=false)，跳過 Cache2D 讀取。
     *
     * @param compiledLavaNoise LavaNoise IR GLSL 代碼
     * @param compiledFloodedness Floodedness IR GLSL 代碼
     * @param compiledBarrierNoise BarrierNoise IR GLSL 代碼
     * @param compiledFluidSpread FluidSpread IR GLSL 代碼
     * @param compiledErosion Erosion IR GLSL 代碼
     * @param compiledDepth Depth IR GLSL 代碼
     */
    inline std::string getAquiferGridIRFunctionsGLSL(
        const std::string &compiledLavaNoise,
        const std::string &compiledFloodedness,
        const std::string &compiledBarrierNoise,
        const std::string &compiledFluidSpread,
        const std::string &compiledErosion,
        const std::string &compiledDepth)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Aquifer IR 評估函數 (由 IRCompiler 編譯生成)\n";
      ss << "// 網格中心不對齊 Cache2D，所有 IR 使用獨立編譯模式 (m_inPhase2=false)\n";
      ss << "// ============================================================================\n\n";

      // LavaNoise IR
      if (!compiledLavaNoise.empty())
      {
        ss << "// LavaNoise IR (3D)\n";
        ss << compiledLavaNoise << "\n\n";
      }
      else
      {
        ss << "// LavaNoise IR 未提供，使用默認值\n";
        ss << "float computeLavaNoise(float x, float y, float z) { return 0.0; }\n\n";
      }

      // Floodedness IR
      if (!compiledFloodedness.empty())
      {
        ss << "// Floodedness IR (3D)\n";
        ss << compiledFloodedness << "\n\n";
      }
      else
      {
        ss << "// Floodedness IR 未提供，使用默認值\n";
        ss << "float computeFloodedness(float x, float y, float z) { return 0.0; }\n\n";
      }

      // BarrierNoise IR
      if (!compiledBarrierNoise.empty())
      {
        ss << "// BarrierNoise IR (3D)\n";
        ss << compiledBarrierNoise << "\n\n";
      }
      else
      {
        ss << "// BarrierNoise IR 未提供，使用默認值\n";
        ss << "float computeBarrierNoise(float x, float y, float z) { return 0.0; }\n\n";
      }

      // FluidSpread IR
      if (!compiledFluidSpread.empty())
      {
        ss << "// FluidSpread IR (3D)\n";
        ss << compiledFluidSpread << "\n\n";
      }
      else
      {
        ss << "// FluidSpread IR 未提供，使用默認值\n";
        ss << "float computeFluidSpread(float x, float y, float z) { return 0.0; }\n\n";
      }

      // Erosion IR (2D)
      if (!compiledErosion.empty())
      {
        ss << "// Erosion IR (2D)\n";
        ss << compiledErosion << "\n\n";
      }
      else
      {
        ss << "// Erosion IR 未提供，使用默認值\n";
        ss << "float computeErosion(float x, float y, float z) { return 0.0; }\n\n";
      }

      // Depth IR (3D)
      if (!compiledDepth.empty())
      {
        ss << "// Depth IR (3D)\n";
        ss << compiledDepth << "\n\n";
      }
      else
      {
        // 使用默認的梯度函數 (與 Phase 3 相同)
        ss << "// Depth IR 未提供，使用默認梯度\n";
        ss << "float computeDepth(float x, float y, float z) {\n";
        ss << "    // Minecraft 1.21 depth = yClampedGradient(-64, 320, 2.5, -2.5)\n";
        ss << "    return mix(2.5, -2.5, clamp((y - (-64.0)) / (320.0 - (-64.0)), 0.0, 1.0));\n";
        ss << "}\n\n";
      }

      return ss.str();
    }

    // ============================================================================
    // PreliminarySurfaceLevel 查詢 (從 Phase 3 複製的懶計算邏輯)
    // ============================================================================

    inline std::string getAquiferGridSurfaceLevelGLSL()
    {
      return R"GLSL(
// ============================================================================
// Region Pool 訪問輔助函數 (為 Aquifer Grid 調整)
// 使用統一的 RegionSlotParams 結構
// ============================================================================

// 從 Region Pool 讀取表面高度 (使用 RegionSlotParams)
int readSurfaceHeightForTask(int chunkX, int chunkZ, uint qx, uint qz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64;  // 默認海平面
    
    int slotIdx = getRegionSlot(p, slotArrayIdx);
    ivec2 base = getRegionBaseChunk(p, slotArrayIdx);
    int baseX = base.x;
    int baseZ = base.y;
    
    int localX = chunkX - baseX;
    int localZ = chunkZ - baseZ;
    
    // 表面高度在 Cache2D 數據之後 (使用頂部定義的常量)
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);
    uint quartIdx = qz * 4u + qx;
    uint surfaceIdx = chunkIdx * REGION_SURFACE_HEIGHTS_PER_CHUNK + quartIdx;
    
    // 每個 uint 包含 2 個 int16 (VE 使用偏移編碼: value + 32768)
    // 使用 CACHE2D_SLOT_SIZE_UINTS 作為 slot 大小，與 region_cache2d_glsl.h 一致
    uint globalUintOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_FLOATS_PER_REGION + surfaceIdx / 2u;
    // 注意: uRegionPool.data 是 uint[]，直接讀取即可，不需要 floatBitsToUint
    uint packed = uRegionPool.data[globalUintOffset];
    
    // 提取 uint16 並解碼 (VE 寫入時加了 32768 偏移)
    uint raw16;
    if ((surfaceIdx & 1u) == 0u) {
        raw16 = packed & 0xFFFFu;
    } else {
        raw16 = packed >> 16u;
    }
    
    // 減去偏移量恢復原始 int16 值
    return int(raw16) - 32768;
}

// ============================================================================
// PreliminarySurfaceLevel 查詢 (從 Phase 3 移植)
// ============================================================================

// 從 Region Pool 讀取預計算的表面高度
// 優化版本：直接接收 RegionSlotParams，避免每次調用都從 SSBO 讀取
int getPreliminarySurfaceLevel(int worldX, int worldZ, RegionSlotParams p) {
    // 計算 Chunk 坐標
    int chunkX = floorDivInt(worldX, 16);
    int chunkZ = floorDivInt(worldZ, 16);
    
    // QuartPos 對齊 (4 block 粒度)
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;
    
    // 計算 QuartPos 在 Chunk 內的索引 (0-3)
    uint quartX = uint((qx >> 2) & 3);
    uint quartZ = uint((qz >> 2) & 3);
    
    return readSurfaceHeightForTask(chunkX, chunkZ, quartX, quartZ, p);
}

// ============================================================================
// skipSamplingAboveY 函數 (從 Phase 3 移植)
// ============================================================================

// 原子讀取 skipSamplingAboveY (使用 RegionSlotParams)
int readSkipSamplingAboveYForTask(int chunkX, int chunkZ, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64;  // 默認值
    
    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);
    
    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    return int(atomicOr(uRegionPool.data[globalOffset], 0u));
}

// 原子寫入 skipSamplingAboveY (僅當當前值為 UNCOMPUTED 時)
int writeSkipSamplingAboveYForTask(int chunkX, int chunkZ, int value, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return value;
    
    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);
    
    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    
    // atomicCompSwap: 如果當前值 == UNCOMPUTED, 則寫入 value, 返回舊值
    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));
    
    if (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) {
        return value;
    } else {
        return int(oldVal);
    }
}

// 計算 Aquifer 採樣範圍內的 maxPreliminarySurfaceLevel
// 優化版本：直接接收 RegionSlotParams，避免每次調用 getPreliminarySurfaceLevel 都從 SSBO 讀取
int computeMaxPreliminarySurfaceLevelForAquifer(int chunkX, int chunkZ, RegionSlotParams p) {
    // Aquifer 網格邊界計算 (與 Java Aquifer.java 一致)
    int minBlockX = chunkX * 16;
    int minBlockZ = chunkZ * 16;
    int minGridX = floorDivInt(minBlockX - 5, 16);
    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;
    int minGridZ = floorDivInt(minBlockZ - 5, 16);
    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;
    
    // 轉換為方塊坐標範圍
    int sampleMinX = minGridX * 16;
    int sampleMaxX = maxGridX * 16 + 9;
    int sampleMinZ = minGridZ * 16;
    int sampleMaxZ = maxGridZ * 16 + 9;
    
    // 遍歷範圍內的所有 QuartPos (步長 4)
    int maxSurface = -2147483648;
    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {
        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {
            int surfaceY = getPreliminarySurfaceLevel(x, z, p);
            maxSurface = max(maxSurface, surfaceY);
        }
    }
    return maxSurface;
}

// 計算 skipSamplingAboveY 值
// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1
// 原版 Java Aquifer.java: adjustSurfaceLevel(level) = level + 8 (沒有 clamp)
int computeSkipSamplingAboveYValue(int maxSurface) {
    // adjustSurfaceLevel: 只是加 8 (原版 Java)
    int adjustedSurface = maxSurface + 8;
    // gridY of (adjustedSurface + 12)
    int gridY = floorDivInt(adjustedSurface + 12, 12);
    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10
    return (gridY + 1) * 12 + 10;
}

// 獲取或計算 skipSamplingAboveY (懶惰計算，線程安全)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {
    // 1. 嘗試讀取已計算的值
    int cached = readSkipSamplingAboveYForTask(chunkX, chunkZ, p);
    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {
        return cached;
    }
    
    // 2. 計算 maxPreliminarySurfaceLevel
    int maxSurface = computeMaxPreliminarySurfaceLevelForAquifer(chunkX, chunkZ, p);
    
    // 3. 計算 skipSamplingAboveY
    int skipY = computeSkipSamplingAboveYValue(maxSurface);
    
    // 4. 原子寫入
    return writeSkipSamplingAboveYForTask(chunkX, chunkZ, skipY, p);
}

)GLSL";
    }

    // ============================================================================
    // computeFluid 函數
    // ============================================================================

    inline std::string getAquiferGridComputeFluidGLSL()
    {
      return R"GLSL(
// ============================================================================
// computeFluid - 在水體中心計算 FluidStatus
// ============================================================================

bool isDeepDarkRegion(float erosion, float depth) {
    return erosion < -0.225 && depth > 0.9;
}

int computeRandomizedFluidSurfaceLevel(int x, int y, int z, int maxSurfaceLevel, float spreadNoise) {
    int gridY = floorDivInt(y, 40);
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

// 在水體中心計算 FluidStatus (核心函數)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
FluidStatus computeFluid(int x, int y, int z, RegionSlotParams regionParams) {
    FluidStatus globalStatus = getGlobalFluidStatus(x, y, z);
    
    // 計算噪聲值 - 函數名與 IR 編譯器生成的一致
    float floodednessNoise = computeFloodedness(float(x), float(y), float(z));
    float spreadNoise = computeFluidSpread(
        float(floorDivInt(x, 16)),
        float(floorDivInt(y, 40)),
        float(floorDivInt(z, 16))
    );
    float lavaNoise = computeLavaNoise(
        float(floorDivInt(x, 64)),
        float(floorDivInt(y, 40)),
        float(floorDivInt(z, 64))
    );
    float erosion = computeErosion(float(x), float(y), float(z));
    float depth = computeDepth(float(x), float(y), float(z));
    
    int minSurfaceLevel = 2147483647;
    int centerSurfaceY = 0;  // 記錄中心點的 surfaceY
    int centerSlotIdx = -999;  // 記錄中心點的 slot index
    int j = y + 12;
    int k = y - 12;
    bool fluidPresent = false;
    
    // 遍歷 13 個表面採樣點
    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];
        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;
        
        int surfaceY = getPreliminarySurfaceLevel(sampleX, sampleZ, regionParams);
        int surfaceYPlus8 = surfaceY + 8;
        
        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);
        
        // 記錄中心點的值用於調試
        if (isCurrentPoint) {
            centerSurfaceY = surfaceY;
            // 計算 slot index 用於調試
            int chunkX = floorDivInt(sampleX, 16);
            int chunkZ = floorDivInt(sampleZ, 16);
            centerSlotIdx = findRegionSlotArrayIdx(chunkX, chunkZ, regionParams);
        }
        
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

    // ============================================================================
    // Main 函數
    // ============================================================================

    inline std::string getAquiferGridMainGLSL(const AquiferGridShaderConfig &config)
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Main 函數\n";
      ss << "// ============================================================================\n\n";

      ss << "layout(local_size_x = " << config.localSize << ", local_size_y = 1, local_size_z = 1) in;\n\n";

      ss << R"GLSL(
void main() {
    uint globalId = gl_GlobalInvocationID.x;
    
    // 超出範圍檢查
    if (globalId >= uPrefixSum.totalItems) {
        return;
    }
    
    // 二分查找找到對應的任務
    uint taskIdx = binarySearchTask(globalId);
    AquiferGridTask task = uTasks.tasks[taskIdx];
    
    // 計算任務內的本地索引
    uint taskStartOffset = uPrefixSum.prefixSum[taskIdx];
    uint localIdx = globalId - taskStartOffset;
    
    // 計算網格坐標
    // gridPointCount = (maxGridY - minGridY + 1) * gridSizeX * gridSizeZ
    // 其中 gridSizeX = 3, gridSizeZ = 3 (覆蓋 chunk 及其鄰居)
    int gridSizeX = 3;
    int gridSizeZ = 3;
    int gridSizeY = task.maxGridY - task.minGridY + 1;
    
    int localY = int(localIdx) / (gridSizeX * gridSizeZ);
    int remainder = int(localIdx) % (gridSizeX * gridSizeZ);
    int localZ = remainder / gridSizeX;
    int localX = remainder % gridSizeX;
    
    // 從 ColumnInfo SSBO 獲取 currentChunkX/Z
    RegionSlotParams regionParams = uColumnInfo.columns[task.columnIdx].regionParams;
    int currentChunkX = regionParams.currentChunkX;
    int currentChunkZ = regionParams.currentChunkZ;
    
    // 計算實際網格索引
    // 原版 Aquifer.java 構造函數:
    //   minGridX = gridX(chunkPos.getMinBlockX() - 5) = gridX(chunkX * 16 - 5)
    //   maxGridX = gridX(chunkPos.getMaxBlockX() - 5) + 1 = gridX(chunkX * 16 + 15 - 5) + 1
    //   gridSizeX = maxGridX - minGridX + 1 = 3 (對於單個 chunk)
    // 
    // 但這裡我們處理 3×3 的網格，所以需要擴展範圍
    // 實際上原版的 minGridX 已經覆蓋了所需範圍，不需要額外 -1
    int baseGridX = aquiferGridX(currentChunkX * 16);  // 修復：移除 -1
    int baseGridZ = aquiferGridZ(currentChunkZ * 16);  // 修復：移除 -1
    
    int gridX = baseGridX + localX;
    int gridY = task.minGridY + localY;
    int gridZ = baseGridZ + localZ;
    
    // 生成水體中心點
    ivec3 center = getAquiferCenter(gridX, gridY, gridZ);
    
    // ========================================================================
    // skipSamplingAboveY 優化 (懶計算)
    // 當 center.y 高於閾值時，跳過完整計算，直接使用全局狀態
    // ========================================================================
    int skipY = getOrComputeSkipSamplingAboveY(currentChunkX, currentChunkZ, regionParams);
    
    FluidStatus status;
    if (center.y > skipY) {
        // 高於地表，使用全局流體狀態
        status = getGlobalFluidStatus(center.x, center.y, center.z);
    } else {
        // 正常計算 - 傳遞已獲取的 regionParams，避免重複讀取
        status = computeFluid(center.x, center.y, center.z, regionParams);
    }
    
    // 寫入輸出
    uint outputIdx = task.gridOutputOffset + localIdx;
    uOutput.gridPoints[outputIdx].centerX = center.x;
    uOutput.gridPoints[outputIdx].centerY = center.y;
    uOutput.gridPoints[outputIdx].centerZ = center.z;
    uOutput.gridPoints[outputIdx].fluidLevel = status.fluidLevel;
    uOutput.gridPoints[outputIdx].fluidType = status.fluidType;
    uOutput.gridPoints[outputIdx].gridX = gridX;  // int, 可為負數
    uOutput.gridPoints[outputIdx].gridY = gridY;  // int, 可為負數
    uOutput.gridPoints[outputIdx].gridZ = gridZ;  // int, 可為負數
}
)GLSL";

      return ss.str();
    }

    // ============================================================================
    // 完整 Shader 生成
    // ============================================================================

    /**
     * @brief 生成完整的 Aquifer Grid Compute Shader
     *
     * @param config Shader 配置
     * @param compiledErosionIR 編譯好的 erosion IR GLSL 代碼 (可為空)
     * @param compiledLavaNoise 編譯好的 LavaNoise IR GLSL 代碼 (可為空)
     * @param compiledFloodedness 編譯好的 Floodedness IR GLSL 代碼 (可為空)
     * @param compiledBarrierNoise 編譯好的 BarrierNoise IR GLSL 代碼 (可為空)
     * @param compiledFluidSpread 編譯好的 FluidSpread IR GLSL 代碼 (可為空)
     * @param compiledErosion 編譯好的 Erosion IR GLSL 代碼 (可為空)
     * @param compiledDepth 編譯好的 Depth IR GLSL 代碼 (可為空)
     * @return 完整的 GLSL Shader 代碼
     */
    inline std::string generateAquiferGridShader(
        const AquiferGridShaderConfig &config,
        const std::string &compiledLavaNoise = "",
        const std::string &compiledFloodedness = "",
        const std::string &compiledBarrierNoise = "",
        const std::string &compiledFluidSpread = "",
        const std::string &compiledErosion = "",
        const std::string &compiledDepth = "")
    {
      std::ostringstream ss;

      ss << "#version 450\n\n";

      // Region Cache2D 常量 (必須先定義，其他常量依賴這些)
      {
        RegionCache2DConfig regionConfig;
        regionConfig.customNoiseCount = config.regionCustomNoiseCount;
        ss << getRegionConstantsGLSL(regionConfig);
      }

      // Aquifer Grid 特有常量
      ss << getAquiferGridConstantsGLSL(config);

      // 添加統一的 RegionSlotParams 結構
      ss << getRegionSlotParamsStructGLSL();

      ss << getAquiferGridStructsGLSL();

      // SSBO 布局 (必須在 Region Access 函數之前，因為 uRegionPool 被 readCache2DByGrid 使用)
      ss << getAquiferGridSSBOLayoutGLSL(config);
      ss << getAquiferGridNoiseSSBOGLSL(config); // NoiseData SSBO

      // 統一的數學輔助函數 (floorDivInt, floorModInt)
      // 必須在 Region Access 函數之前定義
      ss << glsl::getMathUtilsGLSL();

      // 添加 Region Cache2D 訪問函數 (使用 RegionSlotParams)
      // 必須在 SSBO 布局之後，因為使用 uRegionPool
      {
        RegionCache2DConfig regionConfig;
        regionConfig.customNoiseCount = config.regionCustomNoiseCount;
        // Aquifer Grid 有自己的 skipSamplingY 函數 (使用 AquiferGridTask)
        // 所以這裡設置 includeSkipSamplingY=false 避免重複定義
        ss << getRegionAccessFunctionsWithParamsGLSL(regionConfig, false);
      }

      // Aquifer 特有輔助函數
      ss << getAquiferGridBinarySearchGLSL();
      ss << getAquiferGridMathUtilsGLSL();
      ss << getAquiferGridXoroshiroGLSL();

      // 噪聲採樣函數庫
      ss << getAquiferGridNoiseLibraryGLSL();

      // 所有 Aquifer IR 評估函數
      ss << getAquiferGridIRFunctionsGLSL(
          compiledLavaNoise,
          compiledFloodedness,
          compiledBarrierNoise,
          compiledFluidSpread,
          compiledErosion,
          compiledDepth);

      // FluidStatus 和 computeFluid
      ss << getAquiferGridFluidStatusGLSL();
      ss << getAquiferGridSurfaceLevelGLSL(); // 表面高度查詢
      ss << getAquiferGridComputeFluidGLSL();

      // Main 函數
      ss << getAquiferGridMainGLSL(config);

      return ss.str();
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
