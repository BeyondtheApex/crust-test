/**
 * @file ore_vein_glsl.h
 * @brief OreVein 矿脉系统 CPU 端配置
 *
 * GLSL 实现已迁移到:
 *   - worldgen/common/ore_vein/core.glsl
 *
 * 使用方式: 在 GLSL 代码中使用 #include 引入
 *   #include "worldgen/common/ore_vein/core.glsl"
 */

#pragma once

#include <string>
#include <sstream>
#include <cstdint>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // OreVein 配置
    // ============================================================================

    struct OreVeinConfig
    {
      static constexpr int COPPER_MIN_Y = 0;
      static constexpr int COPPER_MAX_Y = 50;
      static constexpr int IRON_MIN_Y = -60;
      static constexpr int IRON_MAX_Y = -8;

      static constexpr float VEININESS_THRESHOLD = 0.4f;
      static constexpr float EDGE_ROUNDOFF_BEGIN = 20.0f;
      static constexpr float MAX_EDGE_ROUNDOFF = 0.2f;
      static constexpr float VEIN_SOLIDNESS = 0.7f;
      static constexpr float MIN_RICHNESS = 0.1f;
      static constexpr float MAX_RICHNESS = 0.3f;
      static constexpr float MAX_RICHNESS_THRESHOLD = 0.6f;
      static constexpr float CHANCE_OF_RAW_ORE_BLOCK = 0.02f;
      static constexpr float SKIP_ORE_IF_GAP_NOISE_IS_BELOW = -0.3f;

      uint32_t oreVeinOutputBinding = 11;
    };

    // ============================================================================
    // 方块 ID 映射
    // ============================================================================

    struct OreVeinBlockIds
    {
      uint32_t copperOre = 0;
      uint32_t rawCopperBlock = 0;
      uint32_t granite = 0;
      uint32_t deepslateIronOre = 0;
      uint32_t rawIronBlock = 0;
      uint32_t tuff = 0;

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
