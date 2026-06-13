/**
 * api_scheduler.cpp — ServiceScheduler 和 GPU 生成服務的 FFM API
 *
 * 提供給 Java 的 C 介面:
 * - 調度器生命週期 (start/stop/stats)
 * - GPU 生成環形緩衝區 (地址/大小)
 */

#include "crust_api.h"
#include "scheduler/ServiceScheduler.h"
#include "scheduler/GpuGenerationService.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "gpu/WorldGenerator.h"
#include "gpu/SectionBatchSSBO.h"
#include "Logger.h"

#include <memory>
#include <mutex>

using namespace crust;
using namespace crust::scheduler;

// ============================================================================
// 全局 ServiceScheduler 單例
// ============================================================================

static std::unique_ptr<ServiceScheduler> g_scheduler;
static std::mutex g_schedulerMutex;

// 内部接口: 供其他 API 模块获取调度器指针
namespace crust { namespace internal {
    scheduler::ServiceScheduler* getGlobalScheduler() {
        return g_scheduler.get();
    }
}}

// 單一 GPU 生成服務 (多世界共用一個線程)
static GpuGenerationService *g_gpuService = nullptr;

// ============================================================================
// 調度器生命週期
// ============================================================================

CRUST_API int crust_schedulerStart(int workerCount)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);

  if (g_scheduler && g_scheduler->isRunning())
  {
    LOG_WARN("API", "Scheduler already running");
    return 0;
  }

  g_scheduler = std::make_unique<ServiceScheduler>(
      workerCount > 0 ? static_cast<uint32_t>(workerCount) : 0);

  g_scheduler->start();
  LOG_INFO("API", "ServiceScheduler started with {} workers",
           g_scheduler->getWorkerCount());
  return 1;
}

CRUST_API void crust_schedulerStop()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);

  if (g_scheduler)
  {
    g_scheduler->shutdown();
    g_gpuService = nullptr;
    g_scheduler.reset();
    LOG_INFO("API", "ServiceScheduler stopped");
  }
}

CRUST_API int crust_schedulerIsRunning()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return (g_scheduler && g_scheduler->isRunning()) ? 1 : 0;
}

// ============================================================================
// GPU 生成服務
// ============================================================================

CRUST_API int crust_gpuGenServiceCreate(
    int worldId,
    uint32_t ringCapacity,
    uint32_t maxBatchSize)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);

  if (!g_scheduler)
  {
    LOG_ERROR("API", "Scheduler not created");
    return 0;
  }

  // 從 WorldContext 取得 WorldGenerator
  WorldManager &wm = WorldManager::getInstance();
  World *world = wm.getWorld(worldId);
  if (!world)
  {
    LOG_ERROR("API", "World {} not found", worldId);
    return 0;
  }

  gpu::WorldGenerator *gen = world->getContext().getWorldGenerator();
  if (!gen)
  {
    LOG_ERROR("API", "WorldGenerator not available for world {}", worldId);
    return 0;
  }

  const auto &spec = gen->getPipelineSpec();
  int32_t minSY = spec.minSectionY();
  int32_t maxSY = spec.maxSectionY();

  // 創建環形緩衝區
  auto ring = std::make_unique<GpuGenRequestRing>(
      worldId,
      ringCapacity > 0 ? ringCapacity : 512,
      minSY, maxSY);

  // 創建完成通知環 (Native → Java, 容量與 ring 相同)
  uint32_t actualCapacity = ringCapacity > 0 ? ringCapacity : 512;
  auto completionRing = std::make_unique<GpuCompletionRing>(actualCapacity);

  // 創建 Beardifier 異步提交 Ring (默認啟用)
  auto beardifierRing = std::make_unique<BeardifierSubmitRing>(
      worldId,
      BEARDIFIER_DEFAULT_RING_CAPACITY,
      BEARDIFIER_DEFAULT_SLOT_DATA_SIZE);

  // 如果還沒有 GPU 服務，建立並註冊
  if (!g_gpuService)
  {
    // 使用三線程流水線模式 (Prep/GPU/Readback)，匹配測試配置
    const uint32_t batchSz = maxBatchSize > 0 ? maxBatchSize
                                               : gpu::SectionBatchLimits::MAX_COLUMNS_PER_BATCH;
    auto service = std::make_unique<GpuGenerationService>(batchSz, /*usePipeline=*/true);
    g_gpuService = service.get();

    LoopConfig loopCfg;
    loopCfg.interval_ms = 1;
    loopCfg.dedicated_thread = true;
    loopCfg.name = "GPU_Gen";
    g_scheduler->registerDedicatedService(std::move(service), loopCfg);
  }

  // 將世界加入服務 (包含 CompletionRing + Beardifier Ring)
  if (!g_gpuService->addWorld(worldId, gen, std::move(ring), std::move(completionRing), std::move(beardifierRing)))
  {
    LOG_ERROR("API", "Failed to add world {} to GPU service", worldId);
    return 0;
  }

  LOG_INFO("API", "GPU Generation: world {} added", worldId);
  return 1;
}

CRUST_API uint64_t crust_gpuGenRingAddress(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  GpuGenRequestRing *ring = g_gpuService->getRing(worldId);
  return ring ? reinterpret_cast<uint64_t>(ring->getSharedMemory()) : 0;
}

