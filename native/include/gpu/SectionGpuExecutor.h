/**
 * @file SectionGpuExecutor.h
 * @brief GPU Section 生成执行器
 *
 * =============================================================================
 * 设计原理
 * =============================================================================
 *
 * 负责在 GPU 上执行 Section 生成，使用两阶段调度:
 *
 * **Phase 1**: per-Column 计算 Cache2D (2D 噪声缓存)
 * - 每个 Column 一个 WorkGroup (25 线程计算 5×5 网格)
 * - 缓存 continentalness, erosion, weirdness 等 2D 噪声
 *
 * **Phase 2**: per-Section 计算密度 + 群系
 * - 从 Cache2D SSBO 读取预计算的 2D 噪声
 * - 计算 finalDensity 三线性插值
 * - 可选: Climate 参数 → BVH 搜索 → Biome ID
 *
 * =============================================================================
 * 着色器变体 (Specialization Constants)
 * =============================================================================
 *
 * **一份着色器代码，编译时展开不同变体**:
 *
 * | Spec ID | 名称             | 变体说明 |
 * |---------|------------------|----------|
 * | 0       | HAS_BEARDIFIER   | false=Normal, true=WithStruct |
 * | 1       | CELL_WIDTH       | 密度采样 Cell 宽度 |
 * | 2       | CELL_HEIGHT      | 密度采样 Cell 高度 |
 *
 * 当前实现两个变体：
 * - **Normal**: 完整密度计算（与原版一致）
 * - **NormalWithStruct**: 完整密度 + Beardifier 调整
 *
 * **Phase 3**: per-Section 方块生成 (Block Generation)
 * - 三线性插值 Density
 * - Aquifer 判断 (水/岩浆/空气)
 * - OreVein 矿脉生成
 * - 输出: Block SSBO (零拷贝到 SectionData.blocks[])
 *
 * =============================================================================
 */

#ifndef CRUST_SECTION_GPU_EXECUTOR_H
#define CRUST_SECTION_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/SectionBatchQueue.h"
#include "gpu/SectionBatchSSBO.h"
#include "gpu/IRCacheAnalyzer.h"
#include "gpu/ResourceSystem.h"
#include "gpu/GpuCache2DPool.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/block_generator_glsl.h"
#include "gpu/FlatTaskBuilder.h"

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <string>

// 前向声明
class ChunkColumn;
#include <vector>
#include <memory>

namespace crust
{

  // 前向声明
  namespace generator
  {
    class DensityIR;
  }

  namespace gpu
  {

    /**
     * @struct SectionGpuExecutorConfig
     * @brief Section 生成执行器配置
     */
    struct SectionGpuExecutorConfig
    {
      /// 世界最小 Y (方块)
      int32_t minWorldY = -64;

      /// 世界最大 Y (方块)
      int32_t maxWorldY = 320;

      /// 海平面高度
      int32_t seaLevel = 63;

      /// 最大批处理 Section 数量
      int32_t maxBatchSize = 64;

      /// 密度采样 Cell 宽度 (1, 2, 4)
      int32_t densityCellWidth = 4;

      /// 密度采样 Cell 高度 (1, 2, 4, 8)
      int32_t densityCellHeight = 8;

      /// Biome 采样步长 (1, 2, 4)
      int32_t biomeSampleStep = 4;

      /// 是否启用两阶段调度
      /// Phase 1: per-Column 计算所有缓存
      /// Phase 2: per-Section 从 SSBO 读取缓存
      bool useTwoPhaseDispatch = true;

      /// 自定义 Cache2D 噪声数量 (由 IR 编译器分析得出)
      uint32_t customCache2dCount = 0;

      /// Interpolated 节点数量 (3D 角点插值缓存)
      uint32_t interpolatedNodeCount = 0;

      /// CacheAllInCell 节点数量 (3D 全 cell 缓存)
      uint32_t cacheAllInCellNodeCount = 0;

      /// NoiseSettings: 水平噪声大小 (1-4, 决定 cellWidth = size * 4)
      uint32_t noiseSizeHorizontal = 1;

      /// NoiseSettings: 垂直噪声大小 (1-4, 决定 cellHeight = size * 4)
      uint32_t noiseSizeVertical = 2;

      /// 世界高度 (用于计算 Interpolated 缓存大小)
      int32_t worldHeight = 384;

      /// 是否启用 Biome 输出 (GPU 计算群系并输出到 SSBO)
      bool enableBiomeOutput = false;

      // ========================================================================
      // Phase 3 Block Generation 配置
      // ========================================================================

      /// 是否启用 Phase 3 方块生成
      bool enableBlockGeneration = false;

      /// 是否启用 Aquifer (水/岩浆判断)
      bool enableAquifer = true;

      /// 是否启用 OreVein (大型矿脉)
      bool enableOreVein = true;

      /// 岩浆层 Y 坐标
      int32_t lavaLevel = -54;

