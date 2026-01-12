/**
 * Crust API 实现 - 世界管理
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "memory/GlobalPools.h"
#include <atomic>

using namespace crust;

// 全局初始化标志（确保只初始化一次）
static std::atomic<bool> g_globalPoolsInitialized{false};

// ============================================================================
// 世界管理
// ============================================================================

CRUST_API void* crust_createWorld(int worldId, int isClient) {
    // 确保 GlobalPools 已初始化（线程安全，只执行一次）
    bool expected = false;
    if (g_globalPoolsInitialized.compare_exchange_strong(expected, true)) {
        GlobalPools::getInstance().initialize();
    }
    
    return WorldManager::getInstance().createWorld(worldId, isClient != 0);
}

CRUST_API void crust_destroyWorld(int worldId) {
    WorldManager::getInstance().destroyWorld(worldId);
}

CRUST_API void crust_destroyAllWorlds() {
    WorldManager::getInstance().destroyAll();
    
    // 同时清理 GlobalPools（注销 ProcessRegistry 等）
    GlobalPools::getInstance().cleanup();
    g_globalPoolsInitialized.store(false);  // 重置状态，允许下次重新初始化
}

CRUST_API void* crust_getWorld(int worldId) {
    return WorldManager::getInstance().getWorld(worldId);
}

CRUST_API int crust_getWorldCount() {
    return static_cast<int>(WorldManager::getInstance().getWorldCount());
}

// ============================================================================
// ChunkColumn 管理
// ============================================================================

CRUST_API int crust_getColumnHighestSection(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return ChunkColumn::MIN_SECTION_Y - 1;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return ChunkColumn::MIN_SECTION_Y - 1;
    
    return column->getHighestNonEmptySectionY();
}

CRUST_API int crust_getColumnLowestSection(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return ChunkColumn::MAX_SECTION_Y + 1;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return ChunkColumn::MAX_SECTION_Y + 1;
    
    return column->getLowestNonEmptySectionY();
}

CRUST_API int crust_getColumnSectionCount(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->getSectionCount();
}

CRUST_API int crust_hasColumn(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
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
CRUST_API int crust_startIpcService(int worldId) {
    World* world = nullptr;
    if (worldId >= 0) {
        world = WorldManager::getInstance().getWorld(worldId);
    }
    
    GlobalPools::getInstance().setIpcActiveWorld(world);
    return GlobalPools::getInstance().startIpcService() ? 1 : 0;
}

/**
 * 停止 IPC 服务后台线程
 */
CRUST_API int crust_stopIpcService() {
    GlobalPools::getInstance().stopIpcService();
    return 1;
}

/**
 * 设置 IPC 服务的活动世界
 * @param worldId 世界 ID (-1 表示无世界)
 */
CRUST_API int crust_setIpcActiveWorld(int worldId) {
    World* world = nullptr;
    if (worldId >= 0) {
        world = WorldManager::getInstance().getWorld(worldId);
    }
    GlobalPools::getInstance().setIpcActiveWorld(world);
    return 1;
}

CRUST_API int crust_isIpcServiceRunning() {
    return GlobalPools::getInstance().isIpcServiceRunning() ? 1 : 0;
}
