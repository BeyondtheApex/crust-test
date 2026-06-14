/**
 * @file SectionBatchSSBO.h
 * @brief GPU SSBO 布局定义 (Section 批处理)
 *
 * =============================================================================
 * GPU Buffer 绑定策略
 * =============================================================================
 *
 * Binding 0: Section 批次输入 (SectionBatchInputSSBO)
 * Binding 1: Column 共享数据 (ColumnSharedDataSSBO)
 * Binding 2: Section 输出 (SectionOutputSSBO)
 * Binding 3: Beardifier 数据 (可选, 仅结构变体)
 * Binding 4: Biome 查找表 (MultiNoise 参数)
 * Binding 5: 噪声参数 (DensityFunction IR)
 *
 * =============================================================================
 * 两阶段着色器变体
 * =============================================================================
 *
 * 1. **Normal Variant** (无 Beardifier):
 *    - 使用 Binding 0-2, 4-5
 *    - 密度计算: finalDensity = baseDensity
 *
 * 2. **Structure Variant** (有 Beardifier):
 *    - 使用 Binding 0-5
 *    - 密度计算: finalDensity = baseDensity + beardifierContribution
 *
 * 使用 Specialization Constant 选择变体:
 * ```glsl
 * layout(constant_id = 0) const bool HAS_BEARDIFIER = false;
 * ```
 *
 * =============================================================================
 */

#ifndef CRUST_SECTION_BATCH_SSBO_H
#define CRUST_SECTION_BATCH_SSBO_H

#include "SectionBatchQueue.h"
#include <cstdint>
#include <cstring>

namespace crust
{
  namespace gpu
  {

    // =============================================================================
    // GPU Buffer 绑定索引
    // =============================================================================

    namespace SectionBufferBinding
    {
      constexpr uint32_t BATCH_INPUT = 0;    ///< Section 批次输入
      constexpr uint32_t COLUMN_SHARED = 1;  ///< Column 共享数据 (VE + Climate2D)
      constexpr uint32_t SECTION_OUTPUT = 2; ///< Section 输出 (blocks + biomes)
      constexpr uint32_t BEARDIFIER = 3;     ///< Beardifier 数据 (可选)
      constexpr uint32_t BIOME_LOOKUP = 4;   ///< Biome 查找表
      constexpr uint32_t NOISE_PARAMS = 5;   ///< 噪声参数
    }

    namespace SectionBatchABI
    {
      constexpr uint32_t BLOCKS_PER_OUTPUT_SECTION = static_cast<uint32_t>(BLOCKS_PER_SECTION);
      constexpr uint32_t BIOME_SAMPLES_PER_OUTPUT_SECTION = 64;
      constexpr uint32_t BIOME_PALETTE_CAPACITY = 16;
      constexpr uint32_t SECTION_OUTPUT_RESERVED_BYTES = 31;
    }

    static_assert(SectionBatchABI::BLOCKS_PER_OUTPUT_SECTION ==
                      static_cast<uint32_t>(SectionColumnABI::BLOCKS_PER_SECTION),
                  "Section output block array must match the fixed section ABI");
    static_assert(SectionBatchABI::BIOME_SAMPLES_PER_OUTPUT_SECTION == 64,
                  "current biome output ABI stores one 4x4x4 quart grid per section");

    // =============================================================================
    // Binding 0: Section 批次输入
    // =============================================================================

    /**
     * @struct GpuSectionTask
     * @brief GPU 端单个 Section 任务描述 (16 bytes)
     *
     * 从 SectionTaskEntry 转换而来，添加世界坐标
     */
    struct alignas(16) GpuSectionTask
    {
      int32_t worldX;      ///< Section 世界 X (方块坐标)
      int32_t worldY;      ///< Section 世界 Y (方块坐标)
      int32_t worldZ;      ///< Section 世界 Z (方块坐标)
      uint32_t packedInfo; ///< 打包信息 (见下方)

      // packedInfo 位布局:
      // [0:2]   taskType (3 bits)
      // [3:4]   aquiferMode (2 bits)
      // [5:6]   oreVeinFlags (2 bits)
      // [7:7]   hasBeardifier (1 bit)
      // [8:15]  beardifierIndex (8 bits)
      // [16:23] columnIndex (8 bits) - 在 ColumnSharedData 中的索引
      // [24:31] outputSlot (8 bits) - 在 SectionOutput 中的槽位

      static uint32_t packInfo(
          SectionTaskType taskType,
          uint8_t aquiferMode,
          uint8_t oreVeinFlags,
          uint8_t beardifierIndex,
          uint8_t columnIndex,
          uint8_t outputSlot)
      {
        return static_cast<uint32_t>(taskType) | (static_cast<uint32_t>(aquiferMode) << 3) | (static_cast<uint32_t>(oreVeinFlags) << 5) | ((beardifierIndex != 0 ? 1u : 0u) << 7) | (static_cast<uint32_t>(beardifierIndex) << 8) | (static_cast<uint32_t>(columnIndex) << 16) | (static_cast<uint32_t>(outputSlot) << 24);
      }