      /// 深板岩 Y 阈值
      int32_t deepslateY = 0;

      /// 世界种子 (用于 OreVein 随机)
      uint32_t worldSeed = 0;

      /// 调试模式: 0=正常, 1=密度调试 (直接把密度值映射为 block ID)
      /// 用于诊断 Phase 3 读取密度数据是否正确
      uint32_t debugDensityMode = 0;
    };

    // ============================================================================
    // GPU UBO 结构 (与 Shader 保持一致)
    // ============================================================================

    /**
     * @struct SectionGenParamsUBO
     * @brief Section 生成参数 UBO
     *
     * 包含:
     * - Section 基本信息
     * - Region Pool 槽位 (Aquifer 邻居查询)
     */
    struct alignas(16) SectionGenParamsUBO
    {
      // ========================================================================
      // Section 基本信息 (32 bytes)
      // ========================================================================

      int32_t sectionWorldX; // Section 世界 X 坐标 (方块)
      int32_t sectionWorldY; // Section 世界 Y 坐标 (方块)
      int32_t sectionWorldZ; // Section 世界 Z 坐标 (方块)
      int32_t taskType;      // SectionTaskType 枚举值

      int32_t coarseSurfaceY; // 粗粒度表面 Y (从 VE 获取)
      int32_t seaLevel;       // 海平面高度
      int32_t minWorldY;      // 世界最小 Y
      int32_t maxWorldY;      // 世界最大 Y

      // ========================================================================
      // Region Pool 参数 (Aquifer 邻居查询) (48 bytes)
      // ========================================================================

      int32_t currentChunkX; // 当前 Section 所属 Chunk X
      int32_t currentChunkZ; // 当前 Section 所属 Chunk Z
      uint32_t sectionIndex; // 批处理中的 Section 索引
      uint32_t _pad0;        // 对齐

      // 4 个 Region Slot 索引 (布局: [rX-1,rZ-1], [rX,rZ-1], [rX-1,rZ], [rX,rZ])
      // -1 = 不需要此 Region
      int32_t regionSlots[4];

      // 4 个 Region 基准 Chunk 坐标 (X 和 Z 交替)
      // 用于 Shader 计算 Chunk local 索引
      int32_t regionBaseChunks[8]; // [baseX0, baseZ0, baseX1, baseZ1, ...]
    };

    // ============================================================================
    // Phase 1 Interp 調試輸出布局
    // ============================================================================

    /**
     * @struct InterpCacheInfo
     * @brief Phase 1 Interp 緩存的元數據信息
     *
     * 用於正確解析從 GPU 讀回的 InterpCache 數據。
     * 布局: [node][column][sliceX][z][y] -> float
     */
    struct InterpCacheInfo
    {
      // 基本布局參數
      uint32_t cellCountXZ = 4; // 水平方向的 cell 數量 (cellCountXZ = 16 / cellWidth)
      uint32_t cellWidth = 4;   // 單元格寬度 (原版 = 4)
      uint32_t cellHeight = 8;  // 單元格高度 (原版 = 8)

      // 動態 Y 區間參數
      uint32_t minCellY = 0;         // 有效 Y 區間的最小 cell 索引
      uint32_t activeCellCountY = 0; // 有效 Y 區間的 cell 數量

      // 計算後的布局參數
      uint32_t totalSlices = 0;     // X 方向的 slice 數量 (cellCountXZ + 1)
      uint32_t sliceSize = 0;       // 單個 X slice 的角點數 ((cellCountXZ + 1) * (activeCellCountY + 1))
      uint32_t floatsPerNode = 0;   // 每個節點的 float 數量 (sliceSize * totalSlices)
      uint32_t interpNodeCount = 0; // Interpolated 節點數量

      // SSBO 信息
      size_t ssboSize = 0;     // SSBO 總大小 (bytes)
      uint32_t maxColumns = 0; // 最大 Column 數量

      /// 獲取角點在 SSBO 中的偏移 (float 索引)
      /// @param nodeIdx Interpolated 節點索引 (0 到 interpNodeCount-1)
      /// @param columnIdx Column 索引 (0 到 maxColumns-1)
      /// @param sliceX X 方向的 slice 索引 (0 到 totalSlices-1)
      /// @param cz Z 方向的 cell 邊界索引 (0 到 cellCountXZ)
      /// @param cy Y 方向的 cell 邊界索引 (0 到 activeCellCountY)
      size_t getCornerOffset(uint32_t nodeIdx, uint32_t columnIdx,
                             uint32_t sliceX, uint32_t cz, uint32_t cy) const
      {
        // Point-First 布局: [column][point][node]
        // GPU Shader: baseOutIdx = cornerOutputOffset + localPointIdx * interpNodeCount
        //             interpData[baseOutIdx + nodeIdx] = value
        // 其中: localPointIdx = sliceX * sliceSize + cz * (activeCellCountY + 1) + cy

        // 每個 Column 的 float 數量 = pointCount * interpNodeCount
        // pointCount = floatsPerNode (每個節點處理的空間點數)
        uint32_t floatsPerColumn = floatsPerNode * interpNodeCount;
        size_t columnOffset = columnIdx * floatsPerColumn;

        // 計算空間點索引 (與 GPU shader 一致)
        size_t localPointIdx = sliceX * sliceSize + cz * (activeCellCountY + 1) + cy;

        // Point-First: 每個點的所有節點連續存放
        return columnOffset + localPointIdx * interpNodeCount + nodeIdx;
      }
    };

