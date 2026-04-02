/**
 * Crust API - 光照引擎接口实现
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "lighting/LightEngine.h"
#include "section/Section.h"
#include "memory/SectionData.h"
#include "memory/SectionPool.h"
#include "sync/DirtyTracker.h"
#include "scheduler/ServiceScheduler.h"
#include <vector>

using namespace crust;

// 内部接口: 从 api_scheduler.cpp 获取全局调度器
namespace crust { namespace internal {
    scheduler::ServiceScheduler* getGlobalScheduler();
}}

// ============================================================================
// 光照引擎 API
// ============================================================================

CRUST_API void crust_checkBlockLight(int worldId, int x, int y, int z, 
                                      uint16_t oldBlockId, uint16_t newBlockId) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->checkBlock(world, x, y, z, oldBlockId, newBlockId);
    }
}

CRUST_API int crust_runLightUpdates(int worldId, int maxUpdates) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        return lightEngine->runLightUpdates(world, maxUpdates);
    }
    return 0;
}

CRUST_API int crust_hasLightWork(int worldId) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        return lightEngine->hasWork() ? 1 : 0;
    }
    return 0;
}

CRUST_API int crust_getLightAffectedSections(int worldId, int64_t* outPositions, int maxCount) {
    if (!outPositions || maxCount <= 0) return 0;
    
    // 使用 per-world DirtyTracker
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    // 使用 forEachDirty 遍历脏坐标，然后清除
    auto& tracker = world->getContext().getDirtyTracker();
    int count = 0;
    
    tracker.forEachDirty(DirtyType::LIGHT_AFFECTED, [&](int sx, int sy, int sz) -> bool {
        if (count >= maxCount) return false;  // 停止迭代
        outPositions[count++] = DirtyTracker::packSectionPos(sx, sy, sz);
        return true;  // 继续迭代
    });
    
    // 清除已消费的脏标记
    if (count > 0) {
        tracker.clearAll(DirtyType::LIGHT_AFFECTED);
    }
    
    return count;
}

CRUST_API void crust_updateSectionStatus(int worldId, int sx, int sy, int sz, int isEmpty) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->updateSectionStatus(sx, sy, sz, isEmpty != 0);
    }
}

CRUST_API void crust_checkChunkEdges(int worldId, int chunkX, int chunkZ) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->checkChunkEdges(world, chunkX, chunkZ);
    }
}

CRUST_API uint8_t crust_getBlockLight(int worldId, int x, int y, int z) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    Section* section = world->getSection(x >> 4, y >> 4, z >> 4);
    if (!section) return 0;
    
    auto& pool = world->getContext().getSectionDataPool();
    SectionData* data = section->getSectionData(pool);
    if (!data) {
        // LOD/Uniform 状态返回 uniform 光照
        return section->getLOD().getUniformBlockLight();
    }
    
    int index = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    return getNibble(data->block_light, index);
}

CRUST_API uint8_t crust_getSkyLight(int worldId, int x, int y, int z) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    Section* section = world->getSection(x >> 4, y >> 4, z >> 4);
    if (!section) return 0;
    
    auto& pool = world->getContext().getSectionDataPool();
    SectionData* data = section->getSectionData(pool);
    if (!data) {
        // LOD/Uniform 状态返回 uniform 光照
        return section->getLOD().getUniformSkyLight();
    }
    
    int index = ((y & 15) << 8) | ((z & 15) << 4) | (x & 15);
    return getNibble(data->sky_light, index);
}

CRUST_API void crust_initializeSkyLight(int worldId, int chunkX, int chunkZ) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->initializeSkyLight(world, chunkX, chunkZ);
    }
}

CRUST_API void crust_initializeChunkLight(int worldId, int chunkX, int chunkZ) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->initializeChunkLight(world, chunkX, chunkZ);
    }
}

CRUST_API void crust_propagateChunkLight(int worldId, int chunkX, int chunkZ) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->propagateChunkLight(world, chunkX, chunkZ);
    }
}

CRUST_API void crust_lightChunk(int worldId, int chunkX, int chunkZ) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (lightEngine) {
        lightEngine->lightChunk(world, chunkX, chunkZ);
    }
}

CRUST_API void crust_lightChunkBatch(int worldId, const int* chunkCoords, int count) {
    if (count <= 0 || !chunkCoords) return;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return;
    
    LightEngine* lightEngine = world->getLightEngine();
    if (!lightEngine) return;
    
    // 将交错数组 [x0,z0, x1,z1, ...] 转换为 ChunkCoord 数组
    std::vector<ChunkCoord> coords(count);
    for (int i = 0; i < count; ++i) {
        coords[i].x = chunkCoords[i * 2];
        coords[i].z = chunkCoords[i * 2 + 1];
    }
    
    // 获取全局调度器
    scheduler::ServiceScheduler* sched = internal::getGlobalScheduler();
    
    lightEngine->lightChunkBatch(world, coords.data(), count, sched);
}

// ============================================================================
// 光照数据零拷贝访问 (Column-based API 位于 api_column.cpp)
// 以下旧版 worldId API 已删除，请使用 Column-based API:
//   crust_getSectionBlockLightPtr -> crust_getColumnSectionBlockLightPtr
//   crust_getSectionSkyLightPtr   -> crust_getColumnSectionSkyLightPtr
//   crust_setSectionBlockLight    -> crust_setColumnSectionBlockLight
//   crust_setSectionSkyLight      -> crust_setColumnSectionSkyLight  
//   crust_getSectionDataPtr       -> crust_getColumnSectionData
//   crust_isSectionUniform        -> crust_isColumnSectionUniform
//   crust_getUniformLight         -> crust_getColumnUniformLight
// ============================================================================

CRUST_API void crust_debugSectionLight(int worldId, int sx, int sy, int sz) {
    char msg[256];
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) {
        snprintf(msg, sizeof(msg), "Section (%d, %d, %d): World %d not found", sx, sy, sz, worldId);
        crust_log(CRUST_LOG_INFO, "LightDebug", msg);
        return;
    }
    
    Section* section = world->getSection(sx, sy, sz);
    if (!section) {
        snprintf(msg, sizeof(msg), "Section (%d, %d, %d): Section not found", sx, sy, sz);
        crust_log(CRUST_LOG_INFO, "LightDebug", msg);
        return;
    }
    
    auto& pool = world->getContext().getSectionDataPool();
    SectionData* data = section->getSectionData(pool);
    if (!data) {
        const auto& lod = section->getLOD();
        snprintf(msg, sizeof(msg), "Section (%d, %d, %d): UNIFORM block=%d sky=%d",
                 sx, sy, sz, lod.getUniformBlockLight(), lod.getUniformSkyLight());
        crust_log(CRUST_LOG_INFO, "LightDebug", msg);
        return;
    }
    
    // 计算非零光照值数量
    int nonZeroBlock = 0;
    int nonZeroSky = 0;
    for (int i = 0; i < 2048; ++i) {
        uint8_t b = data->block_light[i];
        uint8_t s = data->sky_light[i];
        if ((b & 0x0F) != 0) nonZeroBlock++;
        if ((b >> 4) != 0) nonZeroBlock++;
        if ((s & 0x0F) != 0) nonZeroSky++;
        if ((s >> 4) != 0) nonZeroSky++;
    }
    
    snprintf(msg, sizeof(msg), "Section (%d, %d, %d): INFLATED, nonZeroBlock=%d nonZeroSky=%d",
             sx, sy, sz, nonZeroBlock, nonZeroSky);
    crust_log(CRUST_LOG_INFO, "LightDebug", msg);
}
