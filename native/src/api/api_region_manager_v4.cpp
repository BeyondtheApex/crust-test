/**
 * api_region_manager.cpp - V4 区域管理器 API 
 * 
 * 使用 LMDB 后端，支持单 chunk 随机读写
 */

#include "crust_api.h"
#include "io/CrustRegionManagerV4.h"
#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "sync/DirtyTracker.h"
#include "Logger.h"
#include "ankerl/unordered_dense.h"
#include <unordered_map>
#include <mutex>
#include <memory>

// 日志类别
static const char* const LOG_CAT = "RegionManagerV4";

// 使用显式命名空间
using crust::World;
using crust::WorldManager;
using crust::ChunkColumn;
using crust::DirtyTracker;
using crust::DirtyType;
using crust::io::RegionManagerV4;
using crust::io::CompressionConfig;
using crust::io::chunkToRegion;
using crust::io::REGION_SIZE;

// ============================================================================
// 全局 RegionManagerV4 管理
// ============================================================================

static std::mutex g_managerMutex;
static std::unordered_map<int, std::unique_ptr<RegionManagerV4>> g_managers;
static int g_nextManagerId = 1;

// ============================================================================
// RegionManager 生命周期
// ============================================================================

CRUST_API int crust_createRegionManager(const char* basePath,
                                         int8_t minSectionY,
                                         int8_t maxSectionY) {
    if (!basePath) {
        LOG_ERROR(LOG_CAT, "crust_createRegionManager: basePath is null");
        return -1;
    }
    
    try {
        LOG_INFO(LOG_CAT, "crust_createRegionManager: path=%s, minY=%d, maxY=%d", 
                 basePath, (int)minSectionY, (int)maxSectionY);
        
        RegionManagerV4::Options options;
        options.basePath = basePath;
        options.minSectionY = minSectionY;
        options.maxSectionY = maxSectionY;
        options.createDirs = true;
        options.compression = CompressionConfig::balanced();
        
        auto manager = std::make_unique<RegionManagerV4>(options);
        
        std::lock_guard<std::mutex> lock(g_managerMutex);
        int id = g_nextManagerId++;
        g_managers[id] = std::move(manager);
        
        LOG_INFO(LOG_CAT, "crust_createRegionManager: success, id=%d", id);
        return id;
        
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_createRegionManager('%s') exception: %s", basePath, e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_createRegionManager('%s') unknown exception", basePath);
        return -1;
    }
}

CRUST_API void crust_destroyRegionManager(int managerId) {
    try {
        LOG_INFO(LOG_CAT, "crust_destroyRegionManager: id=%d", managerId);
        std::lock_guard<std::mutex> lock(g_managerMutex);
        g_managers.erase(managerId);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_destroyRegionManager(%d) exception: %s", managerId, e.what());
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_destroyRegionManager(%d) unknown exception", managerId);
    }
}

// 获取 Manager 的辅助函数
static RegionManagerV4* getManager(int managerId) {
    std::lock_guard<std::mutex> lock(g_managerMutex);
    auto it = g_managers.find(managerId);
    return it != g_managers.end() ? it->second.get() : nullptr;
}

CRUST_API bool crust_bindWorldToRegionManager(int worldId, int managerId) {
    try {
        World* world = WorldManager::getInstance().getWorld(worldId);
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_bindWorldToRegionManager: world %d not found", worldId);
            return false;
        }
        
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_bindWorldToRegionManager: manager %d not found", managerId);
            return false;
        }
        
        world->bindRegionManager(manager);
        LOG_INFO(LOG_CAT, "crust_bindWorldToRegionManager: world %d -> manager %d", worldId, managerId);
        return true;
        
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_bindWorldToRegionManager exception: %s", e.what());
        return false;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_bindWorldToRegionManager unknown exception");
        return false;
    }
}

// ============================================================================
// 一级索引查询
// ============================================================================

CRUST_API void crust_chunkToRegion(int32_t chunkX, int32_t chunkZ,
                                    int32_t* outRegionX, int32_t* outRegionZ) {
    if (outRegionX) *outRegionX = chunkToRegion(chunkX);
    if (outRegionZ) *outRegionZ = chunkToRegion(chunkZ);
}

CRUST_API int32_t crust_getRegionSize() {
    return REGION_SIZE;
}

CRUST_API bool crust_regionFileExists(int managerId, 
                                       int32_t chunkX, int32_t chunkZ) {
    RegionManagerV4* manager = getManager(managerId);
    if (!manager) return false;
    return manager->regionExists(chunkX, chunkZ);
}