    // ============================================================================
    // GPU SSBO 输出布局
    // ============================================================================

    /**
     * Section 输出数据布局
     *
     * 与 SectionData 兼容，GPU 直接写入:
     * - blocks[4096]: uint16_t, 方块 ID
     * - biome_indices[64]: uint8_t, biome 调色板索引
     * - biome_palette[16]: uint16_t, biome ID
     */
    struct SectionOutputData
    {
      // 跳过 Header (由 CPU 填充)
      uint8_t header_skip[128]; // [0x00 - 0x7F]

      // 方块数据 (GPU 写入)
      uint16_t blocks[4096]; // [0x80 - 0x207F], 8192 bytes

      // 光照数据 (GPU 清零)
      uint8_t block_light[2048]; // [0x2080 - 0x287F]
      uint8_t sky_light[2048];   // [0x2880 - 0x307F]
    };

    static_assert(sizeof(SectionOutputData) == 12416, "SectionOutputData size mismatch");

    // 常量定义
    constexpr size_t SECTION_OUTPUT_SIZE = sizeof(SectionOutputData);
    constexpr size_t SECTION_BATCH_MAX = 64;

    // ============================================================================
    // GPU 执行器类
    // ============================================================================

    /**
     * @class SectionGpuExecutor
     * @brief GPU Section 生成执行器
     *
     * 生命周期：
     * 1. 创建实例
     * 2. 调用 initialize() 初始化 Vulkan 资源
     * 3. 多次调用 execute() 处理 Section 批次
     * 4. 调用 shutdown() 释放资源
     */
    class SectionGpuExecutor
    {
    public:
      SectionGpuExecutor() = default;
      ~SectionGpuExecutor();

      // 禁止拷贝
      SectionGpuExecutor(const SectionGpuExecutor &) = delete;
      SectionGpuExecutor &operator=(const SectionGpuExecutor &) = delete;

      /**
       * 初始化执行器
       * @param ir 密度 IR (用于生成 Shader)
       * @param config 配置参数
       * @return 成功返回 Success
       */
      GpuResult initialize(const generator::DensityIR &ir,
                           const SectionGpuExecutorConfig &config);

      /**
       * 执行 Section 批次生成 (新接口)
       * @param columns Column 任务组数组
       * @param columnCount Column 数量
       * @param chunkColumns ChunkColumn 指针数组 (用于 cache2d slot 恢复,可为 nullptr)
       *                     当 veData.cache2dSlot == -1 时,从对应 ChunkColumn 读取 cache2dGrid_ 并重新上传
       * @param outputBuffer 输出 Ring Buffer (Host Visible)
       * @param outputOffset 输出偏移
       * @return 成功返回 Success
       */
      GpuResult executeBatch(const ChunkColumnTaskGroup *columns, size_t columnCount,
                             ChunkColumn **chunkColumns,
                             void *outputBuffer, size_t outputOffset);

      /**
       * 执行 Section 批次生成 (向后兼容接口,不支持 slot 恢复)
       * @param columns Column 任务组数组
       * @param columnCount Column 数量
       * @param outputBuffer 输出 Ring Buffer (Host Visible)
       * @param outputOffset 输出偏移
       * @return 成功返回 Success
       */
      GpuResult executeBatch(const ChunkColumnTaskGroup *columns, size_t columnCount,
                             void *outputBuffer, size_t outputOffset)
      {
        return executeBatch(columns, columnCount, nullptr, outputBuffer, outputOffset);
      }

      /**
       * 同步等待所有操作完成
       * @return GpuResult::Success 如果成功，否则返回错误码
       */
      GpuResult waitIdle();

      /**
       * 检查设备是否丢失
       */
      bool isDeviceLost() const { return m_deviceLost; }

      /**
       * 释放所有资源
       */
      void shutdown();

      /**
       * 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      /**
       * 设置外部 Cache2D 池 (可选，旧接口)
       * @deprecated 使用 setRegionCache2DPool 代替
       */
      void setCache2DPool(GpuCache2DPool *pool)
      {
        m_cache2dPool = pool;
        m_ownCache2dPool = false;
      }

      /**
       * 获取 Cache2D 池 (旧接口)
       * @deprecated 使用 getRegionCache2DPool 代替
       */
      GpuCache2DPool *getCache2DPool() const { return m_cache2dPool; }

