/**
 * @file block_generator_glsl.h
 * @brief Phase 3 方块生成 GLSL 代码生成
 *
 * 整合 Density per-block 读取 + Aquifer + OreVein → Block ID
 *
 * 输入 SSBO:
 *   - Density per-block 值 (Phase 2 输出, 4096 per section per channel)
 *   - OreVein: veinToggle/veinRidged 也从 Phase 2 多通道输出读取
 *   - veinGap: 从 NoiseData 直接计算
 *   - Aquifer: 从 NoiseData 直接计算 + Region Cache
 *
 * 输出 SSBO:
 *   - Block ID (uint16_t[4096] 直接映射到 SectionData.blocks[])
 *
 * 零拷贝设计:
 *   GPU 输出格式与 SectionData.blocks[] 完全一致
 *   索引: (y << 8) | (z << 4) | x (Y-Z-X 排列)
 *
 * Phase 2 per-block 架构:
 *   - Phase 2 对每个方块位置 (4096) 求值完整 IR 树
 *   - Interpolated 节点在 Phase 2 中从 InterpCache 做三线性插值
 *   - 非线性操作 (Abs, Max 等) 在 Phase 2 per-block 执行
 *   - Phase 3 直接读取 Phase 2 的 per-block 输出值，不再做插值
 *
 * 完整实现:
 *   - Aquifer: 使用 aquifer_glsl.h 的 computeAquiferBlock()
 *   - OreVein: 使用 ore_vein_glsl.h 的 computeOreVein()
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>
#include <cstdint>

// 导入完整的 Aquifer 和 OreVein GLSL 实现
#include "aquifer_glsl.h"
#include "ore_vein_glsl.h"
#include "region_cache2d_glsl.h"
#include "ir_compiler.h"      // for DensityIRCompiler types (noise source now in worldgen/ .glsl files)

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 编译时固定方块 ID (运行时初始化)
    // ============================================================================

    /**
     * @brief GPU 使用的方块 ID 映射表
     *
     * 在初始化时从 Minecraft BlockRegistry 获取并固化
     *
     * 注意: 世界参数必须由 WorldgenPipelineSpec 派生后显式设置
     */
    struct BlockGenBlockIds
    {
      // 基础方块
      uint16_t air = 0;
      uint16_t stone = 1;
      uint16_t bedrock = 2;

      // 流体
      uint16_t water = 4;
      uint16_t lava = 5;

      // 铜矿脉方块
      uint16_t copperOre = 6;
      uint16_t rawCopperBlock = 7;
      uint16_t granite = 8;

      // 铁矿脉方块
      uint16_t deepslateIronOre = 9;
      uint16_t rawIronBlock = 10;
      uint16_t tuff = 11;

      // Y 坐标阈值 - 必須設置
      int32_t seaLevel;  // 海平面
      int32_t lavaLevel; // 岩浆层
      int32_t minWorldY; // 世界最低 Y

      // 世界种子 (用于 OreVein 随机)
      uint32_t worldSeed = 0;

      // positionalRandomFactory 种子 (用于 Aquifer)
      // Xoroshiro128++ 需要 128 位种子 (lo64 + hi64)
      uint32_t factorySeedLoX = 0;
      uint32_t factorySeedLoY = 0;
      uint32_t factorySeedHiX = 0;
      uint32_t factorySeedHiY = 0;

      // OreVein positionalRandomFactory 种子 (用于 OreVein)
      // XoroshiroPositionalRandomFactory 需要 128 位种子 (lo64 + hi64)
      // oreRandom = random.fromHashOf("minecraft:ore").forkPositional()
      uint32_t oreFactorySeedLoX = 0; // seedLo 的低 32 位
      uint32_t oreFactorySeedLoY = 0; // seedLo 的高 32 位
      uint32_t oreFactorySeedHiX = 0; // seedHi 的低 32 位
      uint32_t oreFactorySeedHiY = 0; // seedHi 的高 32 位


    };

    // ============================================================================
    // Phase 3 配置
    // ============================================================================

    /**
     * 注意: 世界参数必须由 WorldgenPipelineSpec 派生后显式设置
     */
    struct BlockGenConfig
    {
      // 采样配置 (来自 NoiseSettings) - 必須設置
      uint32_t cellWidth;  // X/Z 方向单元格大小 (4, 8, 12, 16)
      uint32_t cellHeight; // Y 方向单元格大小 (4, 8, 12, 16)

      // 世界参数 (用于 Aquifer 等) - 必須設置
      int32_t minWorldY;   // 世界最低 Y
      int32_t worldHeight; // 世界高度

      // 功能开关
      bool enableAquifer = true;
      bool enableOreVein = true;
      bool useAquiferRegionCache = true; // 使用 Region Cache 的 Aquifer (需要 region_cache2d_glsl.h)

      // Set 0 SSBO Binding 索引
      // binding 1: DensityBuffer
      // binding 2: BlockOutputBuffer
      // binding 3: RegionPool SSBO
      // binding 6: TaskBuffer
      // binding 7: PrefixSumBuffer
      // binding 8: AquiferGridBuffer
      // binding 9: ColumnInfoBuffer (shared RegionSlotParams)
      uint32_t densityInputBinding = 1;
      uint32_t blockOutputBinding = 2;
      uint32_t regionPoolBinding = 3;
      uint32_t taskBinding = 6;
      uint32_t prefixSumBinding = 7;
      uint32_t aquiferGridBinding = 8;
      uint32_t columnInfoBinding = 9;

      // Set 1: NoiseData (与 Phase 1/2 共享，binding 0)

      // ============================================================================
      // OreVein 配置
      // ============================================================================
      // veinToggle 和 veinRidged 採用 Phase 2 多通道輸出:
      // - Phase 2 對每個方塊位置 (4096) 計算完整 IR 樹
      // - Phase 2 輸出 per-block 值: density[channel 0], veinToggle[channel 1], veinRidged[channel 2]
      // - Phase 3 直接讀取 per-block 值
      // veinGap 由 IR 編譯生成 GLSL 函數（與 BarrierNoise 相同方式）

      // Phase 2 輸出通道配置
      bool usePhase2VeinChannels = false; // 是否從 Phase 2 多通道輸出讀取 veinToggle/veinRidged
      uint32_t densityChannelCount = 1;   // Phase 2 輸出通道數 (1=只有 density, 3=density+veinToggle+veinRidged)

      // IR 編譯的 veinGap 函數代碼 (由 IRCacheAnalyzer 分析後編譯)
      // Phase 3 使用 IR 編譯的 computeVeinGap(x,y,z) 函數
      std::string compiledVeinGapIR;

      // ============================================================================
      // Aquifer 配置
      // ============================================================================
      // IR 編譯的 barrierNoise 函數代碼 (由 IRCacheAnalyzer 分析後編譯)
      // Phase 3 使用 IR 編譯的 computeBarrierNoise(x,y,z) 函數
      // yScale 已包含在 IR 中，無需手動套用
      // 注意: floodedness/spread/lava/erosion/depth 在 Phase 2.5 已由 IR 計算並存入 AquiferGridPoint
      std::string compiledBarrierNoiseIR;

      // Note: Phase 2 per-block 架構
      // - Density 從 Phase 2 SSBO 直接讀取 (per-block 精度)
      // - veinToggle/veinRidged 從 Phase 2 多通道輸出讀取 (per-block 精度)
      // - BarrierNoise/VeinGap 由 IR 編譯生成 (Phase 3 即時計算)
      // - 其他 Aquifer 噪聲在 Phase 2.5 計算並存入 AquiferGridPoint

      // Region Cache 配置 (仅当 useAquiferRegionCache = true 时使用)
      uint32_t regionCustomNoiseCount = 0; // 自定义噪声数量 (除标准 8 个之外)

      // 最大批处理 Section 数量
      uint32_t maxSections = 64;
      uint32_t blocksPerSection = 4096;

      // 构建 RegionCache2DConfig
      RegionCache2DConfig toRegionConfig() const
      {
        RegionCache2DConfig rc;
        rc.customNoiseCount = regionCustomNoiseCount;
        rc.regionPoolBinding = regionPoolBinding;
        return rc;
      }

      static BlockGenConfig fromNoiseSettings(int noiseSizeHorizontal, int noiseSizeVertical)
      {
        BlockGenConfig config;
        config.cellWidth = static_cast<uint32_t>(noiseSizeHorizontal * 4);
        config.cellHeight = static_cast<uint32_t>(noiseSizeVertical * 4);
        return config;
      }
    };



    /**
     * @brief 生成 Set 1 NoiseData SSBO 布局和访问函数
     *
     * 与 Phase 1/2 使用相同的 Set 1 布局，提供完整的噪声计算能力
     */
    inline std::string getBlockGenSet1NoiseBindingsGLSL()
    {
      std::ostringstream ss;

      ss << "// ============================================================================\n";
      ss << "// Set 1 噪声数据 SSBO (与 Phase 1/2 共享)\n";
      ss << "// ============================================================================\n\n";

      // PerlinNoise 定义结构
      ss << "struct PerlinNoiseDef {\n";
      ss << "    uint octaveOffset;\n";
      ss << "    uint octaveCount;\n";
      ss << "    int firstOctave;\n";
      ss << "    float lowestFreqInputFactor;\n";
      ss << "    float lowestFreqValueFactor;\n";
      ss << "};\n\n";

      // NormalNoise 定义结构
      ss << "struct NormalNoiseDef {\n";
      ss << "    PerlinNoiseDef first;\n";
      ss << "    PerlinNoiseDef second;\n";
      ss << "    float valueFactor;\n";
      ss << "};\n\n";

      // NoiseData SSBO (Set 1, binding 0)
      ss << "layout(std430, set = 1, binding = 0) buffer NoiseData {\n";
      ss << "    uint normalNoiseCount;\n";
      ss << "    uint octaveCount;\n";
      ss << "    uint defArrayOffset;\n";
      ss << "    uint metaArrayOffset;\n";
      ss << "    uint permArrayOffset;\n";
      ss << "    uint _pad[3];\n";
      ss << "    uint rawData[];\n";
      ss << "} uNoiseData;\n\n";

      // NoiseData 访问函数
      ss << "PerlinNoiseDef getPerlinNoiseDef(uint baseIdx) {\n";
      ss << "    PerlinNoiseDef def;\n";
      ss << "    def.octaveOffset = uNoiseData.rawData[baseIdx + 0u];\n";
      ss << "    def.octaveCount = uNoiseData.rawData[baseIdx + 1u];\n";
      ss << "    def.firstOctave = int(uNoiseData.rawData[baseIdx + 2u]);\n";
      ss << "    def.lowestFreqInputFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 3u]);\n";
      ss << "    def.lowestFreqValueFactor = uintBitsToFloat(uNoiseData.rawData[baseIdx + 4u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "NormalNoiseDef getNormalNoiseDef(uint noiseIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.defArrayOffset / 4u) - 8u;\n";
      ss << "    uint idx = baseOffset + noiseIdx * 20u;\n";
      ss << "    NormalNoiseDef def;\n";
      ss << "    def.first = getPerlinNoiseDef(idx);\n";
      ss << "    def.second = getPerlinNoiseDef(idx + 8u);\n";
      ss << "    def.valueFactor = uintBitsToFloat(uNoiseData.rawData[idx + 16u]);\n";
      ss << "    return def;\n";
      ss << "}\n\n";

      ss << "int getOctavePerm(uint octaveIdx, int permIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.permArrayOffset / 4u) - 8u;\n";
      ss << "    uint octaveBase = baseOffset + octaveIdx * 256u;\n";
      ss << "    return int(uNoiseData.rawData[octaveBase + uint(permIdx & 0xFF)]);\n";
      ss << "}\n\n";

      ss << "vec4 getOctaveData(uint octaveIdx) {\n";
      ss << "    uint baseOffset = (uNoiseData.metaArrayOffset / 4u) - 8u;\n";
      ss << "    uint metaBase = baseOffset + octaveIdx * 4u;\n";
      ss << "    float xo = uintBitsToFloat(uNoiseData.rawData[metaBase + 0u]);\n";
      ss << "    float yo = uintBitsToFloat(uNoiseData.rawData[metaBase + 1u]);\n";
      ss << "    float zo = uintBitsToFloat(uNoiseData.rawData[metaBase + 2u]);\n";
      ss << "    float amplitude = uintBitsToFloat(uNoiseData.rawData[metaBase + 3u]);\n";
      ss << "    return vec4(xo, yo, zo, amplitude);\n";
      ss << "}\n\n";

      return ss.str();
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
