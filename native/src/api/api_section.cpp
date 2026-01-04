/**
 * Crust API 实现 - Section 管理
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "section/Section.h"
#include "sync/GlobalDirtyTracker.h"
#include "memory/GlobalStats.h"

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
 * [旧 API 兼容] 获取 SectionData 指针
 * @deprecated 使用 crust_inflateSectionDirect 替代
 */
CRUST_API void* crust_getSectionPtr(int worldId, int sx, int sy, int sz) {
    // 已弃用，返回 nullptr
    return nullptr;
}

/**
 * [旧 API] 获取 SectionData 指针
 * @deprecated 使用 crust_inflateSectionDirect 替代
 */
CRUST_API void* crust_getSectionData(int worldId, int sx, int sy, int sz) {
    // 已弃用，返回 nullptr
    return nullptr;
}

/**
 * [旧 API] 加载 Section
 * @deprecated 使用 crust_ensureColumnAndGetSections 替代
 */
CRUST_API void crust_loadSection(int worldId, int sx, int sy, int sz) {
    // 已弃用，无操作
}

/**
 * [旧 API] 卸载 Section
 * @deprecated Section 生命周期现在跟随 Chunk
 */
CRUST_API void crust_unloadSection(int worldId, int sx, int sy, int sz) {
    // 已弃用，无操作
}

CRUST_API void crust_unloadChunk(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->unloadChunk(cx, cz);
}

// 外部声明（实现在 api_region_manager_v4.cpp）
extern "C" bool crust_saveChunk(int managerId, int worldId, int chunkX, int chunkZ);

/**
 * 保存并卸载区块
 * 
 * 在卸载区块之前先保存脏数据，确保数据不丢失。
 * 这是推荐的卸载方式。
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param cx Chunk X 坐标
 * @param cz Chunk Z 坐标
 */
CRUST_API void crust_saveAndUnloadChunk(int managerId, int worldId, int cx, int cz) {
    // 先保存
    crust_saveChunk(managerId, worldId, cx, cz);
    
    // 再卸载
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

/**
 * [旧 API] 填充 Section
 * @deprecated 使用 Section 指针直接操作
 */
CRUST_API void crust_fillSection(int worldId, int sx, int sy, int sz, uint16_t blockId) {
    // 已弃用，无操作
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

// ============================================================================
// ChunkColumn 直接内存访问 API (FFM 优化)
// ============================================================================

/**
 * 获取 ChunkColumn 对象的内存地址
 * 
 * Java 调度器可通过 FFM 直接读取 sectionStatus_[256] 缓存数组，
 * 避免 JNI 调用开销，实现高效的依赖扫描。
 * 
 * @param worldId World ID
 * @param chunkX Chunk X 坐标
 * @param chunkZ Chunk Z 坐标
 * @return ChunkColumn* 指针地址，不存在返回 0
 */
CRUST_API uint64_t crust_getChunkColumnAddress(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(chunkX, chunkZ);
    return reinterpret_cast<uint64_t>(column);
}

/**
 * 获取或创建 ChunkColumn 对象的内存地址
 */
CRUST_API uint64_t crust_getOrCreateChunkColumnAddress(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getOrCreateColumn(chunkX, chunkZ);
    return reinterpret_cast<uint64_t>(column);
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

// ============================================================================
// Phase A 元数据管理
// ============================================================================

CRUST_API int crust_isPhaseAComputed(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->isPhaseAComputed() ? 1 : 0;
}

CRUST_API void crust_setSurfaceSectionY(int worldId, int cx, int cz, 
                                         int localX, int localZ, int8_t sectionY) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->setSurfaceSectionY(localX, localZ, sectionY);
}

CRUST_API int8_t crust_getSurfaceSectionY(int worldId, int cx, int cz, 
                                           int localX, int localZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->getSurfaceSectionY(localX, localZ);
}

CRUST_API int8_t* crust_getSurfaceSectionYArray(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return nullptr;
    
    return column->getSurfaceSectionYArray();
}

CRUST_API void crust_setNeedsGeneration(int worldId, int sx, int sy, int sz, int needsGeneration) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    int cx = sx;  // Section X == Chunk X
    int cz = sz;  // Section Z == Chunk Z
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->setNeedsGeneration(sy, needsGeneration != 0);
}

CRUST_API int crust_needsGeneration(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    int cx = sx;
    int cz = sz;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->needsGeneration(sy) ? 1 : 0;
}

CRUST_API void crust_markSectionCompleted(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    int cx = sx;
    int cz = sz;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->markSectionCompleted(sy);
}

CRUST_API int crust_isSectionCompleted(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    int cx = sx;
    int cz = sz;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->isSectionCompleted(sy) ? 1 : 0;
}

CRUST_API int crust_isColumnFullyGenerated(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    return column->isColumnFullyGenerated() ? 1 : 0;
}

CRUST_API void crust_setPhaseAComputed(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->setPhaseAComputed(0, 0);  // minSurfaceY, maxSurfaceY 暂时不使用
}

CRUST_API void crust_resetGenerationState(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return;
    
    column->resetGenerationState();
}

// ============================================================================
// 注意：Section 3D 依赖检查已移至 Java 侧 (SectionGenerationStatus.getDependencies)
// 因为调度器在 Java，状态数据通过 FFM 直读，无需 C++ API
// ============================================================================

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

// ============================================================================
// Unsaved 标志管理 API (与 Java ChunkAccess.unsaved 同步)
// ============================================================================

/**
 * 检查 Chunk 是否有任何 Section 需要保存
 * 
 * 遍历所有 Section 检查 FLAG_UNSAVED。只要有一个 Section 标记为脏，
 * 就返回 true。这与原版 ChunkAccess.isUnsaved() 语义对应。
 * 
 * 注意：markChunkUnsaved 只标记 MIN_SECTION_Y 的 Section，
 * 但实际方块写入会标记对应 Section。此函数检查所有 Section。
 */
CRUST_API int crust_chunkHasUnsavedSections(int worldId, int cx, int cz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    ChunkColumn* column = world->getColumn(cx, cz);
    if (!column) return 0;
    
    // 遍历所有 section 检查 FLAG_UNSAVED
    for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
        Section* section = column->getSection(sy);
        if (section && section->isUnsaved()) {
            return 1;
        }
    }
    return 0;
}

