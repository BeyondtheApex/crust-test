/**
 * @file GpuGeneratorContext.h
 * @brief Per-World GPU 生成器上下文
 *
 * GpuGeneratorContext 是每个 World 独立的 GPU 生成器：
 * 1. 管理 VE 预计算队列 (Queue A)
 * 2. 管理 Section 生成队列 (Queue B)
 * 3. 协调 Ring Buffer 和完成追踪
 *
 * 设计原则：
 * - Per-World 隔离：每个 World 有独立的资源
 * - 与 WorldContext 集成
 * - 共享 Vulkan 硬件资源 (通过 VulkanCore 单例)
 */

#pragma once

#include "GpuCommon.h"
#include "RingBufferManager.h"
#include "CompletionTracker.h"
#include "SyncBridge.h"

#ifdef CRUST_USE_VULKAN

#include <memory>
#include <vector>
#include <span>
#include <unordered_map>

// 前向声明
namespace crust
{
  namespace generator
  {
    class DensityIR;
  }
  namespace gpu
  {
    class VerticalExistenceGpuExecutor;
    class SectionGpuExecutor;
    class GpuRegionCache2DPool;
  }
}

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 任务坐标类型
    // ============================================================================

    struct ChunkCoord
    {
      int32_t x;
      int32_t z;
    };

    struct SectionCoord
    {
      int32_t x;
      int32_t y;
      int32_t z;
    };

    // ============================================================================
    // VE 预计算结果
    // ============================================================================

    /**
     * @brief VE 预计算结果 (每 Chunk)
     *
     * 包含粗粒度存在性 Bitmask (256 bits = 32 bytes)
     */
    struct VerticalExistenceResult
    {
      uint64_t coarseExistMask[4]; // 256 bits, 1 bit per Section
      bool valid = false;
    };

    // ============================================================================
    // Section 生成任务类型 (GpuGeneratorContext 内部使用)
    // 注意: 与 section/Section.h 中的 SectionTaskType 不同
    // ============================================================================

    enum class SectionGenTaskType : uint8_t
    {
      SKY = 0,                // 天空 - 跳过 NOISE
      DEEP_UNDERGROUND = 1,   // 深层地下 - 简化 Aquifer
      SURFACE_NORMAL = 2,     // 表面普通 - 完整处理
      SURFACE_STRUCT = 3,     // 表面结构 - 需要 Beardifier
      UNDERGROUND_STRUCT = 4, // 地下结构 - 需要 Beardifier
    };

    // ============================================================================
    // Section 生成结果
    // ============================================================================

    struct SectionGenerateResult
    {
      SectionCoord coord;
      bool success = false;
      // 结果数据通过 Ring Buffer 读取
    };

    // ============================================================================
    // 配置
    // ============================================================================

    struct GpuGeneratorConfig
    {
      // VE 预计算配置
      uint32_t veRingSize = 3;   // VE Ring Buffer 槽位数
      uint32_t veBatchSize = 64; // VE 每批处理的 Chunk 数

      // Section 生成配置
      uint32_t sectionRingSize = 4;   // Section Ring Buffer 槽位数
      uint32_t sectionBatchSize = 64; // Section 每批处理数

      // 完成追踪
      uint32_t maxPendingVETasks = 128;      // 最大待处理 VE 任务
      uint32_t maxPendingSectionTasks = 256; // 最大待处理 Section 任务
    };

    // ============================================================================
    // GPU 生成器上下文
    // ============================================================================

    /**
     * @brief Per-World GPU 生成器上下文
     *
     * 使用流程：
     * 1. 构造时传入 worldId 和 DensityIR
     * 2. 调用 submitVEBatch() 提交 VE 预计算
     * 3. 每 tick 调用 pollVECompletions() 获取完成的 VE
     * 4. 根据 VE 结果分类，调用 submitSectionTask()
     * 5. 每 tick 调用 pollSectionCompletions() 获取完成的 Section
     */
    class GpuGeneratorContext
    {
    public:
      /**
       * @brief 构造函数
       * @param worldId 世界 ID
       * @param config 配置
       */
      explicit GpuGeneratorContext(int worldId, const GpuGeneratorConfig &config = {});

      ~GpuGeneratorContext();

      // 禁止拷贝
      GpuGeneratorContext(const GpuGeneratorContext &) = delete;
      GpuGeneratorContext &operator=(const GpuGeneratorContext &) = delete;

      /**
       * @brief 初始化 (使用完整的 VE IR 数组)
       * @param ir 编译后的主密度函数 IR (用于 Section 生成)
       * @param veIRs VE 专用 IR 数组，包含 VerticalExistenceGpuExecutor::IR_COUNT (11) 个 IR:
       *   - [0-7]: 8 个 2D 噪声 (TEMPERATURE, HUMIDITY, CONTINENTALNESS, EROSION, RIDGES, SHIFT_X, SHIFT_Z, OFFSET)
       *   - [8]: initialDensity (3D, 用于表面高度估算)
       *   - [9]: lavaNoise (保留)
       *   - [10]: floodedness (保留)
       * @return 操作结果
       */
      GpuResult initialize(const generator::DensityIR &ir, const generator::DensityIR *veIRs[11]);

      /**
       * @brief 关闭并释放资源
       */
      void shutdown();

      /**
       * @brief 检查是否已初始化
       */
      bool isInitialized() const { return m_initialized; }

      /**
       * @brief 获取世界 ID
       */
      int getWorldId() const { return m_worldId; }

      // ========================================================================
      // 队列 A: VE 预计算
      // ========================================================================

      /**
       * @brief 提交 VE 预计算批次
       *
       * @param chunks Chunk 坐标数组
       * @return 批次 ID，失败返回 0
       */
      uint64_t submitVEBatch(std::span<const ChunkCoord> chunks);

      /**
       * @brief 轮询完成的 VE 批次
       *
       * @param outBatchIds 输出完成的批次 ID 列表
       * @return 完成的批次数量
       */
      size_t pollVECompletions(std::vector<uint64_t> &outBatchIds);

      /**
       * @brief 获取 VE 结果
       *
       * @param chunk Chunk 坐标
       * @return VE 结果，未完成返回 invalid
       */
      VerticalExistenceResult getVEResult(ChunkCoord chunk) const;

      /**
       * @brief 检查 VE 是否已完成
       */
      bool isVECompleted(ChunkCoord chunk) const;

      // ========================================================================
      // 队列 B: Section 生成
      // ========================================================================

      /**
       * @brief 提交 Section 生成任务
       *
       * @param coord Section 坐标
       * @param type 任务类型
       * @return 任务 ID，失败返回 0
       */
      uint64_t submitSectionTask(SectionCoord coord, SectionGenTaskType type);

      /**
       * @brief 批量提交 Section 任务
       *
       * @param coords Section 坐标数组
       * @param types 任务类型数组
       * @return 第一个任务 ID，失败返回 0
       */
      uint64_t submitSectionTasks(
          std::span<const SectionCoord> coords,
          std::span<const SectionGenTaskType> types);

      /**
       * @brief 轮询完成的 Section
       *
       * @param outResults 输出结果列表
       * @return 完成的任务数量
       */
      size_t pollSectionCompletions(std::vector<SectionGenerateResult> &outResults);

      /**
       * @brief 获取 Section 方块数据指针
       *
       * 返回 Ring Buffer 中的映射指针，有效期直到下次该槽位被复用。
       *
       * @param coord Section 坐标
       * @return 方块数据指针 (4096 uint16_t)，失败返回 nullptr
       */
      const uint16_t *getSectionBlocks(SectionCoord coord) const;

      /**
       * @brief 获取 Section Biome 数据指针
       *
       * @param coord Section 坐标
       * @return Biome 索引数据指针 (64 bytes)，失败返回 nullptr
       */
      const uint8_t *getSectionBiomes(SectionCoord coord) const;

      // ========================================================================
      // 状态查询
      // ========================================================================

      /**
       * @brief 获取待处理的 VE 任务数量
       */
      size_t getPendingVECount() const;

      /**
       * @brief 获取待处理的 Section 任务数量
       */
      size_t getPendingSectionCount() const;

      /**
       * @brief 强制等待所有任务完成 (用于关闭/同步)
       */
      void waitIdle();

    private:
      bool m_initialized = false;
      int m_worldId;
      GpuGeneratorConfig m_config;

      // ========================================================================
      // GPU Executor 实例
      // ========================================================================

      /// VE 预计算执行器 (Region 模式)
      std::unique_ptr<VerticalExistenceGpuExecutor> m_veExecutor;

      /// Section 生成执行器
      std::unique_ptr<SectionGpuExecutor> m_sectionExecutor;

      /// Region Cache2D Pool (VE 和 Section 共享)
      std::unique_ptr<GpuRegionCache2DPool> m_regionCache2dPool;

      // ========================================================================
      // Ring Buffer 和 Completion Tracker
      // ========================================================================

      // VE 预计算资源
      std::unique_ptr<RingBufferManager> m_veRingBuffer;
      std::unique_ptr<CompletionTracker> m_veCompletionTracker;

      // Section 生成资源
      std::unique_ptr<RingBufferManager> m_sectionRingBuffer;
      std::unique_ptr<CompletionTracker> m_sectionCompletionTracker;

      // Timeline Semaphore
      std::unique_ptr<TimelineSemaphoreWrapper> m_timelineSemaphore;

      // VE 结果缓存 (Chunk 坐标 -> 结果)
      mutable std::mutex m_veCacheMutex;
      std::unordered_map<uint64_t, VerticalExistenceResult> m_veResultCache;

      // Section 结果映射
      mutable std::mutex m_sectionMutex;
      std::unordered_map<uint64_t, uint32_t> m_sectionSlotMap; // coord hash -> slot index

      // Command Buffer 管理
      VkCommandPool m_commandPool = VK_NULL_HANDLE;
      std::vector<VkCommandBuffer> m_commandBuffers;
      uint32_t m_nextCommandBuffer = 0;

      // ========================================================================
      // 内部方法
      // ========================================================================

      GpuResult createCommandResources();
      void destroyCommandResources();

      VkCommandBuffer acquireCommandBuffer();
      void resetCommandBuffers();

      static uint64_t hashChunkCoord(ChunkCoord coord);
      static uint64_t hashSectionCoord(SectionCoord coord);

      /// 确保所需的 Region 已计算完成
      /// @return true = 所有 Region 已就绪, false = 需要等待 VE 完成
      bool ensureRegionsReady(std::span<const SectionCoord> coords);
    };

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
