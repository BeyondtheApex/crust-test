/**
 * @file VerticalExistenceGpuExecutor.h
 * @brief GPU 垂直存在性扫描执行器 (简化版)
 *
 * 负责在 GPU 上执行：
 * - 使用 2D 噪声 + Spline 快速估算表面高度
 * - Section 任务分类 (AquiferType + PositionType)
 *
 * 支持两种模式:
 * - 单 Chunk 模式: 每次处理 1 个 Chunk (向后兼容)
 * - Region 模式: 每次处理 3×3 = 9 个 Chunk (用于邻居查询)
 */

#ifndef CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H
#define CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H

#include "gpu/GpuCommon.h"
#include "gpu/VerticalExistenceMap.h"
#include "gpu/vertical_existence_config.h"
#include "gpu/ResourceSystem.h" // For GpuBuffer
#include "gpu/IRCacheAnalyzer.h"

#ifdef CRUST_USE_VULKAN
#include <vulkan/vulkan.h>
#endif

#include <string>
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
    class GpuRegionCache2DPool;

    // ============================================================================
    // Region 常量 (与 GpuRegionCache2DPool.h 保持一致)
    // ============================================================================

    /// Region 边长 (4 Chunks)
    constexpr int32_t VE_REGION_SIZE = 4;

    /// Region 内 Chunk 数量 (4×4 = 16)
    constexpr uint32_t VE_CHUNKS_PER_REGION = VE_REGION_SIZE * VE_REGION_SIZE;

    /// 每 Chunk 的表面高度采样点 (4×4 QuartPos)
    constexpr uint32_t VE_SURFACE_HEIGHTS_PER_CHUNK = 16;

    /// 向下取整除法 (正确处理负数)
    inline constexpr int32_t veFloorDiv(int32_t a, int32_t b)
    {
      return (a >= 0) ? (a / b) : ((a - b + 1) / b);
    }

    /// 向下取整取模 (结果始终非负)
    inline constexpr int32_t veFloorMod(int32_t a, int32_t b)
    {
      return ((a % b) + b) % b;
    }

    // ============================================================================
    // 配置结构
    // ============================================================================

    /**
     * @struct VerticalExistenceExecutorConfig
     * @brief 垂直存在性扫描执行器配置
     *
     * 注意: 所有字段必须由 WorldgenPipelineSpec 派生后显式设置，无默认值
     */
    struct VerticalExistenceExecutorConfig
    {
      /// 世界最小 Y (方块) - 必須設置
      int32_t minWorldY;

      /// 世界最大 Y (方块) - 必須設置
      int32_t maxWorldY;

      /// 海平面高度 - 必須設置
      int32_t seaLevel;

      /// 最大批处理 Region 数量 (每 Region = 9 Chunks)
      int32_t maxBatchSize = 64;
    };

    /**
     * @struct VerticalExistenceRequest
     * @brief VE 请求 - Region 模式 (一次处理 4×4 = 16 Chunks)
     *
     * Region 坐标 = floorDiv(chunkX/Z, 4)
     * 一个 Region 包含 16 个 Chunk，对齐到 4 的倍数边界
     */
    struct VerticalExistenceRequest
    {
      /// Region 坐标 (regionX = floorDiv(chunkX, 4))
      int32_t regionX;
      int32_t regionZ;

      /// Region Pool slot 索引 (由调用者预分配)
      /// VE 会直接写入 Cache2D 和表面高度到此 slot
      int32_t regionSlot;

      /// 16 个 Chunk 的输出数据指针 (由调用者分配)
      /// 布局: outputs[localZ * 4 + localX], localX/Z ∈ [0,3]
      VerticalExistenceData *outputs[VE_CHUNKS_PER_REGION];

      /// 从 Chunk 坐标创建 Region 请求
      static VerticalExistenceRequest fromChunk(int32_t chunkX, int32_t chunkZ, int32_t slot)
      {
        VerticalExistenceRequest req;
        req.regionX = veFloorDiv(chunkX, VE_REGION_SIZE);
        req.regionZ = veFloorDiv(chunkZ, VE_REGION_SIZE);
        req.regionSlot = slot;
        for (int i = 0; i < VE_CHUNKS_PER_REGION; i++)
        {
          req.outputs[i] = nullptr;
        }
        return req;
      }

      /// 获取此 Region 的基准 Chunk 坐标 (左下角)
      int32_t baseChunkX() const { return regionX * VE_REGION_SIZE; }
      int32_t baseChunkZ() const { return regionZ * VE_REGION_SIZE; }
    };

    // ============================================================================
    // GPU UBO 结构 (与 Shader 保持一致)
    // ============================================================================

    /**
     * @struct VerticalScanParamsUBO
     * @brief Region VE 参数 UBO
     */
    struct alignas(16) VerticalScanParamsUBO
    {
      int32_t regionX; // Region 坐标
      int32_t regionZ;
      int32_t regionSlot; // Region Pool slot 索引
      int32_t minWorldY;  // 世界最小 Y
      int32_t maxWorldY;  // 世界最大 Y
      int32_t seaLevel;   // 海平面高度
      int32_t padding[2]; // 对齐填充到 32 bytes
    };

    // ============================================================================
    // GPU 执行器类
    // ============================================================================

    /**
     * @class VerticalExistenceGpuExecutor
     * @brief GPU 垂直存在性扫描执行器 (Region 模式)
     *
     * 每次处理一个 Region (3×3 = 9 Chunks):
     * - 计算 9 Chunks 的 Cache2D (7+N 噪声 × 25 采样点)
     * - 计算 9 Chunks 的表面高度 (4×4 QuartPos = 16 个)
     *
     * 生命周期：
     * 1. 创建实例
     * 2. 调用 initialize() 初始化 Vulkan 资源
     * 3. 多次调用 execute() 处理 Chunk 批次
     * 4. 调用 shutdown() 释放资源
     */
    class VerticalExistenceGpuExecutor
    {
    public:
      /// VE IR 类型索引 - 7 个 2D 噪声 + 3 个其他
      /// 2D 噪声 (用于 Cache2DGrid, 与 NoiseTypeHint 对应)
      static constexpr int IR_TEMPERATURE = 0;     ///< 温度 (2D)
      static constexpr int IR_HUMIDITY = 1;        ///< 湿度/vegetation (2D)
      static constexpr int IR_CONTINENTALNESS = 2; ///< 大陆性 (2D)
      static constexpr int IR_EROSION = 3;         ///< 侵蚀 (2D)
      static constexpr int IR_RIDGES = 4;          ///< 山脊/weirdness (2D)
      static constexpr int IR_SHIFT_X = 5;         ///< 偏移 X (2D)
      static constexpr int IR_SHIFT_Z = 6;         ///< 偏移 Z (2D)
      /// 其他 IR
      static constexpr int IR_PRELIMINARY_SURFACE_LEVEL = 7; ///< 表面高度 (2D, 包含 FindTopSurface)
      static constexpr int IR_LAVA_NOISE = 8;                ///< 熔岩噪声 (保留)
      static constexpr int IR_FLOODEDNESS = 9;               ///< 淹没度 (保留)
      static constexpr int IR_COUNT = 10;
      /// 标准 2D 噪声数量 (用于 Cache2DGrid 标准部分)
      static constexpr int IR_2D_COUNT = 7;

      VerticalExistenceGpuExecutor() = default;
      ~VerticalExistenceGpuExecutor();

      // 禁止拷贝
      VerticalExistenceGpuExecutor(const VerticalExistenceGpuExecutor &) = delete;
      VerticalExistenceGpuExecutor &operator=(const VerticalExistenceGpuExecutor &) = delete;

      /**
       * 初始化执行器 (使用多个 VE 专用 IR)
       * @param veIRs VE 专用 IR 数组，包含 IR_COUNT (10) 个 IR:
       *   - [0-6]: 7 个 2D 噪声 (TEMPERATURE, HUMIDITY, CONTINENTALNESS, EROSION, RIDGES, SHIFT_X, SHIFT_Z)
       *   - [7]: preliminarySurfaceLevel (2D, 包含 FindTopSurface, 用于精确表面高度计算)
       *   - [8]: lavaNoise (保留)
       *   - [9]: floodedness (保留)
       * @param config 配置参数
       * @return 成功返回 Success
       */
      GpuResult initialize(const generator::DensityIR *veIRs[IR_COUNT],
                           const VerticalExistenceExecutorConfig &config);

      /**
       * 执行 Region VE (一次处理 3×3 = 9 Chunks)
       *
       * 计算:
       * - 9 Chunks 的 Cache2D (7+N 噪声 × 25 采样点)
       * - 9 Chunks 的表面高度 (4×4 QuartPos = 16 个)
       *
       * @param requests Region 请求数组
       * @param count Region 数量
       * @return 成功返回 Success
       */
      GpuResult execute(const VerticalExistenceRequest *requests, size_t count);

      /**
       * 设置 Region Cache2D Pool 用于直接写入
       * @param regionPoolBuffer Region Pool 的 VkBuffer
       * @param slotSizeBytes 单个 Region Slot 大小
       */
      void setRegionCache2DPool(VkBuffer regionPoolBuffer, size_t slotSizeBytes);

      /**
       * 设置 Region Cache2D Pool (高级接口 - 自动获取 Buffer)
       * @param pool Region Pool 指针
       */
      void setRegionCache2DPool(GpuRegionCache2DPool *pool);

      /**
       * 设置缓存分析结果 (必须在 initialize() 之前调用)
       * @param analysis 全局缓存分析结果 (生命周期必须长于 VE Executor)
       * @param irSet IR 集合 (用于获取源 IR 编译子树)
       */
      void setCacheAnalysis(const Cache2DAnalysisResult *analysis, const IRSet &irSet);

      /**
       * 获取自定义 Cache2D 噪声数量 (从分析结果)
       */
      uint32_t getCustomCache2DCount() const;

      /**
       * 同步等待所有操作完成
       */
      void waitIdle();

      /**
       * 释放所有资源
       */
      void shutdown();

      /**
       * 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      // ========================================================================
      // 异步执行接口 (用于 GpuGeneratorContext 集成)
      // ========================================================================

      /**
       * 获取分类 Pipeline
       */
      VkPipeline getClassifyPipeline() const { return m_classifyPipeline; }

      /**
       * 获取分类 Pipeline Layout
       */
      VkPipelineLayout getClassifyPipelineLayout() const { return m_classifyPipelineLayout; }

      /**
       * 获取分类 Descriptor Set Layout
       */
      VkDescriptorSetLayout getClassifyDescSetLayout() const { return m_classifyDescSetLayout; }

      /**
       * 执行 Region 分类计算 (Region 模式)
       *
       * 同步执行，等待 GPU 完成并回读结果。
       * 每个 VerticalExistenceRequest 对应一个 3×3 Chunks 的 Region。
       *
       * @param requests Region 请求数组
       * @param count 请求数量
       * @return 操作结果
       */
      GpuResult executeClassify(const VerticalExistenceRequest *requests, size_t count);

      // ========================================================================
      // 三重緩衝整合接口 (錄製到外部 Command Buffer)
      // ========================================================================

      /**
       * @brief 創建 per-frame VE 資源 (params buffer + descriptor set)
       *
       * @param paramsBuffer 外部 params buffer (由 FrameContext 持有)
       * @param outDescSet 輸出: 為此 params buffer 創建的 descriptor set
       * @return 操作結果
       */
      GpuResult createFrameVEDescriptorSet(VkBuffer paramsBuffer, VkDescriptorSet &outDescSet);

      /**
       * @brief 錄製 VE dispatch 到外部 Command Buffer (不 submit，不 readback)
       *
       * 只錄製 vkCmdBindPipeline + vkCmdBindDescriptorSets + vkCmdDispatch。
       * 調用者負責 submit 和同步。
       *
       * @param cmdBuf 外部 Command Buffer (已 vkBeginCommandBuffer)
       * @param veDescSet 由 createFrameVEDescriptorSet 創建的 descriptor set
       * @param paramsBuffer 已填充好的 params buffer
       * @param regionCount 本次 dispatch 的 Region 數量
       * @return 操作結果
       */
      GpuResult recordDispatch(VkCommandBuffer cmdBuf,
                               VkDescriptorSet veDescSet,
                               size_t regionCount);

      /**
       * @brief 獲取 Noise Descriptor Set (只讀, 可跨幀共享)
       */
      VkDescriptorSet getNoiseDescriptorSet() const { return m_noiseDescSet; }

      /**
       * @brief 獲取 VE maxBatchSize
       */
      int32_t getMaxBatchSize() const { return m_config.maxBatchSize; }

      /**
       * @brief 獲取 Descriptor Pool (用於外部釋放 per-frame descriptor sets)
       */
      VkDescriptorPool getDescriptorPool() const { return m_descriptorPool; }

    private:
      // ========================================================================
      // 初始化辅助方法
      // ========================================================================

      GpuResult createDescriptorSetLayouts();
      GpuResult createPipelineLayouts();
      GpuResult compileClassifyShader(); // 使用存储的 m_veIRs
      GpuResult createBuffers();
      GpuResult uploadStaticData(); // 上传噪声数据 (使用合并 IR)
      GpuResult allocateDescriptorSets();
      GpuResult createCommandResources();

      /**
       * 从 IRSet 合并所有 IR 的噪声数据
       * 使用分析器设置的 m_irSet，合并所有相关 IR
       * 必须先调用 setCacheAnalysis()
       */
      std::unique_ptr<generator::DensityIR> createMergedNoiseIRFromAnalysis();

      // ========================================================================
      // Shader 代码生成
      // ========================================================================

      std::string generateClassifyShader(); // Region 模式 Shader

      // ========================================================================
      // 执行辅助方法 (内部使用)
      // ========================================================================

      GpuResult readbackResults(const VerticalExistenceRequest *requests, size_t count);

      // ========================================================================
      // 成员变量
      // ========================================================================

      bool m_initialized = false;
      VerticalExistenceExecutorConfig m_config;

      // VE 专用 IR 存储
      const generator::DensityIR *m_veIRs[IR_COUNT] = {nullptr};

      // 缓存分析结果 (全局统一分析)
      const Cache2DAnalysisResult *m_cache2dAnalysis = nullptr;
      IRSet m_irSet; // IR 集合副本 (用于编译子树)

      // 合并噪声数据的 IR (用于 Shader 编译和噪声上传)
      std::unique_ptr<generator::DensityIR> m_mergedNoiseIR;

      // 每个 VE IR 在合并 noiseData 中的偏移量
      // 用于编译各个 IR 函数时的噪声索引映射
      uint32_t m_veIRNoiseOffsets[IR_COUNT] = {0};

#ifdef CRUST_USE_VULKAN
      // Vulkan 资源
      VkDescriptorSetLayout m_classifyDescSetLayout = VK_NULL_HANDLE;
      VkDescriptorSetLayout m_noiseDescSetLayout = VK_NULL_HANDLE; // 噪声数据
      VkPipelineLayout m_classifyPipelineLayout = VK_NULL_HANDLE;
      VkPipeline m_classifyPipeline = VK_NULL_HANDLE;

      // Buffers
      VkBuffer m_paramsBuffer = VK_NULL_HANDLE;
      VkBuffer m_classifyOutputBuffer = VK_NULL_HANDLE;
      VkBuffer m_stagingBuffer = VK_NULL_HANDLE;

      // Region Pool buffer (外部拥有，VE 直接写入)
      VkBuffer m_regionPoolBuffer = VK_NULL_HANDLE;
      size_t m_regionSlotSizeBytes = 0;
      GpuRegionCache2DPool *m_regionCache2dPool = nullptr; // 高级接口指针

      // Set 1 Buffers (噪声数据 - 使用 GpuBuffer 结构)
      GpuBuffer m_noiseDataSSBO;     // Binding 0 - NormalNoise 数据
      GpuBuffer m_splineDataSSBO;    // Binding 1 - 样条数据
      GpuBuffer m_blendedNoiseSSBO;  // Binding 2 - BlendedNoise 数据
      GpuBuffer m_endIslandSSBO;     // Binding 3 - EndIsland 数据
      GpuBuffer m_perlinSimplexSSBO; // Binding 4 - PerlinSimplex 数据

      // VMA allocations
      VmaAllocation m_paramsAlloc = VK_NULL_HANDLE;
      VmaAllocation m_classifyOutputAlloc = VK_NULL_HANDLE;
      VmaAllocation m_stagingAlloc = VK_NULL_HANDLE;

      // Descriptor
      VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
      VkDescriptorSet m_classifyDescSet = VK_NULL_HANDLE;
      VkDescriptorSet m_noiseDescSet = VK_NULL_HANDLE;

      // Command
      VkCommandPool m_commandPool = VK_NULL_HANDLE;
      VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
      VkFence m_fence = VK_NULL_HANDLE;
#endif
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_GPU_EXECUTOR_H