      /**
       * 设置 Region Cache2D 池 (新接口 - Region 模式)
       * VE 计算的 Cache2D 和表面高度存储在此池中
       * @param pool Region 池指针，调用者负责生命周期管理
       */
      void setRegionCache2DPool(GpuRegionCache2DPool *pool);

      /**
       * 获取 Region Cache2D 池
       */
      GpuRegionCache2DPool *getRegionCache2DPool() const { return m_regionCache2dPool; }

      /**
       * 获取自定义 Cache2D 数量 (编译 IR 后可用)
       * @return 自定义 Cache2D 噪声数量，未初始化返回 0
       */
      uint32_t getCustomCache2DCount() const { return m_config.customCache2dCount; }

      /**
       * 设置 Aquifer/OreVein 噪声 IR (用于 Phase 2 噪声计算)
       *
       * 必须在 initialize() 之后、enableTwoPhaseDispatch() 之前调用。
       * 如果不设置，将跳过 Aquifer/OreVein 噪声计算。
       *
       * @param aquiferIRs 4 个 Aquifer IR 指针 (barrier, floodedness, fluidSpread, lava)
       *                   nullptr 表示该噪声不计算
       * @param oreVeinIRs 3 个 OreVein IR 指针 (veinToggle, veinRidged, veinGap)
       *                   nullptr 表示该噪声不计算
       */
      void setAquiferOreVeinIRs(const generator::DensityIR *aquiferIRs[4],
                                const generator::DensityIR *oreVeinIRs[3]);

      /**
       * 设置 Climate (群系计算) IR
       *
       * 6 个 Climate 参数 IR，用于群系 BVH 搜索。
       * 只需传入需要 IR 评估的参数 (如 depth)，
       * 使用 Cache2D 的参数可设为 nullptr。
       *
       * @param climateIRs 6 个 Climate IR 指针 (按 ClimateParam 顺序):
       *                   [0] temperature - 通常使用 Cache2D
       *                   [1] humidity    - 通常使用 Cache2D
       *                   [2] continentalness - 通常使用 Cache2D
       *                   [3] erosion     - 通常使用 Cache2D
       *                   [4] depth       - 3D, 需要完整 IR
       *                   [5] weirdness   - 通常使用 Cache2D
       *                   nullptr 表示该参数使用 Cache2D
       */
      void setClimateIRs(const generator::DensityIR *climateIRs[6]);

      /**
       * 设置全局缓存分析结果
       *
       * 用于 IR 编译时查找 FlatCache/Cache2D 节点的正确 slot。
       * 必须在 initialize() 之后、enableTwoPhaseDispatch() 之前调用。
       *
       * @param analyzer 已完成分析的 IRCacheAnalyzer
       */
      void setCacheAnalysis(const IRCacheAnalyzer *analyzer);

      /**
       * 设置 initialDensityWithoutJaggedness IR
       *
       * Aquifer 的表面高度计算需要此 IR。
       * 必须在 enableBlockGeneration() 之前调用。
       *
       * @param ir initialDensityWithoutJaggedness 的 IR
       */
      void setInitialDensityIR(const generator::DensityIR *ir)
      {
        m_initialDensityIR = ir;
      }

      // ========================================================================
      // Phase 3 Block Generation 设置
      // ========================================================================

      /**
       * 设置 Phase 3 方块 ID 映射
       *
       * 必须在 enableBlockGeneration() 之前调用。
       * 方块 ID 从 Minecraft BlockRegistry 获取后传入。
       *
       * @param blockIds 方块 ID 配置
       */
      void setBlockIds(const BlockGenBlockIds &blockIds)
      {
        m_blockIds = blockIds;
      }

      /**
       * 设置 Region Pool 引用 (用于 Phase 3 Aquifer Region Cache)
       *
       * 必须在 enableBlockGeneration() 之前调用（如果 useAquiferRegionCache = true）。
       *
       * @param pool Region Cache2D Pool 指针
       */
      void setRegionPool(GpuRegionCache2DPool *pool)
      {
        m_regionPool = pool;
      }

      /**
       * 启用 Phase 3 方块生成
       *
       * 必须在 setBlockIds() 和 initialize() 之后调用。
       * 调用后会创建 Phase 3 Pipeline 和 SSBO。
       *
       * @return GpuResult 成功或错误码
       */
      GpuResult enableBlockGeneration();

      /**
       * 检查是否启用了 Phase 3 方块生成
       */
      bool isBlockGenerationEnabled() const { return m_enableBlockGeneration; }

      // ========================================================================
      // Biome 输出处理 (enableBiomeOutput = true 时使用)
      // ========================================================================

      /**
       * 检查是否启用了 Biome 输出
       */
      bool isBiomeOutputEnabled() const { return m_enableBiomeOutput; }

