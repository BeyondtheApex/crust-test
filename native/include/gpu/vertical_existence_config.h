/**
 * @file vertical_existence_config.h
 * @brief 轻量化 VE 系统配置常量
 *
 * 简化版本：只计算 2D 信息（surfaceY, erosion, depth, flags）
 */

#ifndef CRUST_VERTICAL_EXISTENCE_CONFIG_H
#define CRUST_VERTICAL_EXISTENCE_CONFIG_H

#include <cstdint>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 世界高度配置 (与 ChunkColumn.h 保持一致)
    // ============================================================================

    /// 最小世界 Y 坐标 (方块)
    constexpr int32_t WORLD_MIN_Y = -2048;

    /// 最大世界 Y 坐标 (方块)
    constexpr int32_t WORLD_MAX_Y = 2047;

    /// 世界总高度 (方块)
    constexpr int32_t WORLD_HEIGHT = WORLD_MAX_Y - WORLD_MIN_Y + 1; // 4096

    /// Section 边长
    constexpr int32_t SECTION_SIZE = 16;

    /// 总 Section 数量
    constexpr int32_t TOTAL_SECTIONS = WORLD_HEIGHT / SECTION_SIZE; // 256

    // ============================================================================
    // 通用配置
    // ============================================================================

    // 注意: 海平面高度等配置應從 WorldGeneratorConfig 獲取，不再使用編譯時常量
    // 舊的 DEFAULT_SEA_LEVEL 已移除，避免硬編碼默認值

    /// Deep Dark 判定阈值 (erosion + depth)
    constexpr float DEEP_DARK_EROSION_THRESHOLD = 0.0f;
    constexpr float DEEP_DARK_DEPTH_THRESHOLD = 1.5f;

    // ============================================================================
    // 方块类型常量 (与 block_generator.cpp 保持一致)
    // ============================================================================

    constexpr uint8_t BLOCK_AIR = 0;
    constexpr uint8_t BLOCK_STONE = 1;
    constexpr uint8_t BLOCK_WATER = 2;
    constexpr uint8_t BLOCK_BEDROCK = 3;
    constexpr uint8_t BLOCK_LAVA = 4;

  } // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_CONFIG_H