      GpuSectionTask() : worldX(0), worldY(0), worldZ(0), packedInfo(0) {}
    };

    static_assert(sizeof(GpuSectionTask) == 16, "GpuSectionTask must be 16 bytes");

    /**
     * @struct SectionBatchInputSSBO
     * @brief GPU 输入 Buffer 布局 (Binding 0)
     *
     * 变长: Header + GpuSectionTask[]
     */
    struct SectionBatchInputHeader
    {
      uint32_t sectionCount;  ///< 本批次 Section 数量
      uint32_t columnCount;   ///< 本批次 Column 数量
      uint32_t hasBeardifier; ///< 是否有 Beardifier 数据
      uint32_t reserved;

      // 随后是 GpuSectionTask[sectionCount]
    };

    // =============================================================================
    // Binding 1: Column 共享数据
    // =============================================================================

    /**
     * @struct GpuColumnSharedData
     * @brief GPU 端 Column 共享数据 (64 bytes)
     *
     * 包含 VE 结果和 2D 气候噪声
     */
    struct alignas(16) GpuColumnSharedData
    {
      // VE 数据 (16 bytes)
      int32_t surfaceY; ///< 表面 Y
      float erosion;    ///< Erosion
      float depth;      ///< Depth
      uint32_t veFlags; ///< VE 标志

      // Climate 2D (32 bytes)
      float temperature;
      float humidity;
      float continentalness;
      float weirdness;
      float peakValley;
      float reserved1;
      float reserved2;
      float reserved3;

      // 坐标 (16 bytes)
      int32_t chunkX;
      int32_t chunkZ;
      uint32_t sectionMask; ///< 有效 Section 位图
      uint32_t reserved4;

      GpuColumnSharedData()
          : surfaceY(64), erosion(0), depth(0), veFlags(0),
            temperature(0), humidity(0), continentalness(0), weirdness(0), peakValley(0),
            reserved1(0), reserved2(0), reserved3(0),
            chunkX(0), chunkZ(0), sectionMask(0), reserved4(0) {}
    };

    static_assert(sizeof(GpuColumnSharedData) == 64, "GpuColumnSharedData must be 64 bytes");

    // =============================================================================
    // Binding 2: Section 输出
    // =============================================================================

    /**
     * @struct GpuSectionOutput
     * @brief GPU 端 Section 输出 (与 SectionData 兼容)
     *
     * 每个 Section 输出约 12KB:
     * - blocks[SectionBatchABI::BLOCKS_PER_OUTPUT_SECTION]: uint16_t = 8KB
     * - biome_indices[SectionBatchABI::BIOME_SAMPLES_PER_OUTPUT_SECTION]: uint8_t = 64 bytes
     * - biome_palette[SectionBatchABI::BIOME_PALETTE_CAPACITY]: uint16_t = 32 bytes
     * - 其余为 padding/metadata
     */
    struct GpuSectionOutput
    {
      // 方块数据 (GPU 主要输出)
      uint16_t blocks[SectionBatchABI::BLOCKS_PER_OUTPUT_SECTION];

      // Biome 数据 (4×4×4 采样)
      uint8_t biomeIndices[SectionBatchABI::BIOME_SAMPLES_PER_OUTPUT_SECTION];
      uint16_t biomePalette[SectionBatchABI::BIOME_PALETTE_CAPACITY];
      uint8_t biomePaletteSize;  ///< 调色板大小
      uint8_t reserved[SectionBatchABI::SECTION_OUTPUT_RESERVED_BYTES];

      // 状态信息
      uint32_t statusFlags; ///< 完成状态标志
      uint32_t nonAirCount; ///< 非空气方块计数
      uint32_t fluidCount;  ///< 流体方块计数
      uint32_t reserved2;

      GpuSectionOutput() : biomePaletteSize(0), statusFlags(0),
                           nonAirCount(0), fluidCount(0), reserved2(0)
      {
        std::memset(blocks, 0, sizeof(blocks));
        std::memset(biomeIndices, 0, sizeof(biomeIndices));
        std::memset(biomePalette, 0, sizeof(biomePalette));
        std::memset(reserved, 0, sizeof(reserved));
      }
    };

    // 每个 Section 输出的大小
    constexpr size_t GPU_SECTION_OUTPUT_SIZE = sizeof(GpuSectionOutput);

    // =============================================================================
    // Binding 3: Beardifier 数据 (可选)
    // =============================================================================

    /**
     * @struct GpuBeardifierRigid
     * @brief GPU 端 Beardifier Rigid (32 bytes, 与 CPU 端一致)
     */
    struct GpuBeardifierRigid
    {
      int32_t minX, minY, minZ;
      int32_t maxX, maxY, maxZ;
      int32_t groundLevelDelta;
      uint32_t terrainAdjustment; ///< 0=NONE, 1=BURY, 2=BEARD_THIN, 3=BEARD_BOX, 4=ENCAPSULATE
    };

