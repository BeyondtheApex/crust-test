/**
 * Crust API 实现 - Section 管理
 */

#include "crust_api.h"
#include "world/World.h"

using namespace crust;

// ============================================================================
// Section 管理
// ============================================================================

CRUST_API void* crust_getSectionPtr(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return world->getSectionDataPtr(sx, sy, sz);
}

CRUST_API void crust_loadSection(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->loadSection(sx, sy, sz);
}

CRUST_API void crust_unloadSection(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->unloadSection(sx, sy, sz);
}

CRUST_API int crust_hasSection(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return world->hasSection(sx, sy, sz) ? 1 : 0;
}

CRUST_API int crust_getSectionCount(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return static_cast<int>(world->getSectionCount());
}

CRUST_API void crust_fillSection(int worldId, int sx, int sy, int sz, uint16_t blockId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->fillSection(sx, sy, sz, blockId);
}

// ============================================================================
// Section 计数器访问（FFM 优化）
// ============================================================================

/**
 * 获取 Section 对象指针
 * Java 可以直接读取 Section 开头的计数器字段（偏移量固定）
 * 
 * 内存布局保证：
 *   偏移 0x00: nonEmptyBlockCount (uint16_t)
 *   偏移 0x02: tickingBlockCount  (uint16_t)
 *   偏移 0x04: tickingFluidCount  (uint16_t)
 *   偏移 0x06: padding            (uint16_t)
 */
CRUST_API void* crust_getSectionObject(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    // 返回 Section 对象指针（Java 可通过固定偏移访问计数器）
    return world->getSection(sx, sy, sz);
}

/**
 * 获取非空方块计数（兼容接口）
 */
CRUST_API uint16_t crust_getSectionNonEmptyCount(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return 0;
    
    return section->getNonEmptyCount();
}

/**
 * 获取随机刻方块计数
 */
CRUST_API uint16_t crust_getSectionTickingCount(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return 0;
    
    return section->getTickingCount();
}

/**
 * 获取流体计数
 */
CRUST_API uint16_t crust_getSectionFluidCount(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return 0;
    
    return section->getFluidCount();
}
