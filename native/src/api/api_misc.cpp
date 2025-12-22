/**
 * Crust API 实现 - 同步与统计
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "memory/GlobalStats.h"
#include "BlockStateRegistry.h"
#include "Logger.h"

using namespace crust;

// ============================================================================
// 日志系统
// ============================================================================

CRUST_API void crust_setLogCallback(CrustLogCallback callback) {
    Logger::instance().setCallback(callback);
}

CRUST_API void crust_setLogLevel(int level) {
    Logger::instance().setLevel(static_cast<LogLevel>(level));
}

CRUST_API int crust_getLogLevel() {
    return static_cast<int>(Logger::instance().getLevel());
}

CRUST_API void crust_log(int level, const char* category, const char* message) {
    Logger::instance().logMessage(static_cast<LogLevel>(level), category, message);
}

// ============================================================================
// 高度图
// ============================================================================

CRUST_API int crust_getHeight(int worldId, int x, int z, int type) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) {
        return -64;
    }
    
    return world->getHeight(x, z, type);
}

CRUST_API int16_t* crust_getHeightmapPtr(int worldId, int chunkX, int chunkZ, int type) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return world->getHeightmapPtr(chunkX, chunkZ, type);
}

CRUST_API int16_t* crust_getHeightmapDataPtr(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return nullptr;
    return world->getHeightmapDataPtr(chunkX, chunkZ);
}

CRUST_API void crust_updateHeight(int worldId, int x, int y, int z, uint16_t blockId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->updateHeight(x, y, z, blockId);
}

CRUST_API void crust_recalculateHeightmap(int worldId, int chunkX, int chunkZ) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->recalculateHeightmap(chunkX, chunkZ);
}

CRUST_API void crust_setHeightmapData(int worldId, int chunkX, int chunkZ, int type, const int16_t* data) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return;
    world->setHeightmapData(chunkX, chunkZ, type, data);
}

CRUST_API int crust_getHeightmapData(int worldId, int chunkX, int chunkZ, int type, int16_t* outData) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return world->getHeightmapData(chunkX, chunkZ, type, outData) ? 1 : 0;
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
// 内存统计（基础）
// ============================================================================

CRUST_API int64_t crust_getMemoryUsage(int worldId) {
    World* world = WorldManager::getInstance().getWorld(worldId);
    if (!world) return 0;
    return static_cast<int64_t>(world->getEstimatedMemoryUsage());
}

CRUST_API int64_t crust_getTotalSectionsAllocated() {
    return GlobalStats::getInstance().getTotalSectionsAllocated();
}

CRUST_API int64_t crust_getSectionsFree() {
    // 简化版无池管理,始终为0
    return 0;
}

// ============================================================================
// 增强统计 API
// ============================================================================

CRUST_API void crust_getStats(CrustStatsFFM* outStats) {
    if (!outStats) return;
    
    CrustStats stats = GlobalStats::getInstance().getSnapshot();
    
    outStats->sectionsTotal = stats.sectionsTotal;
    outStats->sectionsEmpty = stats.sectionsEmpty;
    outStats->sectionsUniform = stats.sectionsUniform;
    outStats->sectionsLodOnly = stats.sectionsLodOnly;
    outStats->sectionsInflated = stats.sectionsInflated;
    
    outStats->sectionDataAllocated = stats.sectionDataAllocated;
    outStats->sectionDataCumulative = stats.sectionDataCumulative;
    outStats->sectionDataReleased = stats.sectionDataReleased;
    
    outStats->totalInflates = stats.totalInflates;
    outStats->totalDeflates = stats.totalDeflates;
    outStats->cowTriggers = stats.cowTriggers;
    
    outStats->memoryHandles = stats.memoryHandles;
    outStats->memorySectionData = stats.memorySectionData;
    outStats->memoryTotal = stats.memoryTotal;
    
    outStats->worldCount = stats.worldCount;
    outStats->padding = 0;
}

CRUST_API int64_t crust_getSectionsByState(int state) {
    if (state < 0 || state > 3) return 0;
    return GlobalStats::getInstance().getSectionsByState(static_cast<SectionState>(state));
}

CRUST_API int64_t crust_getSectionDataCount() {
    return GlobalStats::getInstance().getCurrentSectionDataCount();
}

CRUST_API int64_t crust_getInflateCount() {
    return GlobalStats::getInstance().getTotalInflates();
}

CRUST_API int64_t crust_getDeflateCount() {
    return GlobalStats::getInstance().getTotalDeflates();
}

CRUST_API int64_t crust_getCowCount() {
    return GlobalStats::getInstance().getTotalCowTriggers();
}

CRUST_API void crust_resetStats() {
    GlobalStats::getInstance().reset();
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

// ============================================================================
// 方块属性注册 (BlockStateRegistry)
// ============================================================================

CRUST_API void crust_initBlockStateRegistry(int maxStateId) {
    BlockStateRegistry::instance().initialize(maxStateId);
}

CRUST_API void crust_setBlockFlags(uint16_t stateId, uint8_t flags) {
    BlockStateRegistry::instance().setBlockFlags(stateId, static_cast<BlockFlags>(flags));
}

CRUST_API void crust_setBlockFlagsBulk(uint16_t* stateIds, uint8_t* flags, int count) {
    auto& registry = BlockStateRegistry::instance();
    for (int i = 0; i < count; i++) {
        registry.setBlockFlags(stateIds[i], static_cast<BlockFlags>(flags[i]));
    }
}

CRUST_API void crust_setBlockLightProperties(uint16_t stateId, uint8_t emission, uint8_t opacity) {
    BlockStateRegistry::instance().setLightProperties(stateId, emission, opacity);
}

CRUST_API void crust_setBlockLightPropertiesBulk(uint16_t* stateIds, uint8_t* emissions, 
                                                   uint8_t* opacities, int count) {
    auto& registry = BlockStateRegistry::instance();
    for (int i = 0; i < count; i++) {
        registry.setLightProperties(stateIds[i], emissions[i], opacities[i]);
    }
}

CRUST_API void crust_setBlockFaceOcclusion(uint16_t stateId, uint8_t faceOcclusion) {
    BlockStateRegistry::instance().setFaceOcclusion(stateId, faceOcclusion);
}

CRUST_API void crust_setBlockFaceOcclusionBulk(uint16_t* stateIds, uint8_t* faceOcclusions, int count) {
    auto& registry = BlockStateRegistry::instance();
    for (int i = 0; i < count; i++) {
        registry.setFaceOcclusion(stateIds[i], faceOcclusions[i]);
    }
}
