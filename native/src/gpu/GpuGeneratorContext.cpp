/**
 * @file GpuGeneratorContext.cpp
 * @brief Per-World GPU 生成器上下文实现
 */

#include "gpu/GpuGeneratorContext.h"

#ifdef CRUST_USE_VULKAN

#include "gpu/VulkanCore.h"
#include "gpu/ResourceSystem.h"
#include "gpu/VerticalExistenceGpuExecutor.h"
#include "gpu/SectionGpuExecutor.h"
#include "gpu/GpuRegionCache2DPool.h"
#include "gpu/SectionSchedulingHelper.h"
#include "generator/density_ir.h"

namespace crust
{
  namespace gpu
  {

    // ============================================================================
    // 常量
    // ============================================================================

    // VE 输出: 每 Chunk 32 bytes (256 bits) + 4 bytes 完成标记
    static constexpr size_t VE_OUTPUT_PER_CHUNK = 32 + 4;

    // Section 输出常量直接从 SectionGpuExecutor.h 使用

    // ============================================================================
    // 构造与析构
    // ============================================================================

    GpuGeneratorContext::GpuGeneratorContext(int worldId, const GpuGeneratorConfig &config)
        : m_worldId(worldId), m_config(config)
    {
      GPU_LOG_INFO("[GpuGeneratorContext] Creating for world %d", worldId);
    }

    GpuGeneratorContext::~GpuGeneratorContext()
    {
      if (m_initialized)
      {
        shutdown();
      }
    }

    // ============================================================================
    // 初始化
    // ============================================================================

    GpuResult GpuGeneratorContext::initialize(const generator::DensityIR &ir, const generator::DensityIR *veIRs[11])
    {
      if (m_initialized)
      {
        GPU_LOG_WARN("[GpuGeneratorContext] Already initialized for world %d", m_worldId);
        return GpuResult::Success;
      }

      GPU_LOG_INFO("[GpuGeneratorContext] Initializing for world %d...", m_worldId);

      GpuResult result;

      // 1. 创建 Timeline Semaphore
      m_timelineSemaphore = std::make_unique<TimelineSemaphoreWrapper>();
      result = m_timelineSemaphore->initialize(0);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create timeline semaphore");
        shutdown();
        return result;
      }

      // 2. 创建 VE Ring Buffer
      RingBufferConfig veRingConfig{};
      veRingConfig.ringSize = m_config.veRingSize;
      veRingConfig.bufferSize = m_config.veBatchSize * VE_OUTPUT_PER_CHUNK;
      veRingConfig.usage = BufferUsage::StorageBuffer | BufferUsage::HostVisible;
      veRingConfig.debugName = "VE_RingBuffer";

      m_veRingBuffer = std::make_unique<RingBufferManager>();
      result = m_veRingBuffer->initialize(veRingConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create VE ring buffer");
        shutdown();
        return result;
      }

      // 3. 创建 VE 完成追踪器
      CompletionTrackerConfig veTrackerConfig{};
      veTrackerConfig.maxConcurrentTasks = m_config.maxPendingVETasks;

      m_veCompletionTracker = std::make_unique<CompletionTracker>();
      result = m_veCompletionTracker->initialize(veTrackerConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create VE completion tracker");
        shutdown();
        return result;
      }

      // 4. 创建 Section Ring Buffer
      RingBufferConfig sectionRingConfig{};
      sectionRingConfig.ringSize = m_config.sectionRingSize;
      sectionRingConfig.bufferSize = m_config.sectionBatchSize * SECTION_OUTPUT_SIZE;
      sectionRingConfig.usage = BufferUsage::StorageBuffer | BufferUsage::HostVisible;
      sectionRingConfig.debugName = "Section_RingBuffer";

      m_sectionRingBuffer = std::make_unique<RingBufferManager>();
      result = m_sectionRingBuffer->initialize(sectionRingConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create section ring buffer");
        shutdown();
        return result;
      }

      // 5. 创建 Section 完成追踪器
      CompletionTrackerConfig sectionTrackerConfig{};
      sectionTrackerConfig.maxConcurrentTasks = m_config.maxPendingSectionTasks;

      m_sectionCompletionTracker = std::make_unique<CompletionTracker>();
      result = m_sectionCompletionTracker->initialize(sectionTrackerConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create section completion tracker");
        shutdown();
        return result;
      }

      // 6. 创建 Command 资源
      result = createCommandResources();
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create command resources");
        shutdown();
        return result;
      }

