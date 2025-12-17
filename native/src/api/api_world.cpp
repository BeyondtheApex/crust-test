/**
 * Crust API 实现 - 世界管理
 */

#include "crust_api.h"
#include "world/World.h"

using namespace crust;

// ============================================================================
// 世界管理
// ============================================================================

CRUST_API void* crust_createWorld(int worldId, int isClient) {
    return WorldManager::getInstance().createWorld(worldId, isClient != 0);
}

CRUST_API void crust_destroyWorld(int worldId) {
    WorldManager::getInstance().destroyWorld(worldId);
}

CRUST_API void crust_destroyAllWorlds() {
    WorldManager::getInstance().destroyAll();
}

CRUST_API void* crust_getWorld(int worldId) {
    return WorldManager::getInstance().getWorld(worldId);
}

CRUST_API int crust_getWorldCount() {
    return static_cast<int>(WorldManager::getInstance().getWorldCount());
}
