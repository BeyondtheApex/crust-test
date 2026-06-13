/**
 * @file region_cache2d_glsl.h
 * @brief Region Cache2D CPU 端配置结构
 *
 * GLSL 实现已迁移到:
 *   - worldgen/common/cache2d/constants.glsl.in
 *   - worldgen/common/cache2d/slot_params.glsl
 *   - worldgen/common/cache2d/access.glsl.in
 *   - worldgen/common/cache2d/ssbo.glsl.in
 *   - worldgen/common/cache2d/skip_sampling_y.glsl
 *
 * 使用方式: 在 GLSL 代码中使用 #include 引入
 */

#pragma once

#include <cstdint>
#include <cstddef>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // Region 常量 (与 Cache2DGrid 保持一致)
    // ============================================================================

    constexpr uint32_t GLSL_REGION_SIZE = 4;
    constexpr uint32_t GLSL_CHUNKS_PER_REGION = 16;
    constexpr uint32_t GLSL_STANDARD_NOISE_COUNT = 7;
    constexpr uint32_t GLSL_LARGE_NOISE_COUNT = 4;
    constexpr uint32_t GLSL_TOTAL_NOISE_COUNT = GLSL_STANDARD_NOISE_COUNT + GLSL_LARGE_NOISE_COUNT;
    constexpr uint32_t GLSL_POINTS_PER_NOISE = 16;
    constexpr uint32_t GLSL_SURFACE_HEIGHTS_PER_CHUNK = 16;
    constexpr uint32_t GLSL_SKIP_SAMPLING_Y_PER_CHUNK = 1;

    // ============================================================================
    // Region 配置
    // ============================================================================

    struct RegionCache2DConfig
    {
      uint32_t customNoiseCount = 0;
      uint32_t regionPoolBinding = 6;

      uint32_t floatsPerChunk() const
      {
        return (GLSL_TOTAL_NOISE_COUNT + customNoiseCount) * GLSL_POINTS_PER_NOISE;
      }

      uint32_t floatsPerRegion() const
      {
        return GLSL_CHUNKS_PER_REGION * floatsPerChunk();
      }

      size_t slotSizeBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = GLSL_CHUNKS_PER_REGION * GLSL_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        size_t skipSamplingYBytes = GLSL_CHUNKS_PER_REGION * GLSL_SKIP_SAMPLING_Y_PER_CHUNK * sizeof(int32_t);
        return ((cache2dBytes + surfaceBytes + skipSamplingYBytes + 3) / 4) * 4;
      }

      size_t skipSamplingYOffsetBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = GLSL_CHUNKS_PER_REGION * GLSL_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        return ((cache2dBytes + surfaceBytes + 3) / 4) * 4;
      }
    };

  } // namespace gpu
} // namespace crust