    static_assert(sizeof(GpuBeardifierRigid) == 32, "GpuBeardifierRigid must be 32 bytes");

    /**
     * @struct GpuBeardifierJunction
     * @brief GPU 端 Jigsaw Junction (16 bytes, 对齐)
     */
    struct alignas(16) GpuBeardifierJunction
    {
      int32_t sourceX;
      int32_t sourceGroundY;
      int32_t sourceZ;
      int32_t reserved;
    };

    static_assert(sizeof(GpuBeardifierJunction) == 16, "GpuBeardifierJunction must be 16 bytes");

    /**
     * @struct GpuBeardifierChunk
     * @brief GPU 端单个 Chunk 的 Beardifier 数据
     *
     * 变长结构:
     * Header (16 bytes) + Rigids[] + Junctions[]
     */
    struct GpuBeardifierChunkHeader
    {
      int32_t chunkX;
      int32_t chunkZ;
      uint32_t rigidCount;
      uint32_t junctionCount;
      // 随后是 GpuBeardifierRigid[rigidCount] 和 GpuBeardifierJunction[junctionCount]
    };

    /**
     * @struct GpuBeardifierBufferHeader
     * @brief Beardifier Buffer 总体头
     */
    struct GpuBeardifierBufferHeader
    {
      uint32_t chunkCount;     ///< 包含 Beardifier 的 Chunk 数量
      uint32_t totalRigids;    ///< 总 Rigid 数量
      uint32_t totalJunctions; ///< 总 Junction 数量
      uint32_t reserved;
      // 随后是 chunkOffsets[chunkCount] 和实际数据
    };

    // =============================================================================
    // Shader Specialization Constants
    // =============================================================================

    namespace SectionShaderSpec
    {
      /// 是否有 Beardifier 数据 (Specialization Constant ID = 0)
      constexpr uint32_t SPEC_HAS_BEARDIFIER = 0;

      /// 密度采样 Cell 宽度 (Specialization Constant ID = 1)
      constexpr uint32_t SPEC_CELL_WIDTH = 1;

      /// 密度采样 Cell 高度 (Specialization Constant ID = 2)
      constexpr uint32_t SPEC_CELL_HEIGHT = 2;

      /// Aquifer 模式 (Specialization Constant ID = 3)
      /// 0=disabled, 1=simple, 2=full
      constexpr uint32_t SPEC_AQUIFER_MODE = 3;
    }

    // =============================================================================
    // Workgroup 配置
    // =============================================================================

    namespace SectionWorkgroup
    {
      /// X 方向 workgroup 大小
      constexpr uint32_t SIZE_X = 4;

      /// Y 方向 workgroup 大小
      constexpr uint32_t SIZE_Y = 4;

      /// Z 方向 workgroup 大小
      constexpr uint32_t SIZE_Z = 4;

      /// 每个 workgroup 处理的方块数
      constexpr uint32_t BLOCKS_PER_WORKGROUP = SIZE_X * SIZE_Y * SIZE_Z;

      /// 每个 Section 需要的 workgroup 数量
      constexpr uint32_t WORKGROUPS_PER_SECTION =
          (16 / SIZE_X) * (16 / SIZE_Y) * (16 / SIZE_Z);

      static_assert(WORKGROUPS_PER_SECTION == 64, "16^3 / 4^3 = 64 workgroups");
    }

    // =============================================================================
    // GPU 批处理限制
    // =============================================================================

    namespace SectionBatchLimits
    {
      /// Current backend cap for a GPU batch. This is a storage/allocation ABI,
      /// not a promise that arbitrary larger batches are supported.
      constexpr uint32_t MAX_COLUMNS_PER_BATCH = 256;

      /// Single-batch section capacity for the current fixed 24-section column ABI.
      constexpr uint32_t MAX_SECTIONS_PER_BATCH =
          MAX_COLUMNS_PER_BATCH * static_cast<uint32_t>(SectionColumnABI::SECTIONS_PER_COLUMN);

      /// 单批次最大 Beardifier Rigids
      constexpr uint32_t MAX_RIGIDS_PER_BATCH = 1024;

      /// 单批次最大 Beardifier Junctions
      constexpr uint32_t MAX_JUNCTIONS_PER_BATCH = 2048;

      /// 输出 Buffer 大小 (MAX_SECTIONS_PER_BATCH sections × output size)
      constexpr size_t OUTPUT_BUFFER_SIZE = MAX_SECTIONS_PER_BATCH * GPU_SECTION_OUTPUT_SIZE;
    }

    static_assert(SectionBatchLimits::MAX_SECTIONS_PER_BATCH ==
                      SectionBatchLimits::MAX_COLUMNS_PER_BATCH *
                          static_cast<uint32_t>(SectionColumnABI::SECTIONS_PER_COLUMN),
                  "batch section capacity must track the fixed column ABI");

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_BATCH_SSBO_H