      /**
       * 读回 Biome 结果并转换为调色盘格式
       *
       * GPU 输出: 每 Section 64 个 uint32 biome ID (4x4x4 采样点)
       * 转换为: biome_palette[16] + biome_indices[64]
       *
       * @param sectionCount 要处理的 Section 数量
       * @param outPalettes 输出调色盘数组 [sectionCount][16] uint16_t
       * @param outIndices 输出索引数组 [sectionCount][64] uint8_t
       * @param outPaletteSizes 输出每个 Section 的调色盘大小 [sectionCount] uint16_t
       * @return GpuResult 成功或错误码
       */
      GpuResult readbackBiomeResults(
          size_t sectionCount,
          uint16_t *outPalettes,
          uint8_t *outIndices,
          uint16_t *outPaletteSizes);

      /**
       * 读回 Phase 2 Density 輸出数据 (用于调试)
       *
       * 每个 Section 的 Density 采样点数量取决于采样精度配置。
       * 默认 4x8x4 配置: 5x3x5 = 75 个采样点
       *
       * @param sectionCount 要读取的 Section 数量
       * @param outDensity 输出缓冲区，大小为 sectionCount * samplesPerSection
       * @param samplesPerSection 每个 Section 的采样点数量 (默认 75)
       * @return GpuResult 成功或错误码
       */
      GpuResult readbackDensityResults(
          size_t sectionCount,
          float *outDensity,
          size_t samplesPerSection = 75);

      /**
       * [DEBUG] 读回 Depth (Climate) 3D 噪声输出数据
       *
       * 布局: [sectionIdx][pointIdx]
       * - pointIdx: 0..totalPoints-1 (默认 75)
       *
       * @param sectionCount 要读取的 Section 数量
       * @param outData 输出缓冲区，大小为 sectionCount * samplesPerSection
       * @param samplesPerSection 每个 Section 的采样点数量 (默认 75)
       * @return 实际读取的 float 数量，失败返回 0
       */
      size_t debugReadbackDepthNoise(
          size_t sectionCount,
          float *outData,
          size_t samplesPerSection = 75);

      /**
       * [DEBUG] 读回 Phase 1 Interp 输出数据 (Interpolated Cache)
       *
       * @param outData 输出缓冲区
       * @param maxFloats 最大读取的 float 数量
       * @return 实际读取的 float 数量，失败返回 0
       */
      size_t debugReadbackInterpCache(float *outData, size_t maxFloats);

      /**
       * [DEBUG] 獲取 InterpCache 的元數據信息
       *
       * 返回布局信息，用於正確解析 debugReadbackInterpCache 返回的數據。
       *
       * @return InterpCacheInfo 結構，如果未初始化則所有字段為 0
       */
      InterpCacheInfo getInterpCacheInfo() const;

    private:
      // ========================================================================
      // 初始化辅助方法
      // ========================================================================

      GpuResult createDescriptorSetLayouts();
      GpuResult createPipelineLayouts();
      GpuResult createBuffers();
      GpuResult uploadNoiseData(const generator::DensityIR &ir);
      GpuResult initializeBiomeResources(const generator::DensityIR &ir);

      /**
       * 创建合并的噪声 IR (包含所有 IR 的噪声数据)
       * @param mainIR 主密度 IR
       * @return 合并后的 IR (仅噪声数据有效)
       */
      std::unique_ptr<generator::DensityIR> createMergedNoiseIR(const generator::DensityIR &mainIR);

      /**
       * 上传 Biome BVH 数据到 GPU
       * @param bvhData BVH 序列化数据 (由 BiomeSearchTree::serializeForGpu() 生成)
       * @param bvhDataSize 数据大小 (字节)
       * @return GpuResult 成功或错误码
       */
      GpuResult uploadBiomeBVHData(const void *bvhData, size_t bvhDataSize);

      // ========================================================================
      // 两阶段调度辅助方法
      // ========================================================================

      /**
       * 创建两阶段调度资源 (Phase 1 Pipeline, SSBO 等)
       * @param ir 密度 IR
       * @return GpuResult
       */
      GpuResult createTwoPhaseResources(const generator::DensityIR &ir);

      /**
       * 执行两阶段调度
       * @param columns Column 任务组数组
       * @param columnCount Column 数量
       * @return GpuResult
       */
      GpuResult executeTwoPhaseDispatch(const ChunkColumnTaskGroup *columns, size_t columnCount);

      // ========================================================================
      // Phase 3 Block Generation 辅助方法
      // ========================================================================

      /**
       * 创建 Phase 3 方块生成资源
       * @return GpuResult
       */
      GpuResult createPhase3Resources();

      /**
       * 执行 Phase 3 方块生成
       * @param columns Column 任务组数组
       * @param columnCount Column 数量
       * @param outputBuffer 输出 Ring Buffer (映射到 SectionData.blocks[])
       * @param outputOffset 输出偏移
       * @return GpuResult
       */
      GpuResult executePhase3BlockGeneration(
          const ChunkColumnTaskGroup *columns, size_t columnCount,
          void *outputBuffer, size_t outputOffset);