      // 7. 创建 Region Cache2D Pool
      // 配置: 32 个 Region Slot, 足够覆盖多个批次
      // 默认 7 个标准噪声类型 (temperature, humidity, continentalness, erosion, ridges, shiftX, shiftZ)
      m_regionCache2dPool = std::make_unique<GpuRegionCache2DPool>();
      if (!m_regionCache2dPool->initialize(32, 0))
      { // 32 slots, 0 custom noises
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create Region Cache2D Pool");
        shutdown();
        return GpuResult::ErrorBufferAllocationFailed;
      }

      // 8. 创建 VE Executor (Region 模式)
      VerticalExistenceExecutorConfig veConfig{};
      // 使用默认配置

      m_veExecutor = std::make_unique<VerticalExistenceGpuExecutor>();

      // 使用调用者提供的完整 VE IR 数组
      result = m_veExecutor->initialize(veIRs, veConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to initialize VE Executor");
        shutdown();
        return result;
      }
      m_veExecutor->setRegionCache2DPool(m_regionCache2dPool.get());

      // 9. 创建 Section Executor
      SectionGpuExecutorConfig sectionConfig{};
      // 使用默认配置

      m_sectionExecutor = std::make_unique<SectionGpuExecutor>();
      result = m_sectionExecutor->initialize(ir, sectionConfig);
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to initialize Section Executor");
        shutdown();
        return result;
      }
      m_sectionExecutor->setRegionCache2DPool(m_regionCache2dPool.get());

      m_initialized = true;
      GPU_LOG_INFO("[GpuGeneratorContext] Initialized successfully for world %d", m_worldId);
      return GpuResult::Success;
    }

    void GpuGeneratorContext::shutdown()
    {
      if (!m_initialized && !m_timelineSemaphore)
        return;

      GPU_LOG_INFO("[GpuGeneratorContext] Shutting down for world %d...", m_worldId);

      // 等待所有任务完成
      waitIdle();

      // 销毁 Command 资源
      destroyCommandResources();

      // 销毁 Executor (先销毁, 因为它们引用 Pool)
      if (m_sectionExecutor)
      {
        m_sectionExecutor->shutdown();
        m_sectionExecutor.reset();
      }

      if (m_veExecutor)
      {
        m_veExecutor->shutdown();
        m_veExecutor.reset();
      }

      // 销毁 Region Pool
      if (m_regionCache2dPool)
      {
        m_regionCache2dPool->shutdown();
        m_regionCache2dPool.reset();
      }

      // 销毁追踪器
      if (m_sectionCompletionTracker)
      {
        m_sectionCompletionTracker->shutdown();
        m_sectionCompletionTracker.reset();
      }

      if (m_veCompletionTracker)
      {
        m_veCompletionTracker->shutdown();
        m_veCompletionTracker.reset();
      }

      // 销毁 Ring Buffer
      if (m_sectionRingBuffer)
      {
        m_sectionRingBuffer->shutdown();
        m_sectionRingBuffer.reset();
      }

      if (m_veRingBuffer)
      {
        m_veRingBuffer->shutdown();
        m_veRingBuffer.reset();
      }

      // 销毁 Timeline Semaphore
      if (m_timelineSemaphore)
      {
        m_timelineSemaphore->shutdown();
        m_timelineSemaphore.reset();
      }

      // 清空缓存
      m_veResultCache.clear();
      m_sectionSlotMap.clear();

      m_initialized = false;
      GPU_LOG_INFO("[GpuGeneratorContext] Shutdown complete for world %d", m_worldId);
    }

    // ============================================================================
    // Command 资源管理
    // ============================================================================

    GpuResult GpuGeneratorContext::createCommandResources()
    {
      auto &core = VulkanCore::instance();
      VkDevice device = core.getDevice();

      // 创建 Command Pool
      VkCommandPoolCreateInfo poolInfo{};
      poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      poolInfo.queueFamilyIndex = core.getQueueFamilyIndices().computeFamily.value_or(0);
      poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;

      VkResult vkResult = vkCreateCommandPool(device, &poolInfo, nullptr, &m_commandPool);
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to create command pool: %d", vkResult);
        return GpuResult::ErrorOutOfDeviceMemory;
      }

      // 预分配 Command Buffer
      uint32_t bufferCount = m_config.veRingSize + m_config.sectionRingSize;
      m_commandBuffers.resize(bufferCount);

      VkCommandBufferAllocateInfo allocInfo{};
      allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      allocInfo.commandPool = m_commandPool;
      allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      allocInfo.commandBufferCount = bufferCount;

      vkResult = vkAllocateCommandBuffers(device, &allocInfo, m_commandBuffers.data());
      if (vkResult != VK_SUCCESS)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to allocate command buffers: %d", vkResult);
        return GpuResult::ErrorOutOfDeviceMemory;
      }

      return GpuResult::Success;
    }

    void GpuGeneratorContext::destroyCommandResources()
    {
      if (m_commandPool != VK_NULL_HANDLE)
      {
        VkDevice device = VulkanCore::instance().getDevice();
        vkDestroyCommandPool(device, m_commandPool, nullptr);
        m_commandPool = VK_NULL_HANDLE;
      }
      m_commandBuffers.clear();
      m_nextCommandBuffer = 0;
    }

    VkCommandBuffer GpuGeneratorContext::acquireCommandBuffer()
    {
      if (m_commandBuffers.empty())
      {
        return VK_NULL_HANDLE;
      }

      VkCommandBuffer cmd = m_commandBuffers[m_nextCommandBuffer];
      m_nextCommandBuffer = (m_nextCommandBuffer + 1) % m_commandBuffers.size();

      // 重置 Command Buffer
      vkResetCommandBuffer(cmd, 0);

      return cmd;
    }

    void GpuGeneratorContext::resetCommandBuffers()
    {
      if (m_commandPool != VK_NULL_HANDLE)
      {
        vkResetCommandPool(VulkanCore::instance().getDevice(), m_commandPool, 0);
      }
      m_nextCommandBuffer = 0;
    }

    // ============================================================================
    // 队列 A: VE 预计算
    // ============================================================================

    uint64_t GpuGeneratorContext::submitVEBatch(std::span<const ChunkCoord> chunks)
    {
      if (!m_initialized || chunks.empty())
      {
        return 0;
      }

      if (chunks.size() > m_config.veBatchSize)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] VE batch too large: %zu > %u",
                      chunks.size(), m_config.veBatchSize);
        return 0;
      }

      // 获取 Ring Buffer 槽位
      auto slotOpt = m_veRingBuffer->acquireSlot();
      if (!slotOpt.has_value())
      {
        GPU_LOG_WARN("[GpuGeneratorContext] No available VE ring buffer slots");
        return 0;
      }
      uint32_t slotIndex = slotOpt.value();

      // 注册任务
      auto [taskId, trackerSlot] = m_veCompletionTracker->registerTask(
          GpuTaskType::VE_PRECOMPUTE,
          slotIndex // 用 slot index 作为 userData
      );

      if (taskId == 0)
      {
        m_veRingBuffer->releaseSlot(slotIndex);
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to register VE task");
        return 0;
      }

      // 获取 Timeline 值
      uint64_t timelineValue = m_timelineSemaphore->nextValue();

      // TODO: 录制 Command Buffer 并提交
      // 这将在改造 VerticalExistenceGpuExecutor 时完成
      // 目前先模拟提交

      // 提交槽位
      uint64_t batchId = m_veRingBuffer->submitSlot(slotIndex, timelineValue);

      GPU_LOG_DEBUG("[GpuGeneratorContext] Submitted VE batch %llu: %zu chunks, slot=%u, timeline=%llu",
                    static_cast<unsigned long long>(batchId),
                    chunks.size(),
                    slotIndex,
                    static_cast<unsigned long long>(timelineValue));

      return batchId;
    }

    size_t GpuGeneratorContext::pollVECompletions(std::vector<uint64_t> &outBatchIds)
    {
      if (!m_initialized)
      {
        outBatchIds.clear();
        return 0;
      }

      // 获取 Timeline 当前值
      uint64_t currentTimeline = m_timelineSemaphore->getCurrentValue();

      // 更新 Ring Buffer 完成状态
      m_veRingBuffer->updateCompletions(currentTimeline);

      // 轮询完成的任务
      std::vector<CompletedTask> completed;
      m_veCompletionTracker->pollCompletions(GpuTaskType::VE_PRECOMPUTE, completed);

      outBatchIds.clear();
      for (const auto &task : completed)
      {
        // userData 存储的是 slot index
        uint32_t slotIndex = static_cast<uint32_t>(task.userData);

        // 读取 VE 结果到缓存
        // TODO: 实际读取 Ring Buffer 数据

        // 从 Ring Buffer 获取批次 ID
        auto batchInfo = m_veRingBuffer->getBatchInfo(task.taskId);
        if (batchInfo.has_value())
        {
          outBatchIds.push_back(batchInfo->batchId);
        }

        // 释放槽位
        m_veRingBuffer->releaseSlot(slotIndex);
      }

      return outBatchIds.size();
    }

    VerticalExistenceResult GpuGeneratorContext::getVEResult(ChunkCoord chunk) const
    {
      std::lock_guard<std::mutex> lock(m_veCacheMutex);

      uint64_t hash = hashChunkCoord(chunk);
      auto it = m_veResultCache.find(hash);
      if (it != m_veResultCache.end())
      {
        return it->second;
      }

      return VerticalExistenceResult{}; // invalid
    }

    bool GpuGeneratorContext::isVECompleted(ChunkCoord chunk) const
    {
      return getVEResult(chunk).valid;
    }

    // ============================================================================
    // 队列 B: Section 生成
    // ============================================================================

    uint64_t GpuGeneratorContext::submitSectionTask(SectionCoord coord, SectionGenTaskType type)
    {
      std::array<SectionCoord, 1> coords = {coord};
      std::array<SectionGenTaskType, 1> types = {type};
      return submitSectionTasks(coords, types);
    }

    uint64_t GpuGeneratorContext::submitSectionTasks(
        std::span<const SectionCoord> coords,
        std::span<const SectionGenTaskType> types)
    {
      if (!m_initialized || coords.empty())
      {
        return 0;
      }

      if (coords.size() != types.size())
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Mismatched coords and types size");
        return 0;
      }

      if (coords.size() > m_config.sectionBatchSize)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Section batch too large: %zu > %u",
                      coords.size(), m_config.sectionBatchSize);
        return 0;
      }

      // ========================================================================
      // 确保所有 Section 需要的 Region 已就绪
      // ========================================================================
      if (!ensureRegionsReady(coords))
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to ensure regions ready");
        return 0;
      }

      // 获取 Ring Buffer 槽位
      auto slotOpt = m_sectionRingBuffer->acquireSlot();
      if (!slotOpt.has_value())
      {
        GPU_LOG_WARN("[GpuGeneratorContext] No available section ring buffer slots");
        return 0;
      }
      uint32_t slotIndex = slotOpt.value();

      // 注册任务
      auto [taskId, trackerSlot] = m_sectionCompletionTracker->registerTask(
          GpuTaskType::SECTION_GENERATE,
          slotIndex);

      if (taskId == 0)
      {
        m_sectionRingBuffer->releaseSlot(slotIndex);
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to register section task");
        return 0;
      }

      // 记录坐标到槽位的映射
      {
        std::lock_guard<std::mutex> lock(m_sectionMutex);
        for (const auto &coord : coords)
        {
          m_sectionSlotMap[hashSectionCoord(coord)] = slotIndex;
        }
      }

      // 获取 Timeline 值
      uint64_t timelineValue = m_timelineSemaphore->nextValue();

      // TODO: 根据 type 选择不同 Pipeline 并录制 Command Buffer
      // 这将在 Phase 2/3 完成

      // 提交槽位
      uint64_t batchId = m_sectionRingBuffer->submitSlot(slotIndex, timelineValue);

      GPU_LOG_DEBUG("[GpuGeneratorContext] Submitted section batch: %zu sections, slot=%u",
                    coords.size(), slotIndex);

      return batchId;
    }

    size_t GpuGeneratorContext::pollSectionCompletions(
        std::vector<SectionGenerateResult> &outResults)
    {
      if (!m_initialized)
      {
        outResults.clear();
        return 0;
      }

      // 获取 Timeline 当前值
      uint64_t currentTimeline = m_timelineSemaphore->getCurrentValue();

      // 更新 Ring Buffer 完成状态
      m_sectionRingBuffer->updateCompletions(currentTimeline);

      // 轮询完成的任务
      std::vector<CompletedTask> completed;
      m_sectionCompletionTracker->pollCompletions(GpuTaskType::SECTION_GENERATE, completed);

      outResults.clear();
      for (const auto &task : completed)
      {
        uint32_t slotIndex = static_cast<uint32_t>(task.userData);

        // TODO: 从 Ring Buffer 读取结果
        SectionGenerateResult result{};
        result.success = true;
        outResults.push_back(result);

        // 释放槽位
        m_sectionRingBuffer->releaseSlot(slotIndex);
      }

      return outResults.size();
    }

    const uint16_t *GpuGeneratorContext::getSectionBlocks(SectionCoord coord) const
    {
      std::lock_guard<std::mutex> lock(m_sectionMutex);

      auto it = m_sectionSlotMap.find(hashSectionCoord(coord));
      if (it == m_sectionSlotMap.end())
      {
        return nullptr;
      }

      uint32_t slotIndex = it->second;
      return static_cast<const uint16_t *>(m_sectionRingBuffer->getMappedPtr(slotIndex));
    }

    const uint8_t *GpuGeneratorContext::getSectionBiomes(SectionCoord coord) const
    {
      std::lock_guard<std::mutex> lock(m_sectionMutex);

      auto it = m_sectionSlotMap.find(hashSectionCoord(coord));
      if (it == m_sectionSlotMap.end())
      {
        return nullptr;
      }

      uint32_t slotIndex = it->second;
      // Biome 数据在方块数据之后
      void *ptr = m_sectionRingBuffer->getMappedPtr(slotIndex, SECTION_BLOCK_DATA_SIZE);
      return static_cast<const uint8_t *>(ptr);
    }

    // ============================================================================
    // 状态查询
    // ============================================================================

    size_t GpuGeneratorContext::getPendingVECount() const
    {
      if (!m_veCompletionTracker)
        return 0;
      return m_veCompletionTracker->getPendingCount(GpuTaskType::VE_PRECOMPUTE);
    }

    size_t GpuGeneratorContext::getPendingSectionCount() const
    {
      if (!m_sectionCompletionTracker)
        return 0;
      return m_sectionCompletionTracker->getPendingCount(GpuTaskType::SECTION_GENERATE);
    }

    void GpuGeneratorContext::waitIdle()
    {
      auto &core = VulkanCore::instance();
      vkDeviceWaitIdle(core.getDevice());
    }

    // ============================================================================
    // 哈希函数
    // ============================================================================

    uint64_t GpuGeneratorContext::hashChunkCoord(ChunkCoord coord)
    {
      // 简单的坐标哈希
      return (static_cast<uint64_t>(static_cast<uint32_t>(coord.x)) << 32) |
             static_cast<uint64_t>(static_cast<uint32_t>(coord.z));
    }

    uint64_t GpuGeneratorContext::hashSectionCoord(SectionCoord coord)
    {
      // 将三个 int32 打包成 uint64 (假设 y 范围有限)
      // x: 21 bits, y: 10 bits, z: 21 bits
      uint64_t ux = static_cast<uint32_t>(coord.x) & 0x1FFFFF;
      uint64_t uy = static_cast<uint32_t>(coord.y + 128) & 0x3FF; // offset to positive
      uint64_t uz = static_cast<uint32_t>(coord.z) & 0x1FFFFF;
      return (ux << 31) | (uy << 21) | uz;
    }

    // ============================================================================
    // Region 调度辅助
    // ============================================================================

    bool GpuGeneratorContext::ensureRegionsReady(std::span<const SectionCoord> coords)
    {
      if (!m_regionCache2dPool || !m_veExecutor)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Region Pool or VE Executor not initialized");
        return false;
      }

      // 1. 收集所有 Section 的 Region 依赖
      std::vector<int32_t> sectionData;
      sectionData.reserve(coords.size() * 3);
      for (const auto &coord : coords)
      {
        sectionData.push_back(coord.x); // chunkX
        sectionData.push_back(coord.y); // sectionY
        sectionData.push_back(coord.z); // chunkZ
      }

      std::vector<RegionPos> missingRegions;
      std::vector<SectionRegionDependency> dependencies;

      SectionSchedulingHelper::computeBatchDependencies(
          sectionData.data(),
          coords.size(),
          m_regionCache2dPool.get(),
          missingRegions,
          dependencies);

      // 2. 如果没有缺失的 Region, 直接返回 true
      if (missingRegions.empty())
      {
        GPU_LOG_DEBUG("[GpuGeneratorContext] All %zu regions ready for %zu sections",
                      dependencies.size(), coords.size());
        return true;
      }

      GPU_LOG_DEBUG("[GpuGeneratorContext] Need to compute %zu missing regions for %zu sections",
                    missingRegions.size(), coords.size());

      // 3. 构建 VE 请求
      std::vector<VerticalExistenceRequest> veRequests;
      if (!SectionSchedulingHelper::buildVERequests(missingRegions, m_regionCache2dPool.get(), veRequests))
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Failed to allocate slots for VE requests");
        return false;
      }

      // 4. 执行 VE 计算 (同步, 等待完成)
      GpuResult result = m_veExecutor->executeClassify(veRequests.data(), veRequests.size());
      if (result != GpuResult::Success)
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] VE classify execution failed");
        return false;
      }

      // 5. 验证所有 Region 已就绪
      if (!SectionSchedulingHelper::checkAndFillSlots(dependencies, m_regionCache2dPool.get()))
      {
        GPU_LOG_ERROR("[GpuGeneratorContext] Some regions still missing after VE execution");
        return false;
      }

      GPU_LOG_DEBUG("[GpuGeneratorContext] Successfully computed %zu missing regions",
                    missingRegions.size());
      return true;
    }

  } // namespace gpu
} // namespace crust

#endif // CRUST_USE_VULKAN
