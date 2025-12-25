/**
 * Crust API 实现 - Section 管理
 */

#include "crust_api.h"
#include "world/World.h"

using namespace crust;

// ============================================================================
// Section 管理
// ============================================================================

/**
 * 获取 Section 对象指针（轻量句柄，64 字节）
 * 
 * 这是双层架构的快速路径入口：
 * 1. Java 首先获取 Section* (64 字节)
 * 2. 读取 LODHeader 的 nonEmptyCount，如果为 0 直接返回空气（无需访问 data_）
 * 3. 如果需要具体方块，调用 getSectionData 获取 SectionData*
 * 
 * Section 内存布局 (64 字节):
 *   [0x00] LODHeader       (12 字节) - Java 可直接读取
 *   [0x0C] SectionState    (1 字节)  - 0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED
 *   [0x0D] flags           (1 字节)  - 标志位
 *   [0x0E] biome_palette_size (2 字节)
 *   [0x10] data_handle_    (4 字节)  - SectionData 句柄 (32位，需通过 API 转换)
 *   [0x14] version         (4 字节)  - 乐观并发版本号
 *   [0x18] dominant_biome  (2 字节)
 *   [0x1A] reserved        (2 字节)
 *   [0x1C] unified_complex_id (4 字节) - 统一复杂数据索引
 *   [0x20] reserved2       (32 字节) - 预留给未来扩展
 * 
 * @return Section* 指针，Section 不存在时会创建 EMPTY Section
 */
CRUST_API void* crust_getSection(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return world->getOrCreateSection(sx, sy, sz);
}

/**
 * 获取 SectionData 指针（完整数据，12480 字节）
 * 
 * 这是双层架构的慢速路径：
 * - 会自动 inflate Section 到 INFLATED 状态
 * - 返回完整的 SectionData 结构（Header + BlockData + LightData）
 * 
 * 注意：频繁调用会触发 inflate，应该优先使用 crust_getSection + 快速路径判断
 * 
 * @return SectionData* 指针，失败返回 nullptr
 */
CRUST_API void* crust_getSectionData(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return world->getSectionDataPtr(sx, sy, sz);
}

/**
 * [旧 API 兼容] 获取 SectionData 指针
 * @deprecated 使用 crust_getSection (快速) 或 crust_getSectionData (完整)
 */
CRUST_API void* crust_getSectionPtr(int worldId, int sx, int sy, int sz) {
    return crust_getSectionData(worldId, sx, sy, sz);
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

CRUST_API void crust_unloadChunk(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->unloadChunk(cx, cz);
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
 * Java 可以直接读取 Section 开头的 LODHeader 字段（偏移量固定）
 * 
 * LODHeader 内存布局 (12 字节):
 *   偏移 0x00: dominant_block_id (uint16_t) - 主导方块 ID
 *   偏移 0x02: nonEmptyCount     (uint16_t) - 非空方块计数
 *   偏移 0x04: tickingCount      (uint16_t) - 需要 tick 的方块计数
 *   偏移 0x06: fluidCount        (uint16_t) - 流体方块计数
 *   偏移 0x08: average_light     (uint8_t)  - 平均光照
 *   偏移 0x09: physics_mask      (uint8_t)  - 物理掩码
 *   偏移 0x0A: roughness         (uint8_t)  - 地形粗糙度
 *   偏移 0x0B: padding           (uint8_t)  - 对齐填充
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

// ============================================================================
// nonEmptyMask 同步 API
// ============================================================================

/**
 * 同步 Section 的 nonEmptyMask 状态
 * 
 * 当 Java 通过直接内存写入修改计数器后，需要调用此函数来同步
 * ChunkColumn 的 nonEmptyMask_ 位图。
 * 
 * @param worldId 世界 ID
 * @param sx Section X 坐标
 * @param sy Section Y 坐标
 * @param sz Section Z 坐标
 * @param isNonEmpty 是否包含非空气方块
 */
CRUST_API void crust_syncNonEmptyMask(int worldId, int sx, int sy, int sz, int isNonEmpty) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(sx, sz);
    if (!column) return;
    
    column->updateNonEmptyStatus(sy, isNonEmpty != 0);
}

/**
 * 增量更新计数器并同步 nonEmptyMask
 * 
 * 一次调用完成：
 * 1. 更新 Section 的 LODHeader 计数器
 * 2. 同步 ChunkColumn 的 nonEmptyMask_
 * 
 * @param worldId 世界 ID
 * @param sx Section X 坐标  
 * @param sy Section Y 坐标
 * @param sz Section Z 坐标
 * @param oldId 旧方块状态 ID
 * @param newId 新方块状态 ID
 */
CRUST_API void crust_updateCountersAndMask(int worldId, int sx, int sy, int sz, 
                                            uint16_t oldId, uint16_t newId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return;
    
    // 记录旧的非空计数
    uint16_t oldCount = section->getNonEmptyCount();
    
    // 更新计数器
    section->updateCounters(oldId, newId);
    
    // 获取新的非空计数
    uint16_t newCount = section->getNonEmptyCount();
    
    // 如果非空状态改变，更新 nonEmptyMask_
    bool wasNonEmpty = (oldCount > 0);
    bool isNonEmpty = (newCount > 0);
    
    if (wasNonEmpty != isNonEmpty) {
        ChunkColumn* column = world->getColumn(sx, sz);
        if (column) {
            column->updateNonEmptyStatus(sy, isNonEmpty);
        }
    }
}
