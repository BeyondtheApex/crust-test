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
#include "gpu/SectionFrameRing.h"
#include "gpu/IRCacheAnalyzer.h"
#include "gpu/ResourceSystem.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/block_generator_glsl.h"
#include "gpu/FlatTaskBuilder.h"
#include "gpu/AquiferGridGpuExecutor.h"
#include "gpu/BiomeGpuExecutor.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/WorldgenBufferLayout.h"
#include "gpu/SectionCommandRecorder.h"
#include "gpu/SectionReadback.h"
#include "gpu/SectionPipelineResources.h"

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

    // 前向声明
    class VerticalExistenceGpuExecutor;

    /**
     * @struct SectionGpuExecutorConfig
     * @brief Section 生成执行器配置
     *
     * 注意: 世界高度參數必須從 WorldgenPipelineSpec 顯式設置
     */
    struct SectionGpuExecutorConfig
    {
      /// 世界最小 Y (方块) - 必須設置
      int32_t minWorldY;

      /// 世界最大 Y (方块) - 必須設置
      int32_t maxWorldY;

      /// 海平面高度 - 必須設置
      int32_t seaLevel;

      /// 最大批处理 Column (Chunk) 数量 (≤ SectionBatchLimits::MAX_COLUMNS_PER_BATCH)
      int32_t maxBatchSize = SectionBatchLimits::MAX_COLUMNS_PER_BATCH;

      /// 密度采样 Cell 宽度 (1, 2, 4) - 必須設置
      int32_t densityCellWidth;

      /// 密度采样 Cell 高度 (1, 2, 4, 8) - 必須設置
      int32_t densityCellHeight;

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

      /// NoiseSettings: 水平噪声大小 (1-4, 决定 cellWidth = size * 4) - 必須設置
      uint32_t noiseSizeHorizontal;

      /// NoiseSettings: 垂直噪声大小 (1-4, 决定 cellHeight = size * 4) - 必須設置
      uint32_t noiseSizeVertical;

      /// 世界高度 (用于计算 Interpolated 缓存大小) - 必須設置
      int32_t worldHeight;

      /// 是否启用 Biome 输出 (GPU 计算群系并输出到 SSBO)
      bool enableBiomeOutput = true;

      // ========================================================================
      // Phase 3 Block Generation 配置
      // ========================================================================

      /// 是否启用 Phase 3 方块生成
      bool enableBlockGeneration = true;

      /// 是否启用 Aquifer (水/岩浆判断)
      bool enableAquifer = true;

      /// 是否启用 OreVein (大型矿脉)
      bool enableOreVein = true;

      /// 岩浆层 Y 坐标 - 必須設置
      int32_t lavaLevel;

      /// 世界种子 (用于 OreVein 随机)
      uint32_t worldSeed = 0;

      /// Derived CPU/GPU buffer contract for this pipeline.
      WorldgenBufferLayout bufferLayout;
    };

    // ============================================================================
    // Phase 1 Interp 調試輸出布局 (Legacy - 當前架構中 Phase 3 不再使用)
    // ============================================================================
    // Note: Phase 3 現在從 Phase 2 多通道輸出讀取 Density/veinToggle/veinRidged。
    // InterpCacheInfo 保留供調試 Phase 1 輸出使用。

    /**
     * @struct InterpCacheInfo
     * @brief Phase 1 Interp 緩存的元數據信息 (Legacy)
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

    /**
     * @struct VEBatchData
     * @brief 傳遞給 submitBatchAsync 的 VE 批次數據
     *
     * 如果 regionCount > 0，submitBatchAsync 會在提交前將 VE params
     * 寫入幀的 veParamsBuffer，並在 recordFrameCommands 中錄製 VE dispatch。
     * 如果 needsCrossFrameVESync 為 true，會插入跨幀記憶體屏障。
     */
    struct VEBatchData
    {
      const VerticalScanParamsUBO *params = nullptr; ///< VE 參數數組
      size_t regionCount = 0;                        ///< VE 區域數量
      bool needsCrossFrameVESync = false;            ///< 此幀依賴先前幀的 VE 數據
    };

    // ============================================================================
    // GPU 执行器类
    // ============================================================================

    /**
     * @class SectionGpuExecutor
     * @brief GPU Section 生成执行器 (支援三重緩衝)
     *
     * 生命周期：
     * 1. 创建实例
     * 2. 调用 initialize() 初始化 Vulkan 资源
     * 3. 多次调用 submitBatchAsync() / waitAndReadback() 流水線處理
     * 4. 调用 shutdown() 释放资源
     *
     * 三重緩衝流水線:
     *   submitBatchAsync(batch0)  → Frame 0 提交
     *   submitBatchAsync(batch1)  → Frame 1 提交
     *   submitBatchAsync(batch2)  → Frame 2 提交
     *   waitAndReadback(frame0)   → CPU 讀回 Frame 0 結果
     *   submitBatchAsync(batch3)  → Frame 0 重用,提交 batch3
     *   waitAndReadback(frame1)   → CPU 讀回 Frame 1 結果
     *   ...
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

      // ========================================================================
      // 三重緩衝異步 API
      // ========================================================================

      /**
       * @brief 初始化多幀資源 (在首次使用 submitBatchAsync 前呼叫)
       * @param frameCount 幀數 (2-5,推薦 3)
       */
      GpuResult createFrameContexts(uint32_t frameCount)
      {
        return m_frameRing.createFrameContexts(frameCount, frameContextDeps());
      }

      /**
       * @brief 獲取當前幀數 (三重緩衝 = 3)
       */
      uint32_t getFrameCount() const { return m_frameRing.frameCount(); }

      /**
       * @brief 異步提交一個批次到 GPU (非阻塞)
       *
       * 將批次錄入當前幀的 CommandBuffer 並提交:
       * 1. 如果當前幀的 fence 未 signal (上次提交未完成),先等待
       * 2. 填充 UBO + 錄制 Phase 1/1.5/2/2.5/3 + vkCmdCopyBuffer 到 Staging
       * 3. vkQueueSubmit 後立即返回 (不等待 GPU 完成)
       * 4. 推進到下一幀 (m_currentFrame = (m_currentFrame + 1) % frameCount)
       *
       * @param columns Column 任務組
       * @param columnCount Column 數量
       * @return 提交的幀索引 (用於 waitAndReadback)
       */
      uint32_t submitBatchAsync(const ChunkColumnTaskGroup *columns, size_t columnCount,
                                const VEBatchData *veData = nullptr,
                                bool isBeardifierBatch = false);

      /**
       * @brief 等待指定幀完成並讀回結果
       *
       * 1. vkWaitForFences 等待該幀完成
       * 2. Map Staging Buffer → memcpy blocks/biomes 到用戶緩衝區
       * 3. 標記該幀為可重用
       *
       * @param frameIndex 由 submitBatchAsync 返回的幀索引
       * @param outputBuffer 用戶輸出緩衝區 (blocks)
       * @param outputOffset 輸出偏移
       * @return GpuResult
       */
      GpuResult waitAndReadback(uint32_t frameIndex,
                                void *outputBuffer, size_t outputOffset) {
        return m_readback.waitAndReadback(frameIndex, outputBuffer, outputOffset);
      }

      GpuResult readbackBiomeResultsForFrame(
          uint32_t frameIndex,
          size_t sectionCount,
          uint16_t *outPalettes,
          uint8_t *outIndices,
          uint16_t *outPaletteSizes) {
        return m_readback.readbackBiomeResultsForFrame(
            frameIndex, sectionCount, outPalettes, outIndices, outPaletteSizes);
      }

      GpuResult waitAllFrames() {
        return m_readback.waitAllFrames();
      }

      const uint16_t *mapBlockStagingBuffer(uint32_t frameIndex) {
        return m_readback.mapBlockStagingBuffer(frameIndex);
      }

      void unmapBlockStagingBuffer(uint32_t frameIndex) {
        m_readback.unmapBlockStagingBuffer(frameIndex);
      }

      /**
       * @brief 獲取指定幀的元數據 (Column 數量等)
       */
      FrameContext &getFrame(uint32_t index) { return m_frameRing.frame(index); }
      const FrameContext &getFrame(uint32_t index) const { return m_frameRing.frame(index); }

      /**
       * 检查设备是否丢失
       */
      bool isDeviceLost() const { return m_deviceLost; }

      /**
       * @brief 上传 Beardifier 结构数据到 per-frame SSBO (在 submitBatchAsync 前调用)
       * @param frameIndex 目标帧索引
       * @param rigids     BeardifierRigid 数组
       * @param rigidCount 结构件数量
       * @param junctions  BeardifierJunction 数组
       * @param junctionCount 连接点数量
       * @return true 上传成功
       */
      bool uploadBeardifierData(uint32_t frameIndex,
                                const void *rigids, uint32_t rigidCount,
                                const void *junctions, uint32_t junctionCount);

      /**
       * @brief 查询是否支持 Beardifier 变体
       */
      bool hasBeardifierVariant() const { return m_hasBeardifier; }

      /**
       * 释放所有资源
       */
      void shutdown();

      /**
       * 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // Internal module accessors for the split implementation files.
      // These keep remaining cross-module coupling explicit while the executor
      // is migrated toward narrower resource view structs.
      auto &aquiferGridExecutor() { return m_aquiferGridExecutor; }
      auto &aquiferNoiseIRs() { return m_aquiferNoiseIRs; }
      auto &beardifierSetLayout() { return m_beardifierSetLayout; }
      auto &biomeGpuExecutor() { return m_biomeGpuExecutor; }
      auto &biomeSearchTree() { return m_biomeSearchTree; }
      auto &blendedNoiseSSBO() { return m_blendedNoiseSSBO; }
      auto &blockGenConfig() { return m_blockGenConfig; }
      auto &blockIds() { return m_blockIds; }
      auto &cacheAnalyzer() { return m_cacheAnalyzer; }
      auto &climateIRNoiseOffsets() { return m_climateIRNoiseOffsets; }
      auto &climateIRs() { return m_climateIRs; }
      auto &commandPool() { return m_commandPool; }
      auto &config() { return m_config; }
      auto &densityOutputChannelCount() { return m_densityOutputChannelCount; }
      auto &descriptorPool() { return m_descriptorPool; }
      auto &deviceLost() { return m_deviceLost; }
      auto &enableBlockGenerationFlag() { return m_enableBlockGeneration; }
      auto &endIslandSSBO() { return m_endIslandSSBO; }
      auto &frameRing() { return m_frameRing; }
      auto &hasBeardifier() { return m_hasBeardifier; }
      auto &initializedFlag() { return m_initialized; }
      auto &interpCacheInfo() { return m_interpCacheInfo; }
#if CRUST_GPU_DEBUG_READBACK
      auto &lastAquiferBuildResult() { return m_lastAquiferBuildResult; }
#endif
      auto &layout() { return m_layout; }
      auto &noiseDataSSBO() { return m_noiseDataSSBO; }
      auto &oreVeinNoiseIRs() { return m_oreVeinNoiseIRs; }
      auto &perlinSimplexSSBO() { return m_perlinSimplexSSBO; }
      auto &phase15Initialized() { return m_phase15Initialized; }
      auto &phase1InterpPipeline() { return m_phase1InterpPipeline; }
      auto &phase1InterpPipelineLayout() { return m_phase1InterpPipelineLayout; }
      auto &phase1InterpSetLayout() { return m_phase1InterpSetLayout; }
      auto &phase1InterpShaderModule() { return m_phase1InterpShaderModule; }
      auto &phase25Initialized() { return m_phase25Initialized; }
      auto &phase2BeardifierPipeline() { return m_phase2BeardifierPipeline; }
      auto &phase2BeardifierPipelineLayout() { return m_phase2BeardifierPipelineLayout; }
      auto &phase2BeardifierShaderModule() { return m_phase2BeardifierShaderModule; }
      auto &phase2Pipeline() { return m_phase2Pipeline; }
      auto &phase2PipelineLayout() { return m_phase2PipelineLayout; }
      auto &phase2SetLayout() { return m_phase2SetLayout; }
      auto &phase2ShaderModule() { return m_phase2ShaderModule; }
      auto &phase3Pipeline() { return m_phase3Pipeline; }
      auto &phase3PipelineLayout() { return m_phase3PipelineLayout; }
      auto &phase3SetLayout() { return m_phase3SetLayout; }
      auto &phase3ShaderModule() { return m_phase3ShaderModule; }
      auto &regionCache2dPool() { return m_regionCache2dPool; }
      auto &regionPool() { return m_regionPool; }
      auto &res() { return m_res; }
      auto &set1Descriptor() { return m_set1Descriptor; }
      auto &set1Layout() { return m_set1Layout; }
      auto &splineDataSSBO() { return m_splineDataSSBO; }
      auto &veExecutor() { return m_veExecutor; }

      SectionCommandRecorderView commandRecorderView()
      {
        SectionCommandRecorderView view{};
        view.frameRingPtr = &m_frameRing;
        view.veExecutorSlot = &m_veExecutor;
        view.regionCache2dPoolSlot = &m_regionCache2dPool;
        view.aquiferGridExecutorSlot = &m_aquiferGridExecutor;
        view.biomeGpuExecutorSlot = &m_biomeGpuExecutor;
        view.configPtr = &m_config;
        view.layoutPtr = &m_layout;
        view.enableBlockGenerationPtr = &m_enableBlockGeneration;
        view.hasBeardifierPtr = &m_hasBeardifier;
        view.phase15InitializedPtr = &m_phase15Initialized;
        view.phase25InitializedPtr = &m_phase25Initialized;
        view.phase1InterpPipelinePtr = &m_phase1InterpPipeline;
        view.phase1InterpPipelineLayoutPtr = &m_phase1InterpPipelineLayout;
        view.phase2PipelinePtr = &m_phase2Pipeline;
        view.phase2PipelineLayoutPtr = &m_phase2PipelineLayout;
        view.phase2BeardifierPipelinePtr = &m_phase2BeardifierPipeline;
        view.phase2BeardifierPipelineLayoutPtr = &m_phase2BeardifierPipelineLayout;
        view.phase3PipelinePtr = &m_phase3Pipeline;
        view.phase3PipelineLayoutPtr = &m_phase3PipelineLayout;
        view.set1DescriptorPtr = &m_set1Descriptor;
#if CRUST_GPU_DEBUG_READBACK
        view.lastAquiferBuildResultPtr = &m_lastAquiferBuildResult;
#endif
        return view;
      }

      SectionReadbackView readbackView()
      {
        SectionReadbackView view{};
        view.frameRingPtr = &m_frameRing;
        view.deviceLostPtr = &m_deviceLost;
        view.layoutPtr = &m_layout;
        view.resPtr = &m_defaultRes;
        view.phase15InitializedPtr = &m_phase15Initialized;
        view.biomeGpuExecutorSlot = &m_biomeGpuExecutor;
#if CRUST_GPU_DEBUG_READBACK
        view.densityOutputChannelCountPtr = &m_densityOutputChannelCount;
        view.aquiferGridExecutorSlot = &m_aquiferGridExecutor;
        view.lastAquiferBuildResultPtr = &m_lastAquiferBuildResult;
        view.phase25InitializedPtr = &m_phase25Initialized;
#endif
        return view;
      }

      SectionPipelineResourceView pipelineResourceView()
      {
        SectionPipelineResourceView view{};
        view.set1LayoutPtr = &m_set1Layout;
        view.phase1InterpSetLayoutPtr = &m_phase1InterpSetLayout;
        view.phase2SetLayoutPtr = &m_phase2SetLayout;
        view.phase3SetLayoutPtr = &m_phase3SetLayout;
        view.beardifierSetLayoutPtr = &m_beardifierSetLayout;
        view.phase1InterpPipelineLayoutPtr = &m_phase1InterpPipelineLayout;
        view.phase2PipelineLayoutPtr = &m_phase2PipelineLayout;
        view.phase2BeardifierPipelineLayoutPtr = &m_phase2BeardifierPipelineLayout;
        view.phase3PipelineLayoutPtr = &m_phase3PipelineLayout;
        view.phase1InterpPipelinePtr = &m_phase1InterpPipeline;
        view.phase2PipelinePtr = &m_phase2Pipeline;
        view.phase2BeardifierPipelinePtr = &m_phase2BeardifierPipeline;
        view.phase3PipelinePtr = &m_phase3Pipeline;
        view.phase1InterpShaderModulePtr = &m_phase1InterpShaderModule;
        view.phase2ShaderModulePtr = &m_phase2ShaderModule;
        view.phase2BeardifierShaderModulePtr = &m_phase2BeardifierShaderModule;
        view.phase3ShaderModulePtr = &m_phase3ShaderModule;
        view.commandPoolPtr = &m_commandPool;
        view.descriptorPoolPtr = &m_descriptorPool;
        view.set1DescriptorPtr = &m_set1Descriptor;
        view.resPtr = &m_defaultRes;
        view.noiseDataSSBOPtr = &m_noiseDataSSBO;
        view.splineDataSSBOPtr = &m_splineDataSSBO;
        view.blendedNoiseSSBOPtr = &m_blendedNoiseSSBO;
        view.endIslandSSBOPtr = &m_endIslandSSBO;
        view.perlinSimplexSSBOPtr = &m_perlinSimplexSSBO;
        view.layoutPtr = &m_layout;
        view.configPtr = &m_config;
        view.aquiferNoiseIRsPtr = &m_aquiferNoiseIRs;
        view.oreVeinNoiseIRsPtr = &m_oreVeinNoiseIRs;
        view.climateIRsPtr = &m_climateIRs;
        view.climateIRNoiseOffsetsPtr = &m_climateIRNoiseOffsets;
        view.cacheAnalyzerSlot = &m_cacheAnalyzer;
        view.regionCache2dPoolSlot = &m_regionCache2dPool;
        view.regionPoolSlot = &m_regionPool;
        view.aquiferGridExecutorSlot = &m_aquiferGridExecutor;
        view.biomeGpuExecutorSlot = &m_biomeGpuExecutor;
        view.biomeSearchTreePtr = &m_biomeSearchTree;
        view.interpCacheInfoPtr = &m_interpCacheInfo;
        view.hasBeardifierPtr = &m_hasBeardifier;
        view.enableBlockGenerationFlagPtr = &m_enableBlockGeneration;
        view.initializedFlagPtr = &m_initialized;
        view.phase15InitializedPtr = &m_phase15Initialized;
        view.phase25InitializedPtr = &m_phase25Initialized;
        view.densityOutputChannelCountPtr = &m_densityOutputChannelCount;
        view.blockGenConfigPtr = &m_blockGenConfig;
        view.blockIdsPtr = &m_blockIds;
        return view;
      }

      SectionFrameContextDeps frameContextDeps()
      {
        SectionFrameContextDeps deps{};
        deps.initialized = m_initialized;
        deps.veExecutor = m_veExecutor;
        deps.defaultResources = &m_defaultRes;
        deps.hasBeardifier = m_hasBeardifier;
        deps.aquiferGridExecutor = m_aquiferGridExecutor.get();
        deps.biomeGpuExecutor = m_biomeGpuExecutor.get();
        deps.regionCache2dPool = m_regionCache2dPool;
        deps.regionPool = m_regionPool;
        deps.descriptorPool = m_descriptorPool;
        deps.phase1InterpSetLayout = m_phase1InterpSetLayout;
        deps.phase2SetLayout = m_phase2SetLayout;
        deps.phase3SetLayout = m_phase3SetLayout;
        deps.beardifierSetLayout = m_beardifierSetLayout;
        deps.noiseDataSSBO = &m_noiseDataSSBO;
        return deps;
      }

      /**
       * 设置 Region Cache2D 池 (Region 模式)
       * VE 计算的 Cache2D 和表面高度存储在此池中
       * @param pool Region 池指针，调用者负责生命周期管理
       */
      void setRegionCache2DPool(GpuRegionCache2DPool *pool);

      /**
       * 获取 Region Cache2D 池
       */
      GpuRegionCache2DPool *getRegionCache2DPool() const { return m_regionCache2dPool; }

      /**
       * 设置 VE 执行器指针 (用于三重缓冲中录制 VE dispatch)
       * @param veExecutor VE 执行器指针，调用者负责生命周期管理
       */
      void setVEExecutor(VerticalExistenceGpuExecutor *veExecutor) { m_veExecutor = veExecutor; }

      /**
       * 获取 VE 执行器指针
       */
      VerticalExistenceGpuExecutor *getVEExecutor() const { return m_veExecutor; }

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
       * 设置群系搜索树
       *
       * 用于群系 BVH 搜索。必须在 initialize() 之前调用，
       * 或者在 initialize() 之后调用以覆盖 IR 中的值。
       *
       * @param tree 群系搜索树
       */
      void setBiomeSearchTree(generator::BiomeSearchTree tree);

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
      // Phase 1.5 Biome 輸出處理 (由 BiomeGpuExecutor 處理)
      // ========================================================================

      /**
       * 检查是否启用了 Biome 输出 (Phase 1.5)
       */
      bool isBiomeOutputEnabled() const { return m_phase15Initialized; }

      /**
       * 获取 BiomeGpuExecutor 实例
       */
      BiomeGpuExecutor *getBiomeExecutor() { return m_biomeGpuExecutor.get(); }
      const BiomeGpuExecutor *getBiomeExecutor() const { return m_biomeGpuExecutor.get(); }

      GpuResult readbackBiomeResults(
          size_t sectionCount,
          uint16_t *outPalettes,
          uint8_t *outIndices,
          uint16_t *outPaletteSizes) {
        return m_readback.readbackBiomeResults(
            sectionCount, outPalettes, outIndices, outPaletteSizes);
      }

      GpuResult readbackBiomeResultsRaw(
          size_t sectionCount,
          uint32_t *outBiomes) {
        return m_readback.readbackBiomeResultsRaw(sectionCount, outBiomes);
      }

