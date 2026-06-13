/**
 * @file aquifer_grid_glsl.h
 * @brief Phase 2.5 Aquifer Grid 配置結構 (GPU 端)
 *
 * AquiferGridShaderConfig 作為 CPU 端輸入對象保留。
 * 所有 GLSL 代碼已遷移到 worldgen/ 模板文件：
 *   - worldgen/aquifer_grid.comp.glsl.in
 *   - worldgen/common/aquifer_grid/*
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include <string>
#include <sstream>
#include <cstdint>
#include "region_cache2d_glsl.h" // for RegionCache2DConfig CPU struct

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
     *
     * 注意: 世界参数必须由 WorldgenPipelineSpec 派生后显式设置
     */
    struct AquiferGridShaderConfig
    {
      // 世界參數 - 必須設置
      int32_t minWorldY;
      int32_t maxWorldY;
      int32_t seaLevel;
      int32_t lavaLevel;

      // Aquifer positionalRandomFactory 種子
      uint32_t factorySeedLoX = 0;
      uint32_t factorySeedLoY = 0;
      uint32_t factorySeedHiX = 0;
      uint32_t factorySeedHiY = 0;

      // Region Pool 配置 (必須與實際 GpuRegionCache2DPool 一致)
      uint32_t regionBuiltinNoiseCount = 11;
      uint32_t regionCustomNoiseCount = 0;
      uint32_t regionPointsPerNoise = 16;

      uint32_t regionNoiseCount() const
      {
        return regionBuiltinNoiseCount + regionCustomNoiseCount;
      }

      // SSBO bindings
      uint32_t taskSSBOBinding = 0;
      uint32_t prefixSumSSBOBinding = 1;
      uint32_t outputSSBOBinding = 2;
      uint32_t regionPoolBinding = 3;
      uint32_t noiseDataBinding = 4;
      uint32_t columnInfoBinding = 5;
      uint32_t endIslandBinding = 6;

      // 工作組大小
      uint32_t localSize = 64;

      uint32_t floatsPerChunk() const
      {
        return regionNoiseCount() * regionPointsPerNoise;
      }

      uint32_t floatsPerRegion() const
      {
        return AQUIFER_CHUNKS_PER_REGION * floatsPerChunk();
      }

      size_t slotSizeBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        size_t skipSamplingYBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SKIP_SAMPLING_Y_PER_CHUNK * sizeof(int32_t);
        return ((cache2dBytes + surfaceBytes + skipSamplingYBytes + 3) / 4) * 4;
      }

      size_t skipSamplingYOffsetBytes() const
      {
        size_t cache2dBytes = floatsPerRegion() * sizeof(float);
        size_t surfaceBytes = AQUIFER_CHUNKS_PER_REGION * AQUIFER_SURFACE_HEIGHTS_PER_CHUNK * sizeof(int16_t);
        return ((cache2dBytes + surfaceBytes + 3) / 4) * 4;
      }
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
