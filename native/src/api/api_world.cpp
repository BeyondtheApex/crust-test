/**
 * Crust API 实现 - 世界管理
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "memory/GlobalPools.h"
#include <atomic>

using namespace crust;

// 全局初始化标志（确保只初始化一次）
static std::atomic<bool> g_globalPoolsInitialized{false};

// ============================================================================
// 世界管理
// ============================================================================

CRUST_API void *crust_createWorld(int worldId, int isClient)
{
  // 确保 GlobalPools 已初始化（线程安全，只执行一次）
  bool expected = false;
  if (g_globalPoolsInitialized.compare_exchange_strong(expected, true))
  {
    GlobalPools::getInstance().initialize();
  }

  return WorldManager::getInstance().createWorld(worldId, isClient != 0);
}

CRUST_API void crust_destroyWorld(int worldId)
{
  WorldManager::getInstance().destroyWorld(worldId);
}

CRUST_API void crust_destroyAllWorlds()
{
  WorldManager::getInstance().destroyAll();

  // 同时清理 GlobalPools（注销 ProcessRegistry 等）
  GlobalPools::getInstance().cleanup();
  g_globalPoolsInitialized.store(false); // 重置状态，允许下次重新初始化
}

CRUST_API void *crust_getWorld(int worldId)
{
  return WorldManager::getInstance().getWorld(worldId);
}

CRUST_API int crust_getWorldCount()
{
  return static_cast<int>(WorldManager::getInstance().getWorldCount());
}

// ============================================================================
// ChunkColumn 管理
// ============================================================================

CRUST_API int crust_getColumnHighestSection(int worldId, int cx, int cz)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return ChunkColumn::MIN_SECTION_Y - 1;

  ChunkColumn *column = world->getColumn(cx, cz);
  if (!column)
    return ChunkColumn::MIN_SECTION_Y - 1;

  return column->getHighestNonEmptySectionY();
}

CRUST_API int crust_getColumnLowestSection(int worldId, int cx, int cz)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return ChunkColumn::MAX_SECTION_Y + 1;

  ChunkColumn *column = world->getColumn(cx, cz);
  if (!column)
    return ChunkColumn::MAX_SECTION_Y + 1;

  return column->getLowestNonEmptySectionY();
}

CRUST_API int crust_getColumnSectionCount(int worldId, int cx, int cz)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  ChunkColumn *column = world->getColumn(cx, cz);
  if (!column)
    return 0;

  return column->getSectionCount();
}

CRUST_API int crust_hasColumn(int worldId, int cx, int cz)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  ChunkColumn *column = world->getColumn(cx, cz);
  return column ? 1 : 0;
}

// ============================================================================
// IPC 服务
// ============================================================================

/**
 * 启动 IPC 服务后台线程
 * @param worldId 活动世界 ID (-1 表示无世界)
 * @return 1 成功，0 失败
 */
CRUST_API int crust_startIpcService(int worldId)
{
  World *world = nullptr;
  if (worldId >= 0)
  {
    world = WorldManager::getInstance().getWorld(worldId);
  }

  GlobalPools::getInstance().setIpcActiveWorld(world);
  return GlobalPools::getInstance().startIpcService() ? 1 : 0;
}

/**
 * 停止 IPC 服务后台线程
 */
CRUST_API int crust_stopIpcService()
{
  GlobalPools::getInstance().stopIpcService();
  return 1;
}

/**
 * 设置 IPC 服务的活动世界
 * @param worldId 世界 ID (-1 表示无世界)
 */
CRUST_API int crust_setIpcActiveWorld(int worldId)
{
  World *world = nullptr;
  if (worldId >= 0)
  {
    world = WorldManager::getInstance().getWorld(worldId);
  }
  GlobalPools::getInstance().setIpcActiveWorld(world);
  return 1;
}

CRUST_API int crust_isIpcServiceRunning()
{
  return GlobalPools::getInstance().isIpcServiceRunning() ? 1 : 0;
}

// ============================================================================
// VE 请求队列 (GPU 地形生成)
// ============================================================================

/**
 * 获取 VE 队列共享内存地址
 * Java 使用此地址通过 FFM 直接读写队列
 * @param worldId 世界 ID
 * @return 队列内存地址，失败返回 0
 */
CRUST_API uint64_t crust_getVEQueueAddress(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  void *ptr = world->getContext().getVEQueueMemory();
  return reinterpret_cast<uint64_t>(ptr);
}

/**
 * 获取 VE 队列共享内存大小
 * @param worldId 世界 ID
 * @return 队列大小（字节），失败返回 0
 */