#if CRUST_GPU_DEBUG_READBACK
      GpuResult readbackDensityResults(
          size_t sectionCount,
          float *outDensity,
          size_t samplesPerSection = 75) {
        return m_readback.readbackDensityResults(
            sectionCount, outDensity, samplesPerSection);
      }

      struct DensityChannelInfo
      {
        uint32_t channelCount;
        uint32_t samplesPerSection;
        size_t channelStride;
        size_t totalFloats;
      };

      DensityChannelInfo getDensityChannelInfo() const;

      GpuResult readbackDensityAllChannels(
          size_t sectionCount,
          float *outData,
          size_t samplesPerSection = 75) {
        return m_readback.readbackDensityAllChannels(
            sectionCount, outData, samplesPerSection);
      }

      size_t debugReadbackInterpCache(float *outData, size_t maxFloats) {
        return m_readback.debugReadbackInterpCache(outData, maxFloats);
      }

      InterpCacheInfo getInterpCacheInfo() const;

      GpuResult debugReadbackAquiferGrid(std::vector<AquiferGridPoint> &outData) {
        return m_readback.debugReadbackAquiferGrid(outData);
      }

      const AquiferGridBuildResult &getLastAquiferBuildResult() const { return m_lastAquiferBuildResult; }

      const FlatTaskBuildResult &getLastFlatTaskBuildResult() const { return m_res->flatTaskResult; }