CRUST_API bool crust_chunkExistsInFile(int managerId,
                                        int32_t chunkX, int32_t chunkZ) {
    RegionManagerV4* manager = getManager(managerId);
    if (!manager) return false;
    return manager->chunkExists(chunkX, chunkZ);
}

// ============================================================================
// 单 Chunk 操作 (V4 核心功能)
// ============================================================================

CRUST_API bool crust_saveChunk(int managerId, int worldId,
                                int32_t chunkX, int32_t chunkZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_saveChunk: manager %d not found", managerId);
            return false;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_saveChunk: world %d not found", worldId);
            return false;
        }
        
        return manager->saveChunkFromWorld(world, chunkX, chunkZ);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_saveChunk(%d,%d,%d,%d) exception: %s", 
                  managerId, worldId, chunkX, chunkZ, e.what());
        return false;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_saveChunk(%d,%d,%d,%d) unknown exception", 
                  managerId, worldId, chunkX, chunkZ);
        return false;
    }
}

CRUST_API bool crust_deleteChunk(int managerId,
                                  int32_t chunkX, int32_t chunkZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_deleteChunk: manager %d not found", managerId);
            return false;
        }
        
        return manager->deleteChunk(chunkX, chunkZ);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_deleteChunk(%d,%d,%d) exception: %s", 
                  managerId, chunkX, chunkZ, e.what());
        return false;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_deleteChunk(%d,%d,%d) unknown exception", 
                  managerId, chunkX, chunkZ);
        return false;
    }
}

// ============================================================================
// 批量写入操作 (World → 文件)
// ============================================================================

CRUST_API int crust_saveRegion(int managerId, int worldId,
                                int32_t regionX, int32_t regionZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_saveRegion: manager %d not found", managerId);
            return -1;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_saveRegion: world %d not found", worldId);
            return -1;
        }
        
        return manager->saveRegion(world, regionX, regionZ);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_saveRegion exception: %s", e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_saveRegion unknown exception");
        return -1;
    }
}

// ============================================================================
// 基于 Per-World DirtyTracker 的保存 API
// ============================================================================

CRUST_API int crust_hasDirtySections(int worldId) {
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return 0;
    
    return world->getContext().getDirtyTracker().getDirtyCount(DirtyType::UNSAVED) > 0 ? 1 : 0;
}

CRUST_API int crust_saveDirtySections(int managerId, int worldId) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_saveDirtySections: manager %d not found", managerId);
            return -1;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_saveDirtySections: world %d not found or no context", worldId);
            return -1;
        }
        
        auto& dirtyTracker = world->getContext().getDirtyTracker();
        
        // 循环处理所有脏 Section（每次最多 81920 个）
        constexpr int MAX_BATCH = 81920;
        int64_t dirtyPositions[MAX_BATCH];
        
        ankerl::unordered_dense::set<int64_t> allDirtyChunks;
        int totalSectionsConsumed = 0;
        
        // 循环直到消耗完所有脏位置
        while (true) {
            int count = dirtyTracker.consumeDirtyPositions(
                DirtyType::UNSAVED, dirtyPositions, MAX_BATCH
            );
            
            if (count == 0) {
                break;  // 没有更多脏数据
            }
            
            totalSectionsConsumed += count;
            
            // 按 Chunk 坐标聚合
            for (int i = 0; i < count; ++i) {
                int sx, sy, sz;
                DirtyTracker::unpackSectionPos(dirtyPositions[i], sx, sy, sz);
                // Section 坐标的 X/Z 就是 Chunk 坐标
                int64_t chunkKey = (static_cast<int64_t>(sx) & 0xFFFFFFFF) | 
                                   ((static_cast<int64_t>(sz) & 0xFFFFFFFF) << 32);
                allDirtyChunks.insert(chunkKey);
            }
            
            // 如果没有拿满一批，说明已经处理完了
            if (count < MAX_BATCH) {
                break;
            }
        }
        
        if (allDirtyChunks.empty()) {
            return 0;  // 没有脏数据
        }
        
        // 保存每个脏 Chunk
        int savedSections = 0;
        for (int64_t chunkKey : allDirtyChunks) {
            int cx = static_cast<int32_t>(chunkKey);
            int cz = static_cast<int32_t>(chunkKey >> 32);
            
            ChunkColumn* column = world->getColumn(cx, cz);
            if (column && manager->saveChunk(column)) {
                savedSections += column->getSectionCount();
            }
        }
        
        LOG_INFO(LOG_CAT, "crust_saveDirtySections: consumed %d dirty sections, saved %d sections from %zu chunks", 
                  totalSectionsConsumed, savedSections, allDirtyChunks.size());
        
        return savedSections;
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_saveDirtySections exception: %s", e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_saveDirtySections unknown exception");
        return -1;
    }
}