      // ========================================================================
      // Vulkan 资源
      // ========================================================================

#ifdef CRUST_USE_VULKAN
      bool m_initialized = false;
      bool m_deviceLost = false; // GPU 设备丢失状态标志
      SectionGpuExecutorConfig m_config;

      // Descriptor 布局 (2-Set 设计)
      VkDescriptorSetLayout m_set0Layout = VK_NULL_HANDLE; // 每帧变化
      VkDescriptorSetLayout m_set1Layout = VK_NULL_HANDLE; // 噪声数据 (静态)

      // Pipeline 布局
      VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;

      // Descriptor Pool 和 Sets
      VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSet m_set0Descriptor = VK_NULL_HANDLE; // 每帧变化 (params + output + cache2d)
      VkDescriptorSet m_set1Descriptor = VK_NULL_HANDLE; // 噪声数据 (静态)

      // Command Pool 和 Buffer
      VkCommandPool m_commandPool = VK_NULL_HANDLE;
      VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;

      // 同步原语
      VkFence m_fence = VK_NULL_HANDLE;

      // 参数 UBO
      GpuBuffer m_paramsBuffer;

      // 噪声数据 SSBO (与 VEGpuExecutor 共享格式)
      GpuBuffer m_noiseDataSSBO;
      GpuBuffer m_splineDataSSBO;
      GpuBuffer m_blendedNoiseSSBO;
      GpuBuffer m_endIslandSSBO;
      GpuBuffer m_perlinSimplexSSBO;

      // Cache2D 池 - VE 阶段预计算的 2D 噪声 (旧接口)
      // 使用指针以便外部共享（VE 和 Section 可能共用同一个池）
      GpuCache2DPool *m_cache2dPool = nullptr;
      bool m_ownCache2dPool = false; // 是否拥有所有权（需要在 shutdown 时释放）

      // Region Cache2D 池 - VE 阶段预计算的 Region 数据 (新接口)
      // 包含 Cache2D 和表面高度，支持邻居查询
      GpuRegionCache2DPool *m_regionCache2dPool = nullptr;

      // ========================================================================
      // Aquifer/OreVein/Climate 噪声 IR (Phase 2 噪声计算)
      // ========================================================================

      /// 4 个 Aquifer 噪声 IR: barrier(0), floodedness(1), fluidSpread(2), lava(3)
      const generator::DensityIR *m_aquiferNoiseIRs[4] = {nullptr};

      /// 3 个 OreVein 噪声 IR: veinToggle(0), veinRidged(1), veinGap(2)
      const generator::DensityIR *m_oreVeinNoiseIRs[3] = {nullptr};

      /// 6 个 Climate 噪声 IR: temp(0), humid(1), cont(2), erosion(3), depth(4), weird(5)
      /// 注意: depth(4) 是 3D 函数，需要完整 IR 评估；其他通常使用 Cache2D
      const generator::DensityIR *m_climateIRs[6] = {nullptr};

      /// 全局缓存分析结果 (用于编译时查找 slot)
      const IRCacheAnalyzer *m_cacheAnalyzer = nullptr;

      /// initialDensityWithoutJaggedness IR (Aquifer 表面高度计算需要)
      const generator::DensityIR *m_initialDensityIR = nullptr;

      /// 合并后的噪声 IR (包含所有 IR 的噪声数据)
      std::unique_ptr<generator::DensityIR> m_mergedNoiseIR;

      /// 各 IR 在合并 noiseData 中的偏移
      uint32_t m_mainIRNoiseOffset = 0;
      uint32_t m_aquiferIRNoiseOffsets[4] = {0};
      uint32_t m_oreVeinIRNoiseOffsets[3] = {0};
      uint32_t m_climateIRNoiseOffsets[6] = {0};

      // ========================================================================
      // 两阶段调度资源
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段 (VerticalExistenceGpuExecutor)
      //       SectionGpuExecutor 直接从 GpuCache2DPool 读取 Cache2D 数据
      // ========================================================================

      /// Phase 2 Shader Module (计算密度，使用 Cache2D)
      VkShaderModule m_phase2ShaderModule = VK_NULL_HANDLE;

      /// Phase 2 Pipeline
      VkPipeline m_phase2Pipeline = VK_NULL_HANDLE;

      /// Phase 2 Descriptor Set Layout
      /// Phase 2 bindings:
      ///   binding 0: DensityConfig UBO
      ///   binding 2: DensityOutput SSBO
      ///   binding 3: Cache2D SSBO (输入, 来自 GpuCache2DPool)
      ///   binding 4: Cache2DLayout UBO
      ///   binding 5: CoordLUT UBO
      VkDescriptorSetLayout m_phase2SetLayout = VK_NULL_HANDLE;

