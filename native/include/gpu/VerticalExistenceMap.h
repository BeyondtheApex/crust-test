/**
 * @file VerticalExistenceMap.h
 * @brief 垂直存在性数据结构定义 (轻量化版本)
 *
 * 用于 GPU 预计算地形的 2D 信息：
 * - 表面 Y 坐标 (方块粒度)
 * - Erosion/Depth 噪声 (用于 Deep Dark 判断)
 *
 * 设计原则：
 * - 只计算垂直不变的信息（整列共享）
 * - Section 自己计算需要 Y 坐标的 3D 噪声
 */

#ifndef CRUST_VERTICAL_EXISTENCE_MAP_H
#define CRUST_VERTICAL_EXISTENCE_MAP_H

#include <cstdint>
#include <cstring>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 轻量化 VE 结果 (每 Chunk) - 用于 Section 独立生成
    // ============================================================================

    /**
     * @struct LightweightVEResult
     * @brief 轻量化的垂直存在性扫描结果
     *
     * 每 Chunk 只存储必要的 2D 信息，供 Section 生成时使用。
     * 设计原则：
     * - 只计算垂直不变的信息（整列共享）
     * - Section 自己计算需要 Y 坐标的 3D 噪声
     *
     * 数据传递：VE 阶段(GPU) → 内存 → ChunkColumn → Section 生成
     */
    struct alignas(8) LightweightVEResult
    {
      // ========== 表面高度信息 ==========

      /// 精确表面 Y 坐标 (方块粒度)
      /// 来自 preliminarySurfaceLevel 计算
      int16_t surfaceY;

      /// 表面 Section Y (surfaceY / 16)
      int8_t surfaceSectionY;

      /// 标志位 (见下方 VEFlags)
      uint8_t flags;

      // ========== GPU Cache 信息 ==========

      /// GPU 2D 缓存槽位索引 (-1 = 无效)
      /// VE 阶段分配，Section 生成时使用
      int32_t cache2dSlot;

      // ========== 预计算结果 ==========

      /// 是否为 Deep Dark 区域 (erosion < -0.225 && depth > 0.9)
      /// 从 flags 读取
      bool isDeepDark() const
      {
        return (flags & VE_FLAG_DEEP_DARK) != 0;
      }

      /// 标志位定义
      static constexpr uint8_t VE_FLAG_VALID = 0x01;       // 数据有效
      static constexpr uint8_t VE_FLAG_DEEP_DARK = 0x02;   // Deep Dark 区域
      static constexpr uint8_t VE_FLAG_HAS_SURFACE = 0x04; // 有表面（非全空/全实心）

      /// 初始化
      void clear()
      {
        surfaceY = 0;
        surfaceSectionY = 0;
        flags = 0;
        cache2dSlot = -1;
      }

      /// 设置 Deep Dark 标志
      void setDeepDark(bool value)
      {
        if (value)
          flags |= VE_FLAG_DEEP_DARK;
        else
          flags &= ~VE_FLAG_DEEP_DARK;
      }

      /// 检查数据是否有效
      bool isValid() const
      {
        return (flags & VE_FLAG_VALID) != 0;
      }

      /// 设置数据有效
      void setValid(bool value)
      {
        if (value)
          flags |= VE_FLAG_VALID;
        else
          flags &= ~VE_FLAG_VALID;
      }
    };

    // 确保结构体大小符合预期 (8 bytes)
    static_assert(sizeof(LightweightVEResult) == 8,
                  "LightweightVEResult should be 8 bytes");

    // ============================================================================
    // 2D 噪声采样网格缓存 (每 Chunk Column)
    // ============================================================================

    /**
     * @struct Cache2DGrid
     * @brief 2D 噪声采样网格缓存 (704 bytes, alignas(16))
     *
     * 存储 VE 阶段预计算的 11 个 2D 噪声,每个噪声 4×4=16 个采样点。
     * 同一列的所有 Section 共享此缓存,避免重复计算。
     *
     * 采样网格对应 density 采样点 (cellWidth=4):
     * - X: 4 个点 (0, 4, 8, 12)
     * - Z: 4 个点 (0, 4, 8, 12)
     * - 总计: 16 个 2D 采样点
     * - block 16 需要读取相邻 Chunk 的 point 0
     *
     * 噪声类型:
     * - 0-6: 标准 Overworld 噪声 (7 个)
     * - 7-10: Large Biomes 变体 (firstOctave = -2, 放大 4 倍)
     *
     * 数据流: VE(GPU) → Cache2DGrid(CPU) → GPU Pool → Section Shader
     */
    struct alignas(16) Cache2DGrid
    {
      /// 采样点数量 (4×4)
      static constexpr uint32_t POINTS_X = 4;
      static constexpr uint32_t POINTS_Z = 4;
      static constexpr uint32_t POINTS_2D = POINTS_X * POINTS_Z; // 16

      /// 噪声类型数量
      static constexpr uint32_t NUM_STANDARD_NOISES = 7;                             ///< 标准噪声数量
      static constexpr uint32_t NUM_LARGE_NOISES = 4;                                ///< Large Biomes 噪声数量
      static constexpr uint32_t NUM_NOISES = NUM_STANDARD_NOISES + NUM_LARGE_NOISES; // 11

      /// 总数据大小 (bytes)
      static constexpr size_t DATA_SIZE = NUM_NOISES * POINTS_2D * sizeof(float); // 704

      /// 噪声类型索引
      enum NoiseIndex : uint32_t
      {
        // 标准 Overworld 噪声 (0-6, 7 个 2D 噪声)
        TEMPERATURE = 0,     ///< 温度 (2D, 用于群系)
        HUMIDITY = 1,        ///< 湿度 (2D, 用于群系)
        CONTINENTALNESS = 2, ///< 大陆性 (2D, 用于群系+地形)
        EROSION = 3,         ///< 侵蚀 (2D, 用于群系+地形)
        RIDGES = 4,          ///< 山脊 (2D, = weirdness, 用于群系)
        SHIFT_X = 5,         ///< 偏移 X (2D, 用于噪声坐标偏移)
        SHIFT_Z = 6,         ///< 偏移 Z (2D, 用于噪声坐标偏移)

        // Large Biomes 变体 (7-10, firstOctave = -2)
        TEMPERATURE_LARGE = 7,     ///< 温度 (Large Biomes)
        HUMIDITY_LARGE = 8,        ///< 湿度 (Large Biomes)
        CONTINENTALNESS_LARGE = 9, ///< 大陆性 (Large Biomes)
        EROSION_LARGE = 10,        ///< 侵蚀 (Large Biomes)
      };

      /// 噪声数据: [noiseIndex][pointIndex]
      float data[NUM_NOISES][POINTS_2D];

      /// 初始化
      void clear()
      {
        std::memset(data, 0, sizeof(data));
      }

      /// 获取 2D 索引
      static uint32_t getIndex2D(uint32_t lx, uint32_t lz)
      {
        return lx + lz * POINTS_X;
      }

      /// 读取噪声值
      float get(NoiseIndex noise, uint32_t lx, uint32_t lz) const
      {
        return data[noise][getIndex2D(lx, lz)];
      }

      /// 设置噪声值
      void set(NoiseIndex noise, uint32_t lx, uint32_t lz, float value)
      {
        data[noise][getIndex2D(lx, lz)] = value;
      }

      /// 获取整个噪声平面的指针 (用于批量操作)
      float *getNoiseData(NoiseIndex noise)
      {
        return data[noise];
      }

      const float *getNoiseData(NoiseIndex noise) const
      {
        return data[noise];
      }
    };

    static_assert(sizeof(Cache2DGrid) == 704, "Cache2DGrid must be 704 bytes (11 noises × 16 points × 4 bytes, aligned to 16)");

    // ============================================================================
    // 完整的垂直存在性数据 (每 Chunk)
    // ============================================================================

    /**
     * @struct VerticalExistenceData
     * @brief 垂直存在性数据结构 (扩展版本)
     *
     * VE 阶段输出,包含:
     * - 轻量化 VE 结果 (表面信息等)
     * - 2D 噪声缓存 (11 种噪声 × 16 采样点)
     *
     * 数据流: VE(GPU) → VerticalExistenceData → ChunkColumn → Section 生成
     *
     * 内存布局 (768 bytes, alignas(64)):
     * - offset 0: LightweightVEResult (8 bytes)
     * - offset 8: padding to 16 (8 bytes)
     * - offset 16: Cache2DGrid (704 bytes = 11 * 16 * 4)
     * - offset 720: computed (1 byte)
     * - offset 721: _padding (47 bytes)
     * - total: 768 bytes (aligned to 64)
     */
    struct alignas(64) VerticalExistenceData
    {
      /// 轻量化 VE 结果 (8 bytes) - 表面信息
      LightweightVEResult lightweightResult;

      /// 2D 噪声缓存 (704 bytes) - 预计算的 11 种 2D 噪声 (7 标准 + 4 Large Biomes)
      Cache2DGrid cache2dGrid;

      /// 是否已计算
      bool computed = false;

      /// 填充到 64 字节边界 (8 + 8(pad) + 704 + 1 = 721, 对齐到 768 需要 47 bytes)
      uint8_t _padding[47];

      /// 清空所有数据
      void clear()
      {
        lightweightResult.clear();
        cache2dGrid.clear();
        computed = false;
      }
    };

    static_assert(sizeof(VerticalExistenceData) == 768, "VerticalExistenceData should be 768 bytes");

  } // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_MAP_H
