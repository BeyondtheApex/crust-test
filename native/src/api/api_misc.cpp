/**
 * Crust API 实现 - 同步与统计
 */

#include "crust_api.h"
#include "world/World.h"
#include "memory/MemoryPool.h"

using namespace crust;

// ============================================================================
// 高度图
// ============================================================================

CRUST_API int crust_getHeight(int worldId, int x, int z, int type) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return -64;
    return world->getHeight(x, z, type);
}

// ============================================================================
// 同步 (服务端)
// ============================================================================

CRUST_API int crust_getDirtySections(int worldId, int64_t* outPositions, int maxCount) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return world->getDirtySections(outPositions, maxCount);
}

CRUST_API void crust_markSectionClean(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->markSectionClean(sx, sy, sz);
}

CRUST_API void crust_markSectionDirty(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->markSectionDirty(sx, sy, sz);
}

// ============================================================================
// 内存统计
// ============================================================================

CRUST_API int64_t crust_getMemoryUsage(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return static_cast<int64_t>(world->getEstimatedMemoryUsage());
}

CRUST_API int64_t crust_getTotalSectionsAllocated() {
    auto stats = MemoryManager::getInstance().getStats();
    return static_cast<int64_t>(stats.sectionsAllocated);
}

CRUST_API int64_t crust_getSectionsFree() {
    auto stats = MemoryManager::getInstance().getStats();
    return static_cast<int64_t>(stats.sectionsFree);
}

// ============================================================================
// 版本信息
// ============================================================================

static const int CRUST_VERSION = 1;
static const char* CRUST_VERSION_STRING = "0.1.0";

CRUST_API int crust_getVersion() {
    return CRUST_VERSION;
}

CRUST_API const char* crust_getVersionString() {
    return CRUST_VERSION_STRING;
}