CRUST_API uint64_t crust_getVEQueueSize(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return static_cast<uint64_t>(world->getContext().getVEQueueMemorySize());
}

/**
 * 启动 VE 后台处理线程
 */
CRUST_API int crust_startVEProcessing(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  world->getContext().startVEProcessing();
  return 1;
}

/**
 * 停止 VE 后台处理线程
 */
CRUST_API int crust_stopVEProcessing(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  world->getContext().stopVEProcessing();
  return 1;
}

// ============================================================================
// DensityIR 初始化
// ============================================================================

/**
 * 初始化 GPU 密度函数 IR
 */
CRUST_API int crust_initDensityIR(int worldId, const uint8_t *irData, size_t irSize)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().initDensityIR(irData, irSize) ? 1 : 0;
}

/**
 * 检查 GPU 密度函数 IR 是否已初始化
 */
CRUST_API int crust_isDensityIRInitialized(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().isDensityIRInitialized() ? 1 : 0;
}

/**
 * 初始化 VE 阶段专用 DensityIR
 */
CRUST_API int crust_initVEDensityIR(int worldId, CrustVEIRType irType,
                                    const uint8_t *irData, size_t irSize)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().initVEDensityIR(static_cast<int>(irType), irData, irSize) ? 1 : 0;
}

/**
 * 检查所有 VE IR 是否已初始化
 */
CRUST_API int crust_isVEDensityIRInitialized(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().isVEDensityIRInitialized() ? 1 : 0;
}

// ============================================================================
// WorldGenerator 配置 (种子、方块ID、群系树)
// ============================================================================

/**
 * 设置世界种子
 */
CRUST_API void crust_setWorldSeed(int worldId, int64_t seed)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return;

  world->getContext().setWorldSeed(seed);
}

/**
 * 设置 Aquifer positionalRandomFactory 种子
 */
CRUST_API void crust_setAquiferSeeds(int worldId, uint32_t loX, uint32_t loY,
                                     uint32_t hiX, uint32_t hiY)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return;

  world->getContext().setAquiferSeeds(loX, loY, hiX, hiY);
}

/**
 * 设置 OreVein positionalRandomFactory 种子
 */
CRUST_API void crust_setOreVeinSeeds(int worldId, uint32_t loX, uint32_t loY,
                                     uint32_t hiX, uint32_t hiY)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return;

  world->getContext().setOreVeinSeeds(loX, loY, hiX, hiY);
}

/**
 * 设置方块 ID 映射
 */
CRUST_API void crust_setBlockIds(int worldId,
                                 uint16_t air, uint16_t stone, uint16_t bedrock,
                                 uint16_t water, uint16_t lava, uint16_t deepslate,
                                 uint16_t copperOre, uint16_t rawCopperBlock, uint16_t granite,
                                 uint16_t deepslateIronOre, uint16_t rawIronBlock, uint16_t tuff)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return;

  world->getContext().setBlockIds(air, stone, bedrock, water, lava, deepslate,
                                  copperOre, rawCopperBlock, granite,
                                  deepslateIronOre, rawIronBlock, tuff);
}

/**
 * 设置群系搜索树
 */
CRUST_API int crust_setBiomeSearchTree(int worldId, const uint8_t *data,
                                       size_t size, uint32_t count)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().setBiomeSearchTree(data, size, count) ? 1 : 0;
}

// ============================================================================
// VE 完成批次追踪 (Timeline Semaphore 模式)
// ============================================================================

/**
 * 获取当前 VE Timeline 值
 */
CRUST_API uint64_t crust_getVETimelineValue(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().getVETimelineValue();
}

/**
 * 获取已完成的 VE 结果数量
 */
CRUST_API uint32_t crust_getVECompletedCount(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().getVECompletedCount();
}

/**
 * 批量获取已完成的 VE 结果
 */
CRUST_API uint32_t crust_drainVEResults(int worldId, CrustVEResult *outBuffer, uint32_t maxCount)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().drainVEResults(outBuffer, maxCount);
}

/**
 * 获取 VE 结果缓冲区的共享内存地址
 */
CRUST_API uint64_t crust_getVEResultBufferAddress(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return reinterpret_cast<uint64_t>(world->getContext().getVEResultBuffer());
}

/**
 * 获取 VE 结果缓冲区容量
 */
CRUST_API uint32_t crust_getVEResultBufferCapacity(int worldId)
{
  World *world = WorldManager::getInstance().getWorld(worldId);
  if (!world)
    return 0;

  return world->getContext().getVEResultBufferCapacity();
}