      /// Phase 2 Pipeline Layout (Push Constants: 48 bytes)
      VkPipelineLayout m_phase2PipelineLayout = VK_NULL_HANDLE;

      /// Phase 2 Descriptor Set
      VkDescriptorSet m_phase2Descriptor = VK_NULL_HANDLE;

      /// Phase 2 Density 输出 SSBO (供 Phase 3 读取)
      /// 布局: [sectionIdx * totalSamplePoints + samplePointIdx] = float density
      /// totalSamplePoints = pointsX * pointsY * pointsZ (默认 5*3*5 = 75)
      GpuBuffer m_densityOutputSSBO;

      /// Cache2D 布局 UBO (totalFloatsPerSlot, customCount 等)
      /// binding 4: Cache2DLayout
      GpuBuffer m_cache2dLayoutUBO;

      /// Phase 2 密度配置 UBO
      /// binding 0: DensityConfig (pointsX/Y/Z, cellWidth/Height, sectionsPerBatch)
      GpuBuffer m_densityConfigUBO;

      // Note: CoordData 已移至 Push Constants，无需 UBO
      // Push Constants 布局: ivec4 sectionWorldPos + uint columnSlotIndex + pad

      /// Phase 2 坐标查找表 UBO
      /// binding 5: CoordLUT (预计算的 localX, localY, localZ, flat index)
      GpuBuffer m_coordLutUBO;

      // ========================================================================
      // 3D 缓存资源 (Interpolated / CacheAllInCell) - 扁平化架构
      // ========================================================================

      /// Phase 1 Interpolated Shader Module (计算 3D 角点)
      VkShaderModule m_phase1InterpShaderModule = VK_NULL_HANDLE;

      /// Phase 1 Interpolated Pipeline (固定 local_size = 64)
      VkPipeline m_phase1InterpPipeline = VK_NULL_HANDLE;

      /// Phase 1 Interp 独立的 Descriptor Set Layout
      /// 扁平化架构 bindings:
      ///   binding 0: TaskBuffer SSBO (ColumnInterpTask[])
      ///   binding 1: PrefixSumBuffer SSBO (uint32_t[])
      ///   binding 2: InterpOutput SSBO (float[] 角点输出)
      ///   binding 3: Cache2DPool SSBO (来自 GpuCache2DPool)
      ///   binding 4: GlobalConfig UBO (NoiseSettings 等)
      VkDescriptorSetLayout m_phase1InterpSetLayout = VK_NULL_HANDLE;

      /// Phase 1 Interp 独立的 Pipeline Layout
      VkPipelineLayout m_phase1InterpPipelineLayout = VK_NULL_HANDLE;

      /// Phase 1 Interp 独立的 Descriptor Set
      VkDescriptorSet m_phase1InterpDescriptor = VK_NULL_HANDLE;

      /// Phase 1 任务缓冲 SSBO (ColumnInterpTask[])
      /// 布局: 扁平化的 Column 任务数组，每个任务 80 字节
      GpuBuffer m_phase1TaskSSBO;

      /// Phase 1 前缀和缓冲 SSBO (uint32_t[])
      /// 布局: prefixSum[i] = 前 i 个 Column 的总角点数
      GpuBuffer m_phase1PrefixSumSSBO;

      /// Phase 1 Indirect Dispatch 缓冲
      /// 布局: VkDispatchIndirectCommand (groupCountX, 1, 1)
      GpuBuffer m_phase1IndirectBuffer;

      /// Phase 1 全局配置 UBO
      /// 布局: totalCornerCount, taskCount, interpNodeIdx, cellWidth, cellHeight 等
      GpuBuffer m_phase1GlobalConfigUBO;

      /// Interpolated 缓存 SSBO (输出)
      /// 布局: [cornerOutputOffset + cornerIdx] = float (连续角点数据)
      GpuBuffer m_interpCacheSSBO;

      /// Interpolated 缓存布局信息 (用於 Debug 讀回)
      InterpCacheInfo m_interpCacheInfo;

      /// Column 信息数组 (用于 Phase 2 查找 Interp 数据)
      /// 布局: ColumnInfo[] 每个 Column 的 cornerOutputOffset 和 yRange
      GpuBuffer m_columnInfoSSBO;

      /// CacheAllInCell 缓存 SSBO
      /// 布局: [nodeIdx * pointsPerCell + cellInternalIdx]
      GpuBuffer m_cacheAllInCellSSBO;

      /// Interpolated 配置 UBO
      GpuBuffer m_interpConfigUBO;

      // ========================================================================
      // Phase 2 扁平化资源 (SectionDensityTask + Indirect Dispatch)
      // ========================================================================

      /// Phase 2 Section 任务缓冲 SSBO (SectionDensityTask[])
      /// 布局: 扁平化的 Section 任务数组，每个任务 32 字节
      GpuBuffer m_phase2TaskSSBO;

