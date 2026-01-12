/**
 * @file vertical_existence_config.h
 * @brief 垂直存在性位图和 Aquifer 系统的可配置常量
 * 
 * 这些常量控制采样精度和内存使用的权衡。
 * 后续可以根据需要调整这些值。
 */

#ifndef CRUST_VERTICAL_EXISTENCE_CONFIG_H
#define CRUST_VERTICAL_EXISTENCE_CONFIG_H

#include <cstdint>

namespace crust {
namespace gpu {

// ============================================================================
// 世界高度配置 (与 ChunkColumn.h 保持一致)
// ============================================================================

/// 最小世界 Y 坐标 (方块)
constexpr int32_t WORLD_MIN_Y = -2048;

/// 最大世界 Y 坐标 (方块)
constexpr int32_t WORLD_MAX_Y = 2047;

/// 世界总高度 (方块)
constexpr int32_t WORLD_HEIGHT = WORLD_MAX_Y - WORLD_MIN_Y + 1;  // 4096

/// Section 边长
constexpr int32_t SECTION_SIZE = 16;

/// Section 方块总数 (16x16x16)
constexpr int32_t SECTION_BLOCK_COUNT = SECTION_SIZE * SECTION_SIZE * SECTION_SIZE;  // 4096

/// 总 Section 数量
constexpr int32_t TOTAL_SECTIONS = WORLD_HEIGHT / SECTION_SIZE;  // 256

// ============================================================================
// 粗粒度存在性扫描配置 (阶段 1)
// ============================================================================

/// 粗粒度采样步进 (方块) - 每 16 方块采样一次 = 每 Section 一个样本
constexpr int32_t COARSE_SAMPLE_INTERVAL = 16;

/// 粗粒度每列采样数量
constexpr int32_t COARSE_SAMPLES_PER_COLUMN = WORLD_HEIGHT / COARSE_SAMPLE_INTERVAL;  // 256

/// 粗粒度位图 uint64_t 数量 (每列)
constexpr int32_t COARSE_BITMAP_WORDS = (COARSE_SAMPLES_PER_COLUMN + 63) / 64;  // 4

/// 粗粒度位图字节数 (每 Chunk)
/// 256 列 × 4 words × 8 bytes = 8192 bytes = 8KB
constexpr int32_t COARSE_BITMAP_BYTES_PER_CHUNK = 256 * COARSE_BITMAP_WORDS * 8;

// ============================================================================
// 精细表面采样配置 (阶段 2)
// ============================================================================

/// 精细采样步进 (方块) - 在表面带内每 4 方块采样一次
constexpr int32_t FINE_SAMPLE_INTERVAL = 4;

/// 表面带范围 (Section 数) - 粗糙表面 ± N 个 Section
constexpr int32_t SURFACE_BAND_SECTIONS = 3;

/// 表面带范围 (方块) - ±48 方块
constexpr int32_t SURFACE_BAND_BLOCKS = SURFACE_BAND_SECTIONS * SECTION_SIZE;  // 48

/// 表面带总范围 (方块)
constexpr int32_t SURFACE_BAND_TOTAL = SURFACE_BAND_BLOCKS * 2;  // 96

/// 精细采样数量 (每列)
constexpr int32_t FINE_SAMPLES_PER_COLUMN = SURFACE_BAND_TOTAL / FINE_SAMPLE_INTERVAL;  // 24

/// 精细表面 Y 存储字节数 (每 Chunk)
/// 256 列 × 2 bytes (int16_t) = 512 bytes
constexpr int32_t FINE_SURFACE_BYTES_PER_CHUNK = 256 * sizeof(int16_t);

// ============================================================================
// Aquifer 配置
// ============================================================================

/// Aquifer 网格 X 间距 (方块)
constexpr int32_t AQUIFER_GRID_X_SPACING = 16;

/// Aquifer 网格 Y 间距 (方块)  
constexpr int32_t AQUIFER_GRID_Y_SPACING = 12;

/// Aquifer 网格 Z 间距 (方块)
constexpr int32_t AQUIFER_GRID_Z_SPACING = 16;

/// Aquifer 查找范围 (找最近的 3 个含水层中心)
constexpr int32_t AQUIFER_SEARCH_RANGE_X = 10;
constexpr int32_t AQUIFER_SEARCH_RANGE_Y = 9;
constexpr int32_t AQUIFER_SEARCH_RANGE_Z = 10;

/// Aquifer 表面采样偏移数量 (原版 13 个)
constexpr int32_t AQUIFER_SURFACE_SAMPLE_COUNT = 13;

/// 海平面高度 (默认值，可被 NoiseSettings 覆盖)
constexpr int32_t DEFAULT_SEA_LEVEL = 63;

/// 岩浆层高度阈值 (低于此高度可能生成岩浆)
constexpr int32_t LAVA_LEVEL_THRESHOLD = -54;

/// 深层岩浆判定的噪声阈值
constexpr float LAVA_NOISE_THRESHOLD = 0.3f;

// ============================================================================
// Aquifer 表面采样偏移表 (原版 Minecraft 相同)
// 格式: {chunk_offset_x, chunk_offset_z}
// ============================================================================

constexpr int32_t AQUIFER_SURFACE_OFFSETS[AQUIFER_SURFACE_SAMPLE_COUNT][2] = {
    {0, 0},    // 本 Chunk 中心
    {-2, -1}, {-1, -1}, {0, -1}, {1, -1},  // 北侧
    {-3, 0}, {-2, 0}, {-1, 0}, {1, 0},     // 东西侧
    {-2, 1}, {-1, 1}, {0, 1}, {1, 1}       // 南侧
};

// ============================================================================
// GPU 工作组配置
// ============================================================================

/// 粗粒度扫描工作组大小 (每个线程处理一列)
constexpr int32_t COARSE_SCAN_WORKGROUP_SIZE = 256;  // 16x16 = 256 列

/// 精细表面采样工作组大小
constexpr int32_t FINE_SURFACE_WORKGROUP_SIZE = 256;

/// Aquifer 计算工作组大小 (每个线程处理一个方块)
constexpr int32_t AQUIFER_WORKGROUP_SIZE_X = 4;
constexpr int32_t AQUIFER_WORKGROUP_SIZE_Y = 4;
constexpr int32_t AQUIFER_WORKGROUP_SIZE_Z = 4;

// ============================================================================
// 方块类型常量 (与 block_generator.cpp 保持一致)
// ============================================================================

constexpr uint8_t BLOCK_AIR = 0;
constexpr uint8_t BLOCK_STONE = 1;
constexpr uint8_t BLOCK_WATER = 2;
constexpr uint8_t BLOCK_BEDROCK = 3;
constexpr uint8_t BLOCK_DEEPSLATE = 4;
constexpr uint8_t BLOCK_LAVA = 5;

} // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_CONFIG_H