CRUST_API uint64_t crust_gpuGenRingSize(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  GpuGenRequestRing *ring = g_gpuService->getRing(worldId);
  return ring ? static_cast<uint64_t>(ring->getSharedMemorySize()) : 0;
}

// ============================================================================
// 統計 API
// ============================================================================

CRUST_API uint32_t crust_schedulerGetWorkerCount()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_scheduler ? g_scheduler->getWorkerCount() : 0;
}

CRUST_API uint32_t crust_schedulerGetServiceCount()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_scheduler ? g_scheduler->getServiceCount() : 0;
}

CRUST_API float crust_schedulerGetWorkerUtilization(uint32_t workerIndex)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_scheduler)
    return 0.0f;

  const ThreadStats *stats = g_scheduler->getWorkerStats(workerIndex);
  return stats ? stats->utilization() : 0.0f;
}

CRUST_API uint64_t crust_gpuGenGetProcessedCount(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_gpuService ? g_gpuService->getTotalRequestsProcessed(worldId) : 0;
}

CRUST_API uint64_t crust_gpuGenGetSectionsGenerated(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_gpuService ? g_gpuService->getTotalSectionsGenerated(worldId) : 0;
}

// ============================================================================
// GPU Pipeline 幀時序查詢 API
// ============================================================================

CRUST_API uint64_t crust_gpuGenGetLastJobDurationUs()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_gpuService ? g_gpuService->getLastJobDurationUs() : 0;
}

CRUST_API uint64_t crust_gpuGenGetIdleDurationUs()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_gpuService ? g_gpuService->getIdleDurationUs() : 0;
}

CRUST_API uint64_t crust_gpuGenGetInflightCount()
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  return g_gpuService ? g_gpuService->getInflightCount() : 0;
}

// ============================================================================
// Beardifier Ring API
// ============================================================================

CRUST_API int crust_beardifierRingCreate(int worldId, uint32_t capacity, uint32_t slotSize)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
  {
    LOG_ERROR("API", "GPU service not created, call crust_gpuGenServiceCreate first");
    return 0;
  }

  // 已存在 beardifier ring 的情況
  if (g_gpuService->getBeardifierRing(worldId))
  {
    LOG_WARN("API", "Beardifier ring already exists for world {}", worldId);
    return 0;
  }

  uint32_t cap = (capacity > 0) ? capacity : BEARDIFIER_DEFAULT_RING_CAPACITY;
  uint32_t sz = (slotSize > 0) ? slotSize : BEARDIFIER_DEFAULT_SLOT_DATA_SIZE;

  // 注意: 當前架構下 BeardifierSubmitRing 需要在 addWorld 時傳入。
  // 這裡直接存儲到 GpuGenWorldEntry，並通知 pipeline executor。
  // TODO: 更優雅的動態添加方式，目前 beardifier ring 必須在 addWorld 前創建。
  LOG_ERROR("API", "crust_beardifierRingCreate: must be called before crust_gpuGenServiceCreate. "
                   "Use the combined creation path instead.");
  (void)cap;
  (void)sz;
  return 0;
}

CRUST_API uint64_t crust_beardifierRingAddress(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  BeardifierSubmitRing *ring = g_gpuService->getBeardifierRing(worldId);
  return ring ? reinterpret_cast<uint64_t>(ring->getSharedMemory()) : 0;
}

CRUST_API uint64_t crust_beardifierRingSize(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  BeardifierSubmitRing *ring = g_gpuService->getBeardifierRing(worldId);
  return ring ? static_cast<uint64_t>(ring->getSharedMemorySize()) : 0;
}

// ============================================================================
// CompletionRing API (Java 讀取 GPU 完成事件)
// ============================================================================

CRUST_API uint64_t crust_gpuCompletionRingAddress(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  GpuCompletionRing *ring = g_gpuService->getCompletionRing(worldId);
  return ring ? reinterpret_cast<uint64_t>(ring->getSharedMemory()) : 0;
}

CRUST_API uint64_t crust_gpuCompletionRingSize(int worldId)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_gpuService)
    return 0;

  GpuCompletionRing *ring = g_gpuService->getCompletionRing(worldId);
  return ring ? static_cast<uint64_t>(ring->getSharedMemorySize()) : 0;
}

// ============================================================================
// GPU 延遲釋放 API (Java 在寫入 ring 前呼叫)
// ============================================================================

CRUST_API void crust_columnGpuAcquire(uint64_t columnAddr)
{
  if (columnAddr == 0)
    return;
  auto *column = reinterpret_cast<crust::ChunkColumn *>(columnAddr);
  column->gpuAcquire();
}

// ============================================================================
// Job 提交 API
// ============================================================================

CRUST_API int crust_schedulerSubmitJob(void (*taskFn)(void *userData), void *userData)
{
  std::lock_guard<std::mutex> lock(g_schedulerMutex);
  if (!g_scheduler || !g_scheduler->isRunning())
    return 0;

  g_scheduler->submitJob([taskFn, userData]()
                         {
        if (taskFn) taskFn(userData); });
  return 1;
}