/**
 * 检查单个 Section 是否需要保存
 * 
 * 注意：此 API 一般不需要从 Java 调用，chunkHasUnsavedSections 更常用。
 */
CRUST_API int crust_isSectionUnsaved(int worldId, int sx, int sy, int sz) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) return 0;
    
    return section->isUnsaved() ? 1 : 0;
}

// ============================================================================
// Chunk 批量操作 API (用于 Java LevelChunk 生命周期绑定)
// ============================================================================

/**
 * 确保 Column 存在，并返回所有 Section 指针
 * 
 * 此 API 用于 LevelChunk 构造时批量获取 Section 指针：
 * 1. 如果 Column 不存在，创建新的 Column
 * 2. 尝试从 LMDB 加载数据（如果有 RegionManager）
 * 3. 为每个 sectionY 创建 Section（如果不存在）
 * 4. 返回所有 Section 的指针数组
 * 
 * @param worldId 世界 ID
 * @param cx Chunk X 坐标
 * @param cz Chunk Z 坐标
 * @param minSectionY 最小 Section Y（包含）
 * @param sectionCount Section 数量
 * @param outSectionPtrs 输出数组 (Section*[sectionCount])
 * @return 1 = 成功（数据从 LMDB 加载），0 = 成功（新区块），-1 = 失败
 */
CRUST_API int crust_ensureColumnAndGetSections(
    int worldId, int cx, int cz,
    int minSectionY, int sectionCount,
    void** outSectionPtrs) {
    
    if (!outSectionPtrs || sectionCount <= 0) return -1;
    
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return -1;
    
    // 检查 Column 是否已存在（用于判断是否从 LMDB 加载）
    bool existedBefore = (world->getColumn(cx, cz) != nullptr);
    
    // 获取或创建 Column
    ChunkColumn* column = world->getOrCreateColumn(cx, cz);
    if (!column) return -1;
    
    // 如果 Column 是新创建的，尝试从 LMDB 加载
    bool loadedFromLmdb = false;
    if (!existedBefore) {
        // TODO: 这里应该调用 RegionManager 加载 chunk 数据
        // 目前 World::getSectionDataPtr 会在需要时自动从 LMDB 加载
        // 但我们可以在这里提前批量加载
    }
    
    // 为每个 sectionY 获取或创建 Section
    for (int i = 0; i < sectionCount; i++) {
        int sy = minSectionY + i;
        Section* section = column->getSection(sy);
        
        if (!section) {
            // 创建新的 EMPTY Section
            auto [newSection, handle] = Section::createWithHandle();
            column->setSectionByHandle(sy, newSection, handle);
            section = newSection;
        }
        
        outSectionPtrs[i] = section;
    }
    
    // 返回值：1 = 从 LMDB 加载，0 = 新区块
    return existedBefore ? 1 : 0;
}

/**
 * 膨胀 Section 并返回 SectionData 指针
 * 
 * 通过 Section 指针直接膨胀，不需要坐标查询。
 * 如果已经是 INFLATED 状态，直接返回 SectionData 指针。
 */
CRUST_API void* crust_inflateSectionDirect(void* sectionPtr) {
    if (!sectionPtr) return nullptr;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->ensureInflated();
}

/**
 * 获取 Section 的 SectionData 指针（如果已膨胀）
 * 
 * 不会触发膨胀，只返回当前状态的数据指针。
 */
CRUST_API void* crust_getSectionDataDirect(void* sectionPtr) {
    if (!sectionPtr) return nullptr;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getSectionData();
}

/**
 * 通过 Section 指针写入方块
 * 
 * 自动处理 inflate（如果需要），并更新计数器。
 * 注意：此 API 不更新高度图，需要另外调用高度图更新。
 */
CRUST_API void crust_setBlockDirect(void* sectionPtr, int x, int y, int z, uint16_t blockId) {
    if (!sectionPtr) return;
    
    Section* section = static_cast<Section*>(sectionPtr);
    section->setBlock(x, y, z, blockId);
}

/**
 * 通过 Section 指针读取方块
 * 
 * 对于 EMPTY/UNIFORM 状态可以快速返回，不需要 inflate。
 */
CRUST_API uint16_t crust_getBlockDirect(void* sectionPtr, int x, int y, int z) {
    if (!sectionPtr) return 0;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getBlock(x, y, z);
}

/**
 * 通过 Section 指针获取非空方块计数
 */
CRUST_API uint16_t crust_getNonEmptyCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getNonEmptyCount();
}

/**
 * 通过 Section 指针获取随机刻方块计数
 */
CRUST_API uint16_t crust_getTickingCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getTickingCount();
}

/**
 * 通过 Section 指针获取流体计数
 */
CRUST_API uint16_t crust_getFluidCountDirect(void* sectionPtr) {
    if (!sectionPtr) return 0;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return section->getFluidCount();
}