CRUST_API int crust_saveAllChunks(int managerId, int worldId) {
    // 注意: World 没有公开遍历所有 ChunkColumn 的方法
    // 这个功能需要 Java 端提供 chunk 坐标范围
    // 暂时返回 -1 表示不支持
    // 建议使用 crust_saveChunksInRange 替代
    (void)managerId;
    (void)worldId;
    return -1;
}

CRUST_API int crust_saveChunksInRange(int managerId, int worldId,
                                       int32_t minCx, int32_t minCz,
                                       int32_t maxCx, int32_t maxCz) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_saveChunksInRange: manager %d not found", managerId);
            return -1;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_saveChunksInRange: world %d not found", worldId);
            return -1;
        }
        
        return manager->saveChunksInRange(world, minCx, minCz, maxCx, maxCz);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_saveChunksInRange exception: %s", e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_saveChunksInRange unknown exception");
        return -1;
    }
}

// ============================================================================
// 读取操作 (文件 → World)
// ============================================================================

CRUST_API bool crust_loadChunk(int managerId, int worldId,
                                int32_t chunkX, int32_t chunkZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_loadChunk: manager %d not found", managerId);
            return false;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_loadChunk: world %d not found", worldId);
            return false;
        }
        
        return manager->loadChunk(world, chunkX, chunkZ);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_loadChunk(%d,%d,%d,%d) exception: %s", 
                  managerId, worldId, chunkX, chunkZ, e.what());
        return false;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_loadChunk(%d,%d,%d,%d) unknown exception", 
                  managerId, worldId, chunkX, chunkZ);
        return false;
    }
}

CRUST_API int crust_loadRegionEx(int managerId, int worldId,
                                  int32_t regionX, int32_t regionZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_loadRegionEx: manager %d not found", managerId);
            return -1;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_loadRegionEx: world %d not found", worldId);
            return -1;
        }
        
        return manager->loadRegion(world, regionX, regionZ);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_loadRegionEx exception: %s", e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_loadRegionEx unknown exception");
        return -1;
    }
}

CRUST_API int crust_loadChunksInRange(int managerId, int worldId,
                                       int32_t minCx, int32_t minCz,
                                       int32_t maxCx, int32_t maxCz) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (!manager) {
            LOG_ERROR(LOG_CAT, "crust_loadChunksInRange: manager %d not found", managerId);
            return -1;
        }
        
        World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
        if (!world) {
            LOG_ERROR(LOG_CAT, "crust_loadChunksInRange: world %d not found", worldId);
            return -1;
        }
        
        return manager->loadChunksInRange(world, minCx, minCz, maxCx, maxCz);
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_loadChunksInRange exception: %s", e.what());
        return -1;
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_loadChunksInRange unknown exception");
        return -1;
    }
}

// ============================================================================
// 缓存管理 (V4)
// ============================================================================

CRUST_API void crust_flushRegionManager(int managerId) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (manager) {
            manager->flush();
        } else {
            LOG_ERROR(LOG_CAT, "crust_flushRegionManager: manager %d not found", managerId);
        }
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_flushRegionManager(%d) exception: %s", managerId, e.what());
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_flushRegionManager(%d) unknown exception", managerId);
    }
}

CRUST_API void crust_closeRegion(int managerId, int32_t regionX, int32_t regionZ) {
    try {
        RegionManagerV4* manager = getManager(managerId);
        if (manager) {
            manager->closeRegion(regionX, regionZ);
        } else {
            LOG_ERROR(LOG_CAT, "crust_closeRegion: manager %d not found", managerId);
        }
    } catch (const std::exception& e) {
        LOG_ERROR(LOG_CAT, "crust_closeRegion(%d,%d,%d) exception: %s", 
                  managerId, regionX, regionZ, e.what());
    } catch (...) {
        LOG_ERROR(LOG_CAT, "crust_closeRegion(%d,%d,%d) unknown exception", 
                  managerId, regionX, regionZ);
    }
}