      /// Phase 2 前缀和缓冲 SSBO
      /// 布局: { taskCount, totalItems, prefixSum[] }
      GpuBuffer m_phase2PrefixSumSSBO;

      /// Phase 2 Indirect Dispatch 缓冲
      /// 布局: VkDispatchIndirectCommand (groupCountX, 1, 1)
      GpuBuffer m_phase2IndirectBuffer;

      /// Phase 2 全局配置 UBO (扁平化版本)
      /// 布局: cellWidth, cellHeight, totalFloatsPerSlot, fixedNoiseCount 等
      GpuBuffer m_phase2GlobalConfigUBO;

      /// Phase 2 扁平化 Descriptor Set Layout
      VkDescriptorSetLayout m_phase2FlatSetLayout = VK_NULL_HANDLE;

      /// Phase 2 扁平化 Pipeline Layout
      VkPipelineLayout m_phase2FlatPipelineLayout = VK_NULL_HANDLE;

      /// Phase 2 扁平化 Descriptor Set
      VkDescriptorSet m_phase2FlatDescriptor = VK_NULL_HANDLE;

      // ========================================================================
      // FlatTaskBuilder 結果 (Phase 1/2/3 任務數據)
      // ========================================================================

      /// 扁平化任務構建結果 (包含 Phase 1/2/3 所有任務數據)
      FlatTaskBuildResult m_flatTaskResult;

      // ========================================================================
      // Biome BVH 搜索资源 (enableBiomeOutput = true 时使用)
      // ========================================================================

      /// BVH 数据 SSBO (BiomeSearchTree 序列化数据)
      /// 布局: [GpuBVHHeader | GpuBVHNode[] | GpuBVHLeafEntry[]]
      GpuBuffer m_biomeBVHSSBO;

      /// Biome 输出 SSBO
      /// 布局: [sectionIndex * 64 + quartIdx] = biomeId (uint32)
      GpuBuffer m_biomeOutputSSBO;

      /// 是否启用 Biome 输出
      bool m_enableBiomeOutput = false;

      // ========================================================================
      // Depth 噪声输出资源 (Phase 2 噪声计算)
      // NOTE: Aquifer/OreVein SSBO 已移除，Phase 3 直接计算这些噪声
      // ========================================================================

      /// Depth (Climate) 3D 噪声输出 SSBO
      /// 布局: [sectionIdx * totalPoints + pointIdx]
      GpuBuffer m_depthNoiseSSBO;

      /// 是否启用 Depth 噪声输出
      bool m_enableDepthNoiseOutput = false;

      // ========================================================================
      // Phase 3 Block Generation 資源 (enableBlockGeneration = true 時使用)
      // ========================================================================

      /// Phase 3 Block Generation Shader Module
      VkShaderModule m_phase3ShaderModule = VK_NULL_HANDLE;

      /// Phase 3 Block Generation Pipeline
      VkPipeline m_phase3Pipeline = VK_NULL_HANDLE;

      /// Phase 3 專用 Pipeline Layout (含 Push Constants)
      VkPipelineLayout m_phase3PipelineLayout = VK_NULL_HANDLE;

      /// Phase 3 專用 Descriptor Set Layout
      VkDescriptorSetLayout m_phase3SetLayout = VK_NULL_HANDLE;

      /// Phase 3 專用 Descriptor Set
      VkDescriptorSet m_phase3Descriptor = VK_NULL_HANDLE;

      /// Block 輸出 SSBO (零拷貝到 SectionData.blocks[])
      /// 布局: [sectionIdx * 4096 + blockIdx] = blockId (uint16_t)
      GpuBuffer m_blockOutputSSBO;

      /// Phase 3 Region 參數 UBO (保留用於與 SectionRegionParams 兼容)
      /// 布局: SectionRegionParamsGPU[maxSections]
      GpuBuffer m_regionParamsUBO;

      // ========================================================================
      // Phase 3 扁平化架構 SSBO (新增)
      // ========================================================================

      /// Phase 3 Task SSBO (SectionBlockTask[])
      GpuBuffer m_phase3TaskSSBO;

      /// Phase 3 PrefixSum SSBO (uint32_t[])
      GpuBuffer m_phase3PrefixSumSSBO;

      /// Phase 3 Indirect Dispatch Buffer
      GpuBuffer m_phase3IndirectBuffer;

      /// Phase 3 方塊 ID 配置
      BlockGenBlockIds m_blockIds;

      /// Phase 3 配置
      BlockGenConfig m_blockGenConfig;

      /// 是否啟用 Phase 3 方塊生成
      bool m_enableBlockGeneration = false;

      /// 外部 Region Pool 引用 (由 WorldContext 提供)
      /// 仅当 useAquiferRegionCache = true 时使用
      class GpuRegionCache2DPool *m_regionPool = nullptr;
#endif
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_GPU_EXECUTOR_H