#endif

    private:
      // ========================================================================
      // Vulkan 资源
      // ========================================================================

#ifdef CRUST_USE_VULKAN
      bool m_initialized = false;
      bool m_deviceLost = false; // GPU 设备丢失状态标志
      SectionGpuExecutorConfig m_config;
      WorldgenBufferLayout m_layout;

      // Descriptor 布局
      VkDescriptorSetLayout m_set1Layout = VK_NULL_HANDLE; // 噪声数据 (静态)

      // Descriptor Pool 和 Sets
      VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSet m_set1Descriptor = VK_NULL_HANDLE; // 噪声数据 (静态)

      // Command Pool 和 Buffer
      VkCommandPool m_commandPool = VK_NULL_HANDLE;

      // ====== 可交換資源 (默認實例 + 活動指標) ======
      MutableGpuResources m_defaultRes;
      MutableGpuResources *m_res = &m_defaultRes;

      // 噪声数据 SSBO (与 VEGpuExecutor 共享格式)
      GpuBuffer m_noiseDataSSBO;
      GpuBuffer m_splineDataSSBO;
      GpuBuffer m_blendedNoiseSSBO;
      GpuBuffer m_endIslandSSBO;
      GpuBuffer m_perlinSimplexSSBO;

      // Region Cache2D 池 - VE 阶段预计算的 Region 数据
      // 包含 Cache2D 和表面高度，支持邻居查询
      GpuRegionCache2DPool *m_regionCache2dPool = nullptr;

      // VE 执行器指针 (用于三重缓冲中录制 VE dispatch)
      VerticalExistenceGpuExecutor *m_veExecutor = nullptr;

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
      uint32_t m_aquiferIRNoiseOffsets[4] = {0};
      uint32_t m_oreVeinIRNoiseOffsets[3] = {0};
      uint32_t m_climateIRNoiseOffsets[6] = {0};

      // ========================================================================
      // 两阶段调度资源
      // NOTE: Phase 1 Cache2D 已移至 VE 阶段 (VerticalExistenceGpuExecutor)
      //       SectionGpuExecutor 直接从 GpuRegionCache2DPool 读取 Cache2D 数据
      // ========================================================================

      /// Phase 2 Shader Module (计算密度，使用 Cache2D)
      VkShaderModule m_phase2ShaderModule = VK_NULL_HANDLE;

      /// Phase 2 Pipeline
      VkPipeline m_phase2Pipeline = VK_NULL_HANDLE;

      /// Phase 2 Descriptor Set Layout
      /// Phase 2 bindings:
      ///   binding 0: DensityConfig UBO
      ///   binding 2: DensityOutput SSBO
      ///   binding 3: Cache2D SSBO (输入, 来自 GpuRegionCache2DPool)
      ///   binding 4: Cache2DLayout UBO
      ///   binding 5: CoordLUT UBO
      VkDescriptorSetLayout m_phase2SetLayout = VK_NULL_HANDLE;

      /// Phase 2 Pipeline Layout (Push Constants: 48 bytes)
      VkPipelineLayout m_phase2PipelineLayout = VK_NULL_HANDLE;

      // Phase 2 Descriptor Set 和 Density SSBO 已移入 MutableGpuResources

      /// Density 輸出 SSBO 的通道數 (1=只有 density, 3=density+veinToggle+veinRidged)
      uint32_t m_densityOutputChannelCount = 1;

      // ========================================================================
      // Beardifier 着色器变体资源 (仅当 IR 含 Beardifier 节点时创建)
      // ========================================================================
      bool m_hasBeardifier = false;

      /// Beardifier 变体 Shader Module (Phase 2 + Beardifier set 2)
      VkShaderModule m_phase2BeardifierShaderModule = VK_NULL_HANDLE;

      /// Beardifier 变体 Pipeline
      VkPipeline m_phase2BeardifierPipeline = VK_NULL_HANDLE;

      /// Beardifier Set 2 Descriptor Set Layout (binding 0: Beardifier SSBO)
      VkDescriptorSetLayout m_beardifierSetLayout = VK_NULL_HANDLE;

      /// Beardifier 变体 Pipeline Layout (Set 0 + Set 1 + Set 2)
      VkPipelineLayout m_phase2BeardifierPipelineLayout = VK_NULL_HANDLE;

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
      ///   binding 3: Cache2DPool SSBO (来自 GpuRegionCache2DPool)
      ///   binding 4: GlobalConfig UBO (NoiseSettings 等)
      VkDescriptorSetLayout m_phase1InterpSetLayout = VK_NULL_HANDLE;

      /// Phase 1 Interp 独立的 Pipeline Layout
      VkPipelineLayout m_phase1InterpPipelineLayout = VK_NULL_HANDLE;

      // Phase 1 Interp Descriptor Set, Task/PrefixSum/Indirect/GlobalConfig/InterpCache/ColumnInfo/CacheAllInCell
      // SSBOs 已移入 MutableGpuResources

      /// Interpolated 缓存布局信息 (用於 Debug 讀回)
      InterpCacheInfo m_interpCacheInfo;

      // ========================================================================
      // Phase 2 扁平化资源 (SectionDensityTask + Indirect Dispatch)
      // ========================================================================

      // Phase 2 Task/PrefixSum/Indirect/GlobalConfig SSBOs 已移入 MutableGpuResources

      /// Phase 2 扁平化 Descriptor Set Layout
      VkDescriptorSetLayout m_phase2FlatSetLayout = VK_NULL_HANDLE;

      /// Phase 2 扁平化 Pipeline Layout
      VkPipelineLayout m_phase2FlatPipelineLayout = VK_NULL_HANDLE;

      // FlatTaskBuildResult m_flatTaskResult 已移入 MutableGpuResources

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

      // Phase 3 Descriptor Set, Block Output, Task/PrefixSum/Indirect SSBOs
      // 已移入 MutableGpuResources

      /// Phase 3 方塊 ID 配置
      BlockGenBlockIds m_blockIds;

      /// Phase 3 配置
      BlockGenConfig m_blockGenConfig;

      /// 是否啟用 Phase 3 方塊生成
      bool m_enableBlockGeneration = false;

      /// 外部 Region Pool 引用 (由 WorldContext 提供)
      /// 仅当 useAquiferRegionCache = true 时使用
      class GpuRegionCache2DPool *m_regionPool = nullptr;

      // ========================================================================
      // Phase 2.5 Aquifer Grid 執行器
      // ========================================================================

      /// Phase 2.5 Aquifer Grid 執行器實例
      std::unique_ptr<AquiferGridGpuExecutor> m_aquiferGridExecutor;

      /// Phase 2.5 是否已初始化
      bool m_phase25Initialized = false;

      // ========================================================================
      // Phase 1.5 Biome 執行器
      // ========================================================================

      /// Phase 1.5 Biome 執行器實例
      std::unique_ptr<BiomeGpuExecutor> m_biomeGpuExecutor;

      /// Phase 1.5 是否已初始化
      bool m_phase15Initialized = false;

      /// Biome Search Tree (從 DensityIR 複製，用於 Phase 1.5 初始化)
      generator::BiomeSearchTree m_biomeSearchTree;

      // Note: 不需要 m_lastBiomeBuildResult，因為任務數據現在在 m_flatTaskResult 中

#if CRUST_GPU_DEBUG_READBACK
      /// [DEBUG] 最近一次 Phase 2.5 的任務構建結果 (用於解析讀回數據)
      AquiferGridBuildResult m_lastAquiferBuildResult;
#endif

      // ========================================================================
      // 三重緩衝 (Triple Buffering) 資源
      // ========================================================================

      SectionFrameRing m_frameRing;

      /// 命令錄製器 (Phase 2 Step 3: 独立类)
      SectionCommandRecorder m_commandRecorder{commandRecorderView()};

      /// 回讀處理器 (Phase 2 Step 4: 独立类)
      SectionReadback m_readback{readbackView()};

      /// 管線資源創建 (Phase 2 Step 5: 独立类)
      SectionPipelineResources m_pipelineResources{pipelineResourceView()};

      /// 銷毀所有幀資源
      void destroyFrameContexts()
      {
        m_frameRing.destroyFrameContexts(frameContextDeps());
      }
#endif
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_SECTION_GPU_EXECUTOR_H
