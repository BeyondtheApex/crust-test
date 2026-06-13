/**
 * @file aquifer_glsl.h
 * @brief Aquifer 系统 CPU 端配置
 *
 * GLSL 实现已迁移到:
 *   - worldgen/common/aquifer/core.glsl
 *
 * 使用方式: 在 GLSL 代码中使用 #include 引入
 *   #define AQUIFER_SEA_LEVEL 63
 *   #define AQUIFER_LAVA_LEVEL -54
 *   #include "worldgen/common/aquifer/core.glsl"
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <cstdint>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Aquifer 配置
    // ============================================================================

    struct AquiferConfig
    {
      // 网格参数 (Minecraft 原版固定值)
      static constexpr int X_SPACING = 16;
      static constexpr int Y_SPACING = 12;
      static constexpr int Z_SPACING = 16;
      static constexpr int X_RANGE = 10;
      static constexpr int Y_RANGE = 9;
      static constexpr int Z_RANGE = 10;

      // 流体常量
      int seaLevel;
      int lavaLevel;
      int minY;
      int maxY;

      // SSBO binding 索引
      uint32_t aquiferStateBinding = 10;

      // IR 缓存索引
      bool hasBarrierNoise = false;
      bool hasFloodedness = false;
      bool hasFluidSpread = false;
      bool hasLavaNoise = false;
      bool hasErosion = false;
      bool hasDepth = false;
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
