/**
 * @file ir_compiler.h
 * @brief DensityIR → GLSL 编译器
 *
 * 将 Java 端的 DensityIR 编译为 GLSL Compute Shader。
 * 采用专用 Shader 策略，为每个 IR 生成专门的线性代码。
 *
 * 设计原则：
 * 1. SSA 风格：每个节点生成唯一的临时变量 (v0, v1, v2...)
 * 2. 常量内联：NoiseParams 等参数直接编译为 GLSL 字面量
 * 3. 噪声表分离：Permutation Table 通过 SSBO 传入
 */

#pragma once

#ifdef CRUST_USE_VULKAN

#include "generator/density_ir.h"
#include "gpu/GpuCommon.h"
#include "gpu/IRCacheAnalyzer.h"
#include <string>
#include <sstream>
#include <vector>
#include <unordered_map>

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 编译选项
    // ============================================================================

    /**
     * @brief 密度采样网格配置
     *
     * 用于参数化采样点的 3D 网格布局，支持数据包动态配置。
     * 默认配置对应 Minecraft 原版的 4x8x4 单元格 (5×3×5 采样点)。
     */
    struct DensitySamplingConfig
    {
      // === 基础配置 (来自 Data Pack NoiseSettings) ===
      // cellWidth = noiseSizeHorizontal * 4, 有效值: 4, 8, 12, 16
      // cellHeight = noiseSizeVertical * 4, 有效值: 4, 8, 12, 16
      uint32_t cellWidth = 4;  // 单元格 X/Z 宽度 (noiseSize * 4: 4,8,12,16)
      uint32_t cellHeight = 8; // 单元格 Y 高度 (noiseSize * 4: 4,8,12,16)

      // === 派生数据 (自动计算) ===
      uint32_t pointsX = 5;      // X 方向采样点数 (16/cellWidth + 1)
      uint32_t pointsY = 3;      // Y 方向采样点数 (16/cellHeight + 1)
      uint32_t pointsZ = 5;      // Z 方向采样点数 (16/cellWidth + 1)
      uint32_t strideY = 5;      // Y 方向步长 (pointsX)
      uint32_t strideZ = 15;     // Z 方向步长 (pointsX * pointsY)
      uint32_t totalPoints = 75; // 总采样点数 (pointsX * pointsY * pointsZ)

      // === 批处理配置 ===
      uint32_t sectionsPerBatch = 1; // 每个 WorkGroup 处理的 Section 数量
      uint32_t workGroupSize = 128;  // WorkGroup 大小 (1D 线性)

      /**
       * @brief 从 cellWidth/cellHeight 重新计算所有派生数据
       */
      void recalculate()
      {
        // 约束: cellWidth/Height = noiseSize * 4, 有效值: 4, 8, 12, 16
        // 假设 cellWidth/Height 已经是有效值
        pointsX = (16 / cellWidth) + 1;
        pointsY = (16 / cellHeight) + 1;
        pointsZ = (16 / cellWidth) + 1; // 假设 X/Z 对称

        strideY = pointsX;
        strideZ = pointsX * pointsY;
        totalPoints = strideZ * pointsZ;

        // 计算批处理大小
        sectionsPerBatch = workGroupSize / totalPoints;
        if (sectionsPerBatch < 1)
          sectionsPerBatch = 1;
      }

      /**
       * @brief 检查配置是否有效
       *
       * Minecraft 约束: cellWidth/Height = noiseSize * 4, 其中 noiseSize ∈ [1,4]
       * 因此有效值为 4, 8, 12, 16
       */
      bool isValid() const
      {
        // 检查 cellWidth: 必须是 4 的倍数，范围 [4, 16]
        auto isValidCellSize = [](uint32_t n)
        {
          return n >= 4 && n <= 16 && (n % 4) == 0;
        };
        if (!isValidCellSize(cellWidth) || !isValidCellSize(cellHeight))
          return false;
        // 检查 16 能被整除 (4,8,16 可以，12 不行但 MC 允许)
        // 注: 当 cellWidth=12 时，16/12 不是整数，需要特殊处理
        // 实际上 MC 中 16 必须能被 cellWidth 整除，所以 12 是不允许的
        // 但数据包理论上允许 noiseSize=3，需要进一步验证
        return true;
      }
    };

    /**
     * @brief NoiseSettings 配置 (来自 Data Pack)
     *
     * 决定 Interpolated 和 CacheAllInCell 缓存的大小。
     * noiseSizeHorizontal/Vertical: 1-4, cellWidth/Height = size * 4
     */
    struct NoiseSettingsConfig
    {
      uint32_t noiseSizeHorizontal = 1; // 1-4, 原版 Overworld = 1
      uint32_t noiseSizeVertical = 2;   // 1-4, 原版 Overworld = 2
      int32_t minY = -64;               // 世界最低 Y
      int32_t height = 384;             // 世界高度

      // === 派生数据 (自动计算) ===
      uint32_t cellWidth() const { return noiseSizeHorizontal * 4; } // 4, 8, 12, 16
      uint32_t cellHeight() const { return noiseSizeVertical * 4; }  // 4, 8, 12, 16
      uint32_t cellCountXZ() const { return 16 / cellWidth(); }      // 4, 2, 1
      uint32_t cellCountY() const { return height / cellHeight(); }  // 变化

      // Interpolated 缓存: 每个 slice 的角点数
      uint32_t interpSliceSize() const
      {
        return (cellCountXZ() + 1) * (cellCountY() + 1);
      }
      // Interpolated 缓存: 总点数 (2 slices)
      uint32_t interpTotalPoints() const { return interpSliceSize() * 2; }

      // CacheAllInCell: 每个 cell 的点数
      uint32_t cellAllPoints() const
      {
        return cellWidth() * cellWidth() * cellHeight();
      }
    };

    /**
     * @brief IR 编译配置
     */
    struct IRCompilerConfig
    {
      // === 采样配置 ===
      DensitySamplingConfig sampling;    // 动态采样网格配置
      NoiseSettingsConfig noiseSettings; // NoiseSettings 配置 (决定 3D 缓存大小)

      // === 编译选项 ===
      bool emitDebugComments = true; // 生成调试注释
      bool optimizeConstants = true; // 常量折叠优化
      bool inlineNoise = false;      // 内联噪声函数（目前暂不支持）
      // [已废弃] useTwoPhaseDispatch - 现在始终使用两阶段模式

      // === 缓存控制选项 ===
      bool disableCache2D = false;           // 禁用 Cache2D SSBO 读取，改为直接计算 (用于简单测试执行器)
      bool disableInterpolatedCache = false; // 禁用 Interpolated 缓存 (用于简单测试执行器)

      // === 调试选项 ===
      bool debugOutputInterpCacheRaw = false; // 输出 InterpCache 原始值而非最终 density (调试用)

      // === 群系计算配置 (已廢棄，移至 Phase 1.5 BiomeGpuExecutor) ===
      bool enableBiomeOutput = false;       // [已廢棄] Phase 2 不再處理群系
      uint32_t bvhBindingIndex = 5;         // [已廢棄]
      uint32_t biomeOutputBindingIndex = 8; // [已廢棄]
      uint32_t bvhStackSize = 32;           // [已廢棄]

      // === Aquifer/OreVein 噪声输出配置 ===
      bool enableAquiferNoiseOutput = true; // 是否输出 Aquifer 噪声 (用于 Phase 3)
      bool enableOreVeinNoiseOutput = true; // 是否输出 OreVein 噪声 (用于 Phase 3)
      uint32_t aquiferNoiseBinding = 10;    // Aquifer 噪声 SSBO binding (set = 0)
      uint32_t oreVeinNoiseBinding = 11;    // OreVein 噪声 SSBO binding (set = 0)

      // === Phase 2 多通道輸出配置 (veinToggle/veinRidged) ===
      // 當啟用時，Phase 2 會同時輸出 density, veinToggle, veinRidged 三個 per-block 通道
      // Phase 3 直接讀取 per-block 值
      bool enableVeinOutputChannels = false;              // 是否啟用 vein 多通道輸出
      const generator::DensityIR *veinToggleIR = nullptr; // veinToggle IR (IRType::VeinToggle)
      const generator::DensityIR *veinRidgedIR = nullptr; // veinRidged IR (IRType::VeinRidged)
    };

    // ============================================================================
    // Cache2D 扩展布局信息
    // ============================================================================

    /**
     * @brief Cache2D 扩展布局信息
     *
     * 描述 GPU Cache2D 池的内存布局,支持固定噪声 (12 种) 和自定义噪声 (N 种)。
     * 固定噪声包含:
     *   - 标准 Overworld 噪声 (0-7): temperature, humidity, continentalness, erosion, ridges, shift_x, shift_z, offset
     *   - Large Biomes 噪声 (8-11): temperature_large, humidity_large, continentalness_large, erosion_large
     *
     * 内存布局: [Slot 0][Slot 1]...[Slot M]
     * 每个 Slot: [固定 11×25 floats][自定义 N×25 floats]
     */
    struct Cache2DExtendedLayout
    {
      static constexpr uint32_t STANDARD_NOISE_COUNT = 7;                     // 标准 Overworld 噪声数量
      static constexpr uint32_t LARGE_BIOMES_NOISE_COUNT = 4;                 // Large Biomes 噪声数量
      static constexpr uint32_t FIXED_NOISE_COUNT = 11;                       // 总内置噪声数量 (7 + 4)
      static constexpr uint32_t POINTS_2D = 25;                               // 5×5 采样点
      static constexpr uint32_t FIXED_STRIDE = FIXED_NOISE_COUNT * POINTS_2D; // = 275

      uint32_t customNoiseCount = 0;      // 自定义噪声数量 (编译时确定)
      uint32_t customStride = 0;          // customNoiseCount × 25
      uint32_t slotStride = FIXED_STRIDE; // (8 + N) × 25 = 每 slot 的 float 数量

      /// 根据自定义噪声数量计算布局
      void recalculate()
      {
        customStride = customNoiseCount * POINTS_2D;
        slotStride = FIXED_STRIDE + customStride;
      }

      /// 获取每个 slot 的总 float 数量
      uint32_t getTotalFloatsPerSlot() const
      {
        return slotStride;
      }

      /// 获取已知噪声在 slot 内的偏移 (floats)
      uint32_t getFixedOffset(uint32_t noiseIdx) const
      {
        return noiseIdx * POINTS_2D;
      }

      /// 获取自定义噪声在 slot 内的偏移 (floats)
      uint32_t getCustomOffset(uint32_t customIdx) const
      {
        return FIXED_STRIDE + customIdx * POINTS_2D;
      }
    };

    // ============================================================================
    // Interpolated (3D) 缓存布局
    // ============================================================================

    /**
     * @brief Interpolated 缓存布局信息
     *
     * Interpolated 缓存预计算角点值，运行时进行三线性插值。
     *
     * Java 版布局 (NoiseInterpolator):
     * - slice0/slice1: 双缓冲，代表 X 方向的相邻两个 cell 边界
     * - slice[z][y]: Z 是第一维索引，Y 是第二维索引
     * - 逐 X 列遍历，每次只需当前 X 边界和下一个 X 边界的数据
     *
     * GPU 版布局 (一次性预计算整个 Chunk):
     * - 需要预计算所有 (cellCountX + 1) 个 X 边界的角点
     * - 布局: [nodeIdx * totalPoints + sliceX * sliceSize + z * (cellCountY + 1) + y]
     *   - sliceX: X 方向的 cell 边界索引 (0 到 cellCountX)
     *   - sliceSize: (cellCountZ + 1) * (cellCountY + 1) 每个 X slice 的角点数
     *   - z: Z 方向的 cell 边界索引 (0 到 cellCountZ)
     *   - y: Y 方向的 cell 边界索引 (0 到 cellCountY)
     *
     * 注意: cellCountX == cellCountZ == cellCountXZ (X/Z 方向 cell 数相同)
     */
    struct InterpolatedCacheLayout
    {
      uint32_t cellCountXZ = 4; // 16 / cellWidth (原版 Overworld = 4, X 和 Z 方向相同)
      uint32_t cellCountY = 48; // 完整高度的 cell 数量 (仅供参考，实际使用 activeCellCountY)
      uint32_t cellWidth = 4;   // 单元格宽度
      uint32_t cellHeight = 8;  // 单元格高度

      // === 动态 Y 区间参数 ===
      uint32_t minCellY = 0;         // 有效 Y 区间的最小 cell 索引 (由 sectionMask 计算)
      uint32_t activeCellCountY = 0; // 有效 Y 区间的 cell 数量 (maxCellY - minCellY + 1)

      // === 计算后的布局参数 ===
      uint32_t sliceSize = 0;       // (cellCountXZ + 1) * (activeCellCountY + 1) - 单个 X slice 的角点数
      uint32_t totalSlices = 0;     // cellCountXZ + 1 - X 方向的 slice 数量
      uint32_t totalPoints = 0;     // sliceSize * totalSlices - 每个节点的总角点数
      uint32_t interpNodeCount = 0; // IR 中 Interpolated 节点的数量

      /// 从 NoiseSettings 重新计算布局 (使用完整 Y 区间)
      void recalculate(const NoiseSettingsConfig &ns)
      {
        cellCountXZ = ns.cellCountXZ();
        cellCountY = ns.cellCountY();
        cellWidth = ns.cellWidth();
        cellHeight = ns.cellHeight();
        // 默认使用完整 Y 区间
        minCellY = 0;
        activeCellCountY = cellCountY;
        recalculateSliceSize();
      }

      /// 为指定的 Section 区间重新计算布局
      /// @param minSectionIdx 最小 Section 索引 (0-based, 0 = Y -64)
      /// @param maxSectionIdx 最大 Section 索引 (包含)
      void recalculateForSectionRange(uint32_t minSectionIdx, uint32_t maxSectionIdx)
      {
        // Section Y = minWorldY + sectionIdx * 16
        // Cell Y 边界索引 = (Y - minWorldY) / cellHeight
        // 对于 Section minSectionIdx: minCellY = minSectionIdx * 16 / cellHeight
        // 对于 Section maxSectionIdx: maxCellY = (maxSectionIdx + 1) * 16 / cellHeight
        minCellY = minSectionIdx * 16 / cellHeight;
        uint32_t maxCellY = (maxSectionIdx + 1) * 16 / cellHeight;
        activeCellCountY = maxCellY - minCellY; // 不包含边界，边界有 +1 个角点
        recalculateSliceSize();
      }

      /// 从 sectionMask 位图重新计算布局
      /// @param sectionMask Section 位图 (bit i = Section i 需要计算)
      void recalculateForSectionMask(uint32_t sectionMask)
      {
        if (sectionMask == 0)
        {
          minCellY = 0;
          activeCellCountY = 0;
          sliceSize = 0;
          totalPoints = 0;
          return;
        }
        // 找到最低和最高的 set bit
        uint32_t minSection = 0, maxSection = 0;
        for (uint32_t i = 0; i < 32; i++)
        {
          if (sectionMask & (1u << i))
          {
            minSection = i;
            break;
          }
        }
        for (int i = 31; i >= 0; i--)
        {
          if (sectionMask & (1u << i))
          {
            maxSection = static_cast<uint32_t>(i);
            break;
          }
        }
        recalculateForSectionRange(minSection, maxSection);
      }

      /// 重新计算 sliceSize 和 totalPoints (基于当前 activeCellCountY)
      void recalculateSliceSize()
      {
        // 每个 X slice: (cellCountZ + 1) × (activeCellCountY + 1) 个角点
        sliceSize = (cellCountXZ + 1) * (activeCellCountY + 1);
        totalSlices = cellCountXZ + 1;
        totalPoints = sliceSize * totalSlices;
      }

      /// 获取角点在 slice 内的索引 (z, y -> index)
      /// @param cz Z 方向的 cell 边界索引 (0 到 cellCountXZ)
      /// @param cy Y 方向的 cell 边界索引 (相对于 minCellY，0 到 activeCellCountY)
      uint32_t getCornerIndexInSlice(uint32_t cz, uint32_t cy) const
      {
        return cz * (activeCellCountY + 1) + cy;
      }

      /// 获取角点的完整索引 (sliceX, z, y -> index)
      /// @param sliceX X 方向的 slice 索引 (0 到 cellCountXZ)
      /// @param cz Z 方向的 cell 边界索引 (0 到 cellCountXZ)
      /// @param cy Y 方向的 cell 边界索引 (相对于 minCellY，0 到 activeCellCountY)
      uint32_t getCornerIndex(uint32_t sliceX, uint32_t cz, uint32_t cy) const
      {
        return sliceX * sliceSize + getCornerIndexInSlice(cz, cy);
      }

      /// 每个 Interpolated 节点的总 float 数量
      uint32_t getFloatsPerNode() const { return totalPoints; }
    };

    // ============================================================================
    // CacheAllInCell (3D) 缓存布局
    // ============================================================================

    /**
     * @brief CacheAllInCell 缓存布局信息
     *
     * CacheAllInCell 预计算一个 cell 内的所有点。
     *
     * 布局: cellWidth × cellWidth × cellHeight 个点
     * 索引计算: idx = x * (cellWidth * cellHeight) + z * cellHeight + y
     */
    struct CacheAllInCellLayout
    {
      uint32_t cellWidth = 4;         // 原版 Overworld = 4
      uint32_t cellHeight = 8;        // 原版 Overworld = 8
      uint32_t pointsPerCell = 0;     // cellWidth × cellWidth × cellHeight
      uint32_t cacheAllNodeCount = 0; // IR 中 CacheAllInCell 节点的数量

      /// 从 NoiseSettings 重新计算布局
      void recalculate(const NoiseSettingsConfig &ns)
      {
        cellWidth = ns.cellWidth();
        cellHeight = ns.cellHeight();
        pointsPerCell = cellWidth * cellWidth * cellHeight;
      }

      /// 获取 cell 内的点索引
      uint32_t getPointIndex(uint32_t x, uint32_t y, uint32_t z) const
      {
        return x * (cellWidth * cellHeight) + z * cellHeight + y;
      }

      /// 每个 CacheAllInCell 节点的总 float 数量
      uint32_t getFloatsPerNode() const { return pointsPerCell; }
    };

    // ============================================================================
    // Climate (群系参数) 配置
    // ============================================================================

    /**
     * @brief Climate 参数索引 (对应 Climate.Sampler 的 6 个参数)
     */
    enum class ClimateParam : uint32_t
    {
      TEMPERATURE = 0,     // 温度
      HUMIDITY = 1,        // 湿度 (vegetation)
      CONTINENTALNESS = 2, // 大陆度
      EROSION = 3,         // 侵蚀度
      DEPTH = 4,           // 深度
      WEIRDNESS = 5,       // 山脊度 (ridges)
      COUNT = 6
    };

    /**
     * @brief 单个 Climate 参数的缓存信息
     */
    struct ClimateParamInfo
    {
      ClimateParam param;
      bool usesCache2D = false; // 是否使用 2D 缓存 (flatCache)
      uint32_t cache2DSlot = 0; // 在 cache2d SSBO 中的槽位 (如果使用缓存)
      bool is2DOnly = true;     // 是否只依赖 (x, z)，不依赖 y
      uint32_t irNodeIndex = 0; // 对应的 IR 节点索引 (如果不使用缓存)
    };

    /**
     * @brief Climate 计算配置
     *
     * 描述 6 个 Climate 参数的来源和缓存使用情况。
     */
    struct ClimateConfig
    {
      ClimateParamInfo params[6];
      bool hasClimateIR = false; // 是否有 Climate IR 数据

      /// 检查是否所有参数都使用缓存 (最优情况)
      bool allUseCache() const
      {
        for (int i = 0; i < 6; i++)
        {
          if (!params[i].usesCache2D)
            return false;
        }
        return true;
      }
    };

    /**
     * @brief 群系计算输出配置
     */
    struct BiomeOutputConfig
    {
      bool enabled = false;       // 是否输出群系 ID
      uint32_t outputBinding = 8; // biome 输出 SSBO binding
      uint32_t bvhBinding = 9;    // BVH 数据 SSBO binding
      uint32_t bvhStackSize = 32; // BVH 搜索栈大小
    };

    // ============================================================================
    // Aquifer/OreVein 噪声输出配置 (Phase 2 新增)
    // ============================================================================

    /**
     * @brief Aquifer 噪声参数索引
     *
     * Aquifer 系统需要 6 个噪声参数:
     * - erosion, depth: 2D 缓存可用 (Cache2D)
     * - barrierNoise, floodednessNoise, fluidLevelSpreadNoise, lavaNoise: 需要 3D 计算
     */
    enum class AquiferNoiseType : uint32_t
    {
      BARRIER = 0,      // barrierNoise - 3D
      FLOODEDNESS = 1,  // fluidLevelFloodednessNoise - 3D
      FLUID_SPREAD = 2, // fluidLevelSpreadNoise - 3D (特殊坐标)
      LAVA = 3,         // lavaNoise - 3D (特殊坐标)
      COUNT = 4         // 只有 4 个需要 3D 计算
    };

    /**
     * @brief OreVein 噪声参数索引
     */
    enum class OreVeinNoiseType : uint32_t
    {
      VEIN_TOGGLE = 0, // veinToggle
      VEIN_RIDGED = 1, // veinRidged
      VEIN_GAP = 2,    // veinGap
      COUNT = 3
    };

    /**
     * @brief Aquifer/OreVein 噪声输出配置
     *
     * Phase 2 计算完密度后，额外输出 Aquifer 和 OreVein 所需的噪声值
     * 供 Phase 3 (方块生成) 使用
     */
    struct AquiferOreVeinNoiseConfig
    {
      // 功能开关
      bool enableAquiferNoise = true; // 是否计算 Aquifer 噪声
      bool enableOreVeinNoise = true; // 是否计算 OreVein 噪声

      // SSBO binding 索引 (set = 0)
      uint32_t aquiferNoiseBinding = 9;  // Aquifer 噪声输出 SSBO
      uint32_t oreVeinNoiseBinding = 10; // OreVein 噪声输出 SSBO

      // IR 节点索引 (编译时确定，-1 表示未找到)
      int32_t barrierNoiseIRIndex = -1;
      int32_t floodednessNoiseIRIndex = -1;
      int32_t fluidSpreadNoiseIRIndex = -1;
      int32_t lavaNoiseIRIndex = -1;
      int32_t veinToggleIRIndex = -1;
      int32_t veinRidgedIRIndex = -1;
      int32_t veinGapIRIndex = -1;

      // 输出布局: 每 Section 的 float 数量
      // Aquifer: 4 个噪声 × totalPoints
      // OreVein: 3 个噪声 × totalPoints
      uint32_t aquiferFloatsPerSection = 0; // 4 * totalPoints
      uint32_t oreVeinFloatsPerSection = 0; // 3 * totalPoints

      void recalculate(uint32_t totalPoints)
      {
        aquiferFloatsPerSection = static_cast<uint32_t>(AquiferNoiseType::COUNT) * totalPoints;
        oreVeinFloatsPerSection = static_cast<uint32_t>(OreVeinNoiseType::COUNT) * totalPoints;
      }
    };

    // ============================================================================
    // 编译结果
    // ============================================================================

    /**
     * @brief IR 编译结果
     */
    struct IRCompileResult
    {
      bool success = false;             // 是否成功
      std::string glslCode;             // 生成的 GLSL 代码 (Phase 2: 密度计算)
      std::string phase1GlslCode;       // Phase 1 GLSL 代码 (2D 缓存预计算)
      std::string phase1InterpGlslCode; // Phase 1 Interpolated GLSL (3D 角点预计算)
      std::string errorMessage;         // 错误信息

      // 资源需求
      uint32_t noiseBindingCount = 0;     // 需要的噪声 binding 数量
      uint32_t splineDataSize = 0;        // 需要的 Spline 数据大小
      bool needsPermutationTable = false; // 是否需要 permutation 表

      // Cache2D 扩展信息 (2D 缓存)
      Cache2DExtendedLayout cache2dLayout; // Cache2D 内存布局
      bool hasCustomCache2d = false;       // 是否有自定义 Cache2D 节点

      // Interpolated 扩展信息 (3D 缓存)
      InterpolatedCacheLayout interpLayout; // Interpolated 内存布局
      bool hasInterpolatedCache = false;    // 是否有 Interpolated 节点

      // CacheAllInCell 扩展信息 (3D 缓存)
      CacheAllInCellLayout cacheAllLayout; // CacheAllInCell 内存布局
      bool hasCacheAllInCell = false;      // 是否有 CacheAllInCell 节点

      // Aquifer/OreVein 噪声输出 (Phase 2 新增)
      AquiferOreVeinNoiseConfig aquiferOreVeinConfig; // Aquifer/OreVein 配置
      bool hasAquiferNoiseOutput = false;             // 是否输出 Aquifer 噪声
      bool hasOreVeinNoiseOutput = false;             // 是否输出 OreVein 噪声

      // Climate 计算信息
      ClimateConfig climateConfig; // Climate 参数配置
      bool hasBiomeOutput = false; // 是否生成群系输出代码

      // 统计信息
      uint32_t nodeCount = 0;    // 处理的节点数量
      uint32_t tempVarCount = 0; // 生成的临时变量数量
    };

    // ============================================================================
    // 编译器主类
    // ============================================================================

    /**
     * @brief DensityIR → GLSL 编译器
     *
     * 使用方法：
     * 1. 创建编译器实例
     * 2. 调用 compile() 传入 DensityIR
     * 3. 获取生成的 GLSL 代码
     *
     * 扩展方法：
     * 使用 NodeGeneratorRegistry 注册自定义节点生成器
     * 使用 GLSLLibraryExtension 注入自定义 GLSL 库
     */
    /**
     * @brief Y-invariant 缓存节点信息
     *
     * 用于跟踪 FlatCache/Cache2D 节点，这些节点的子树只依赖 (x,z) 而不依赖 y。
     *
     * 两阶段 dispatch 架构:
     * - Phase 1: 每 Column 一个 WorkGroup，计算所有 Cache2D 并写入 SSBO
     * - Phase 2: 每 Section 一个 WorkGroup，从 SSBO 读取 Cache2D，计算密度
     *
     * SSBO 布局: [Slot][NoiseType][Point2D]
     * - 已知类型 (0-6): VE 阶段上传，或 Phase 1 计算
     * - 自定义类型 (7+): Phase 1 计算
     */
    struct Cache2DNodeInfo
    {
      uint32_t nodeIndex;                     // 节点在 IR 中的索引
      generator::IRNodeType cacheType;        // FlatCache 或 Cache2D
      generator::NoiseTypeHint noiseTypeHint; // 0-6 = 已知类型, 255 = 自定义类型

      // 传统模式: 共享内存槽位 (仅 UNKNOWN 类型需要)
      uint32_t sharedMemSlot; // 0xFFFFFFFF 表示不需要

      // 两阶段模式: 自定义槽位索引
      uint32_t customSlotIndex; // 在自定义区域的槽位索引 (0, 1, 2...)

      /// 是否为已知的标准 2D 噪声
      bool isKnownType() const
      {
        return noiseTypeHint != generator::NoiseTypeHint::UNKNOWN;
      }

      /// 获取在 SSBO 中的噪声索引 (用于访问)
      /// 已知类型: 0-6, 自定义类型: 11 + customSlotIndex
      uint32_t getSSBONoiseIndex() const
      {
        if (isKnownType())
        {
          return static_cast<uint32_t>(noiseTypeHint);
        }
        return Cache2DExtendedLayout::FIXED_NOISE_COUNT + customSlotIndex;
      }
    };

    /**
     * @brief IR 来源标识
     *
     * 用于标识缓存节点来自哪个 IR，支持跨 IR 缓存查找。
     */
    enum class IRSource : uint8_t
    {
      Main = 0,      ///< 主 density IR (finalDensity)
      Aquifer0 = 1,  ///< Aquifer barrier noise
      Aquifer1 = 2,  ///< Aquifer floodedness noise
      Aquifer2 = 3,  ///< Aquifer fluidSpread noise
      Aquifer3 = 4,  ///< Aquifer lava noise
      OreVein0 = 5,  ///< OreVein veinToggle
      OreVein1 = 6,  ///< OreVein veinRidged
      OreVein2 = 7,  ///< OreVein veinGap
      Climate0 = 8,  ///< Climate temperature (通常使用 Cache2D)
      Climate1 = 9,  ///< Climate humidity (通常使用 Cache2D)
      Climate2 = 10, ///< Climate continentalness (通常使用 Cache2D)
      Climate3 = 11, ///< Climate erosion (通常使用 Cache2D)
      Climate4 = 12, ///< Climate depth (3D, 需要完整 IR)
      Climate5 = 13  ///< Climate weirdness (通常使用 Cache2D)
    };

    /**
     * @brief Interpolated 缓存节点信息
     *
     * 用于跟踪 Interpolated 节点，这些节点预计算角点并进行三线性插值。
     * 支持跨 IR 缓存收集，irSource 标识节点来源。
     */
    struct InterpolatedNodeInfo
    {
      uint32_t nodeIndex;                 ///< 节点在 IR 中的索引
      uint32_t slotIndex;                 ///< 在 Interpolated SSBO 中的槽位索引
      IRSource irSource = IRSource::Main; ///< 节点来源的 IR

      /// 获取在 SSBO 中的偏移 (floats)
      uint32_t getSSBOOffset(const InterpolatedCacheLayout &layout) const
      {
        return slotIndex * layout.getFloatsPerNode();
      }
    };

    /**
     * @brief CacheAllInCell 缓存节点信息
     */
    struct CacheAllInCellNodeInfo
    {
      uint32_t nodeIndex; // 节点在 IR 中的索引
      uint32_t slotIndex; // 在 CacheAllInCell SSBO 中的槽位索引

      /// 获取在 SSBO 中的偏移 (floats)
      uint32_t getSSBOOffset(const CacheAllInCellLayout &layout) const
      {
        return slotIndex * layout.getFloatsPerNode();
      }
    };

    class DensityIRCompiler
    {
    public:
      DensityIRCompiler() = default;
      explicit DensityIRCompiler(const IRCompilerConfig &config) : m_config(config) {}

      /**
       * @brief 编译 DensityIR 到 GLSL (完整 Shader，包含 main)
       * @param ir DensityIR 对象
       * @return 编译结果
       */
      IRCompileResult compile(const generator::DensityIR &ir);

      /**
       * @brief 编译 DensityIR 到可调用的密度函数
       *
       * 生成 `float computeDensity(float x, float y, float z)` 函数，
       * 可以嵌入到其他 Shader 中 (如 VE Shader)。
       *
       * 注意：调用者需要提供噪声数据的 binding 定义。
       * 注意：包含噪声函数库，如果需要编译多个 IR 到同一 shader，
       *       请使用 compileDensityFunctionBody() 并手动添加一次噪声库。
       *
       * @param ir DensityIR 对象
       * @return 编译结果 (glslCode 只包含函数定义，无 main)
       */
      IRCompileResult compileDensityFunction(const generator::DensityIR &ir);

      /**
       * @brief 编译 DensityIR 到可调用的密度函数 (只生成函数体，不包含噪声库)
       *
       * 生成 `float computeDensity(float x, float y, float z)` 函数体，
       * 不包含噪声函数库。适用于需要编译多个 IR 到同一 shader 的场景。
       *
       * 调用者需要：
       * 1. 手动添加一次噪声函数库 (调用 getNoiseLibraryGLSL() 等)
       * 2. 提供噪声数据的 binding 定义
       *
       * @param ir DensityIR 对象
       * @param noiseIndexOffset 噪声索引偏移量，用于多 IR 合并场景。
       *                         IR 内部的本地噪声索引 + 此偏移 = 全局索引
       * @return 编译结果 (glslCode 只包含函数定义，无噪声库)
       */
      IRCompileResult compileDensityFunctionBody(const generator::DensityIR &ir,
                                                 uint32_t noiseIndexOffset = 0);

      /**
       * @brief 编译 IR 的指定子树到密度函数
       *
       * 从指定的节点开始编译子树（而不是从 rootIndex）。
       * 适用于编译 Cache2D 子节点等场景。
       *
       * @param ir DensityIR 对象
       * @param subtreeRootIndex 子树根节点索引 (替代 ir.rootIndex)
       * @param noiseIndexOffset 噪声索引偏移量
       * @return 编译结果
       */
      IRCompileResult compileDensityFunctionBodyFromSubtree(const generator::DensityIR &ir,
                                                            uint32_t subtreeRootIndex,
                                                            uint32_t noiseIndexOffset = 0);

      /**
       * @brief 为 Biome Phase (Phase 1.5) 编译 Depth IR
       *
       * 与 compileDensityFunctionBody 类似，但启用 Biome Phase 模式：
       * - 设置 m_inBiomePhase = true
       * - Cache2D 节点会使用 readCache2DFromPool() 读取
       * - 需要调用者提前通过 setCacheAnalysis() 设置分析结果
       *
       * 生成的函数签名: float computeDepth(int qx, int qy, int qz)
       * 使用 quart 坐标而非 block 坐标。
       *
       * @param ir Depth IR 对象
       * @param noiseIndexOffset 噪声索引偏移量
       * @return 编译结果
       */
      IRCompileResult compileDensityFunctionBodyForBiome(const generator::DensityIR &ir,
                                                         uint32_t noiseIndexOffset = 0);

      /**
       * @brief 设置 Climate IR 数据 (6 个参数)
       *
       * 在调用 compile() 之前设置，用于生成群系计算代码。
       * 如果某个参数使用 Cache2D (如 continentalness, erosion, ridges)，
       * 会自动从缓存读取而不是重新计算。
       *
       * @param climateIRs 6 个 DensityIR 指针 (按 ClimateParam 顺序)
       *                   nullptr 表示该参数使用 Cache2D
       */
      void setClimateIRs(const generator::DensityIR *climateIRs[6]);

      /**
       * @brief 设置全局缓存分析结果
       *
       * 在调用 compile() 之前设置。编译时会使用此分析结果来查找
       * FlatCache/Cache2D/Interpolated/CacheAllInCell 节点对应的 slot。
       *
       * @param cache2dAnalysis Cache2D 分析结果指针 (由调用者管理生命周期)
       * @param cache3dAnalysis Cache3D 分析结果指针 (由调用者管理生命周期)
       * @param irSet 所有 IR 的指针集合 (用于 Phase 1 shader 生成)
       * @param currentIRType 当前正在编译的 IR 类型
       */
      void setCacheAnalysis(const Cache2DAnalysisResult *cache2dAnalysis,
                            const Cache3DAnalysisResult *cache3dAnalysis,
                            const IRSet *irSet,
                            IRType currentIRType);

      /**
       * @brief 设置 Aquifer/OreVein 噪声 IR 数据
       *
       * 在调用 compile() 之前设置，用于生成 Aquifer/OreVein 噪声计算代码。
       * 这些噪声将在 Phase 2 与密度一起计算，供 Phase 3 方块生成使用。
       *
       * @param aquiferIRs 4 个 Aquifer IR 指针 (按 AquiferNoiseType 顺序: barrier, floodedness, fluidSpread, lava)
       *                   nullptr 表示该噪声不计算
       * @param oreVeinIRs 3 个 OreVein IR 指针 (按 OreVeinNoiseType 顺序: veinToggle, veinRidged, veinGap)
       *                   nullptr 表示该噪声不计算
       */
      void setAquiferOreVeinIRs(const generator::DensityIR *aquiferIRs[4],
                                const generator::DensityIR *oreVeinIRs[3]);

      /**
       * @brief 设置 Aquifer/OreVein IR 的噪声偏移量
       *
       * 当使用 SectionGpuExecutor 的合并 IR 模式时，需要设置每个 IR 的噪声偏移量。
       * 这些偏移量用于在编译时将 IR 内部的噪声索引转换为全局索引。
       *
       * @param aquiferOffsets 4 个 Aquifer IR 的噪声偏移量
       * @param oreVeinOffsets 3 个 OreVein IR 的噪声偏移量
       */
      void setAquiferOreVeinNoiseOffsets(const uint32_t aquiferOffsets[4],
                                         const uint32_t oreVeinOffsets[3]);

      /**
       * @brief 设置 Climate (包括 depth) 噪声偏移量
       *
       * @param climateOffsets 6 个 Climate IR 的噪声偏移量 (主要用于 depth, index 4)
       */
      void setClimateNoiseOffsets(const uint32_t climateOffsets[6]);

      /**
       * @brief 获取 Phase 1 Interp 阶段指定 IRType 的噪声偏移量
       *
       * Phase 1 Interp 需要为来自不同 IR 的 Interpolated 节点设置正确的噪声偏移。
       * 这个方法根据 IRType 返回 Section 阶段合并数据中的噪声偏移量。
       *
       * @param irType IR 类型
       * @return 噪声偏移量 (Section 阶段合并数据中的索引)
       */
      uint32_t getPhase1InterpNoiseOffset(IRType irType) const;

      /**
       * @brief 获取/设置配置
       */
      const IRCompilerConfig &getConfig() const { return m_config; }
      void setConfig(const IRCompilerConfig &config) { m_config = config; }

      /**
       * @brief 获取节点数量
       */
      uint32_t getNodeCount() const
      {
        return m_currentIR ? static_cast<uint32_t>(m_currentIR->nodes.size()) : 0;
      }

      /**
       * @brief 获取节点
       */
      const generator::IRNode &getNode(uint32_t idx) const
      {
        return m_currentIR->nodes[idx];
      }

      // 友元声明：允许 CodeGenContext 访问私有成员
      friend class CodeGenContext;

    private:
      IRCompilerConfig m_config;

      // 编译状态
      std::stringstream m_code;                               // 当前生成的代码
      uint32_t m_tempVarCounter = 0;                          // 临时变量计数器
      std::unordered_map<uint32_t, std::string> m_nodeVarMap; // 节点 -> 变量名映射
      const generator::DensityIR *m_currentIR = nullptr;
      const generator::DensityIR *m_mainIR = nullptr; // 保存主 IR 引用（用于多 IR 处理）

      // === 全局缓存分析结果 (由 IRCacheAnalyzer 提供) ===
      const Cache2DAnalysisResult *m_cache2dAnalysis = nullptr;
      const Cache3DAnalysisResult *m_cache3dAnalysis = nullptr;
      const IRSet *m_irSet = nullptr; // 所有 IR 的指针集合
      IRType m_currentIRType = IRType::FinalDensity;

      // === 缓存布局 (从分析结果初始化) ===
      Cache2DExtendedLayout m_cache2dLayout;  // Cache2D SSBO 布局
      InterpolatedCacheLayout m_interpLayout; // Interpolated SSBO 布局
      CacheAllInCellLayout m_cacheAllLayout;  // CacheAllInCell SSBO 布局

      // === Climate IR 数据 ===
      const generator::DensityIR *m_climateIRs[6] = {nullptr}; // 6 个 climate 参数的 IR
      ClimateConfig m_climateConfig;                           // Climate 配置

      // === Aquifer/OreVein 噪声 IR 数据 ===
      // 4 个 Aquifer 噪声 IR: barrier(0), floodedness(1), fluidSpread(2), lava(3)
      const generator::DensityIR *m_aquiferNoiseIRs[4] = {nullptr};
      // 3 个 OreVein 噪声 IR: veinToggle(0), veinRidged(1), veinGap(2)
      const generator::DensityIR *m_oreVeinNoiseIRs[3] = {nullptr};
      // 噪声偏移量 (用于将 IR 内部索引转换为全局索引)
      uint32_t m_aquiferNoiseOffsets[4] = {0};
      uint32_t m_oreVeinNoiseOffsets[3] = {0};
      uint32_t m_climateNoiseOffsets[6] = {0}; // Climate 噪声偏移 (主要用于 depth, index 4)

      // === Aquifer/OreVein 噪声输出状态 ===
      AquiferOreVeinNoiseConfig m_aquiferOreVeinConfig; // Aquifer/OreVein 配置

      // === 编译阶段状态 ===
      bool m_inPhase2 = false;       // 当前是否在 Phase 2 (密度计算阶段)
      bool m_inPhase1Interp = false; // 当前是否在 Phase 1 Interp (3D 角点预计算阶段)
      bool m_inBiomePhase = false;   // 当前是否在 Phase 1.5 Biome (群系计算阶段)

      // Beardifier 状态
      bool m_hasBeardifier = false; // IR 中是否包含 Beardifier 节点

      // === 噪声索引偏移 ===
      // 当编译多个 IR 到同一 shader 时，每个 IR 的噪声数据被追加到合并 buffer 中。
      // 此偏移量用于将 IR 内部的本地噪声索引转换为全局索引。
      uint32_t m_noiseIndexOffset = 0;

      // 两阶段编译输出
      std::string m_phase1Code;       // Phase 1 Shader 代码 (2D 缓存预计算)
      std::string m_phase1InterpCode; // Phase 1 Interpolated Shader 代码 (3D 角点预计算)

      // 代码生成
      void emitHeader();
      void emitBindings();
      std::string emitBindingsPhase1();       // Phase 1 Cache2D 专用 bindings (返回字符串)
      std::string emitBindingsPhase1Interp(); // Phase 1 Interp 专用 bindings (返回字符串)
      void emitBindingsPhase2();              // Phase 2 专用 bindings
      void emitNoiseLibrary();
      bool needsNoiseLibrary() const;       // 检查 IR 是否需要噪声库
      std::string emitMainFunctionPhase1(); // Phase 1 main 函数 (返回字符串)
      void emitMainFunctionPhase2();        // Phase 2 main 函数
      void emitFooter();

      // 两阶段编译
      void compilePhase1Shader();       // 编译 Phase 1 Shader (2D 缓存)
      void compilePhase1InterpShader(); // 编译 Phase 1 Interpolated Shader (3D 角点)
      void compilePhase2Shader();       // 编译 Phase 2 Shader (密度计算)

      // 3D 缓存代码生成辅助
      std::string emitInterpTrilinearLookup(const InterpolatedNodeInfo &info); // 从 InterpCache 直接读取 (采样点对齐)
      std::string emitCacheAllLookup(const CacheAllInCellNodeInfo &info);      // 生成 CacheAllInCell 查找代码

      // IR 来源辅助函数
      IRSource getCurrentIRSource() const;                               // 获取当前 IR 的来源标识
      const generator::DensityIR *getIRForSource(IRSource source) const; // 根据来源获取 IR 指针
      const generator::DensityIR *getIRForIRType(IRType irType) const;   // 根据 IRType 获取 IR 指针

      // 注意: Climate 和 Biome 代码生成已移至獨立的 Phase 1.5 BiomeGpuExecutor

      /**
       * @brief 访问并编译一个节点
       * @param nodeIdx 节点索引
       * @return 该节点结果的变量名 (如 "v3")
       */
      std::string visitNode(uint32_t nodeIdx);

      // 各类型节点的访问者
      std::string visitConstant(const generator::IRNode &node);
      std::string visitYClampedGradient(const generator::IRNode &node);
      std::string visitUnaryOp(const generator::IRNode &node);
      std::string visitBinaryOp(const generator::IRNode &node);
      std::string visitClamp(const generator::IRNode &node);
      std::string visitNoise(const generator::IRNode &node);
      std::string visitRangeChoice(const generator::IRNode &node);
      std::string visitSpline(const generator::IRNode &node);
      std::string visitCache(const generator::IRNode &node);

      // 新增访问者
      std::string visitBlendAlpha(const generator::IRNode &node);
      std::string visitBlendOffset(const generator::IRNode &node);
      std::string visitShift(const generator::IRNode &node);
      std::string visitWeirdScaled(const generator::IRNode &node);
      std::string visitEndIsland(const generator::IRNode &node);
      std::string visitReference(const generator::IRNode &node);
      std::string visitBlendDensity(const generator::IRNode &node);
      std::string visitBeardifier(const generator::IRNode &node);                       // Beardifier 支持
      std::string visitFindTopSurface(const generator::IRNode &node, uint32_t nodeIdx); // 表面搜索 (MC 1.21.11+)

      // 辅助方法
      std::string newTempVar();
      void emit(const std::string &line);
      void emitComment(const std::string &comment);
      std::string nodeTypeToString(generator::IRNodeType type);
    };

    // ============================================================================
    // 辅助函数
    // ============================================================================

    /**
     * @brief 获取噪声数据访问函数 GLSL 代码
     * 包含 getPerlinNoiseDef, getNormalNoiseDef, getOctavePerm, getOctaveData 等
     * 这些函数用于从 uNoiseData SSBO 读取数据
     * 调用者需要先定义 uNoiseData SSBO
     */
    std::string getNoiseAccessFunctionsGLSL();

    /**
     * @brief 获取噪声公共库 GLSL 代码
     * 包含 hash, grad, lerp, perlinNoise 等基础函数
     * 依赖于 getNoiseAccessFunctionsGLSL() 中定义的函数
     */
    std::string getNoiseLibraryGLSL();

    /**
     * @brief 获取 BlendedNoise 专用采样函数 GLSL 代码
     * 依赖于 uBlendedNoise SSBO，只在有 BlendedNoise 节点时添加
     */
    std::string getBlendedNoiseLibraryGLSL();

    /**
     * @brief 获取 EndIsland 专用函数 GLSL 代码
     * 包含 SimplexNoise2D 和 getEndIslandHeight
     * 依赖于 uEndIsland SSBO，只在有 EndIsland 节点时添加
     */
    std::string getEndIslandLibraryGLSL();

    /**
     * @brief 获取 PerlinSimplexNoise 专用函数 GLSL 代码
     * 包含多八度 2D Simplex Noise
     * 依赖于 uPerlinSimplex SSBO，只在有 PerlinSimplexNoise 节点时添加
     */
    std::string getPerlinSimplexNoiseLibraryGLSL();

    /**
     * @brief 获取 Beardifier 专用函数 GLSL 代码
     * 实现结构地形平滑算法 (Gaussian 衰减)
     * 依赖于 uBeardifier SSBO，只在有 Beardifier 节点时添加
     */
    std::string getBeardifierLibraryGLSL();

    /**
     * @brief 生成 Perlin 噪声查找的 GLSL 代码
     * 使用 SSBO 中的 permutation 表
     */
    std::string getPerlinNoiseGLSL();

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
