/**
 * Crust API 实现 - 方块操作
 */

#include "crust_api.h"
#include "world/World.h"

using namespace crust;

// ============================================================================
// 方块操作
// ============================================================================

CRUST_API uint16_t crust_getBlock(int worldId, int x, int y, int z) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return world->getBlock(x, y, z);
}

CRUST_API void crust_setBlock(int worldId, int x, int y, int z, uint16_t blockId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->setBlock(x, y, z, blockId);
}

CRUST_API void crust_getBlocksBulk(int worldId, int64_t* positions, int count, uint16_t* outBlocks) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->getBlocksBulk(positions, count, outBlocks);
}

CRUST_API void crust_setBlocksBulk(int worldId, int64_t* positions, uint16_t* blockIds, int count) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->setBlocksBulk(positions, blockIds, count);
}
