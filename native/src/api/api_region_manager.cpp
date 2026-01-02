/**
 * api_region_manager.cpp - 区域管理器 API 
 * 
 * 暴露给 Java 调用的二级索引 API
 */

#include "crust_api.h"
#include "io/CrustRegionManager.h"
#include "world/World.h"
#include <unordered_map>
#include <mutex>
#include <memory>

// 使用显式命名空间避免歧义
using crust::World;
using crust::WorldManager;
using crust::io::RegionManager;
using crust::io::CompressionConfig;
using crust::io::chunkToRegion;
using crust::io::REGION_SIZE;

// ============================================================================
// 全局 RegionManager 管理
// ============================================================================

static std::mutex g_managerMutex;
static std::unordered_map<int, std::unique_ptr<RegionManager>> g_managers;
static int g_nextManagerId = 1;

// ============================================================================
// RegionManager 生命周期
// ============================================================================

/**
 * 创建 RegionManager
 * 
 * @param basePath 区域文件存储目录
 * @param minSectionY 最小 Section Y
 * @param maxSectionY 最大 Section Y
 * @return Manager ID，失败返回 -1
 */
CRUST_API int crust_createRegionManager(const char* basePath,
                                         int8_t minSectionY,
                                         int8_t maxSectionY) {
    if (!basePath) return -1;
    
    try {
        RegionManager::Options options;
        options.basePath = basePath;
        options.minSectionY = minSectionY;
        options.maxSectionY = maxSectionY;
        options.createDirs = true;
        options.compression = CompressionConfig::balanced();
        
        auto manager = std::make_unique<RegionManager>(options);
        
        std::lock_guard<std::mutex> lock(g_managerMutex);
        int id = g_nextManagerId++;
        g_managers[id] = std::move(manager);
        return id;
        
    } catch (...) {
        return -1;
    }
}

/**
 * 销毁 RegionManager
 */
CRUST_API void crust_destroyRegionManager(int managerId) {
    std::lock_guard<std::mutex> lock(g_managerMutex);
    g_managers.erase(managerId);
}

// 获取 Manager 的辅助函数
static RegionManager* getManager(int managerId) {
    std::lock_guard<std::mutex> lock(g_managerMutex);
    auto it = g_managers.find(managerId);
    return it != g_managers.end() ? it->second.get() : nullptr;
}

// ============================================================================
// 一级索引查询
// ============================================================================

/**
 * 获取 chunk 所属的区域坐标
 * 
 * @param chunkX Chunk X 坐标
 * @param chunkZ Chunk Z 坐标
 * @param outRegionX 输出: 区域 X 坐标
 * @param outRegionZ 输出: 区域 Z 坐标
 */
CRUST_API void crust_chunkToRegion(int32_t chunkX, int32_t chunkZ,
                                    int32_t* outRegionX, int32_t* outRegionZ) {
    if (outRegionX) *outRegionX = chunkToRegion(chunkX);
    if (outRegionZ) *outRegionZ = chunkToRegion(chunkZ);
}

/**
 * 获取区域大小常量
 */
CRUST_API int32_t crust_getRegionSize() {
    return REGION_SIZE;
}

/**
 * 检查区域文件是否存在
 */
CRUST_API bool crust_regionFileExists(int managerId, 
                                       int32_t chunkX, int32_t chunkZ) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return false;
    return manager->regionFileExists(chunkX, chunkZ);
}

/**
 * 检查 chunk 是否存在于文件中
 */
CRUST_API bool crust_chunkExistsInFile(int managerId,
                                        int32_t chunkX, int32_t chunkZ) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return false;
    return manager->chunkExistsInFile(chunkX, chunkZ);
}

// ============================================================================
// 写入操作 (World → 文件)
// ============================================================================

/**
 * 保存单个区域
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param regionX 区域 X 坐标
 * @param regionZ 区域 Z 坐标
 * @return 保存的 chunk 数量，失败返回 -1
 */
CRUST_API int crust_saveRegion(int managerId, int worldId,
                                int32_t regionX, int32_t regionZ) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return -1;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return -1;
    
    return manager->saveRegion(world, regionX, regionZ);
}

/**
 * 保存 World 中所有 chunks
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @return 保存的 chunk 数量，失败返回 -1
 */
CRUST_API int crust_saveAllChunks(int managerId, int worldId) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return -1;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return -1;
    
    return manager->saveAllChunks(world);
}

/**
 * 保存指定范围内的 chunks
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param minCx, minCz 最小 chunk 坐标
 * @param maxCx, maxCz 最大 chunk 坐标
 * @return 保存的 chunk 数量，失败返回 -1
 */
CRUST_API int crust_saveChunksInRange(int managerId, int worldId,
                                       int32_t minCx, int32_t minCz,
                                       int32_t maxCx, int32_t maxCz) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return -1;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return -1;
    
    return manager->saveChunksInRange(world, minCx, minCz, maxCx, maxCz);
}

// ============================================================================
// 读取操作 (文件 → World)
// ============================================================================

/**
 * 加载单个 chunk
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param chunkX Chunk X 坐标
 * @param chunkZ Chunk Z 坐标
 * @return 成功返回 true
 */
CRUST_API bool crust_loadChunk(int managerId, int worldId,
                                int32_t chunkX, int32_t chunkZ) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return false;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return false;
    
    return manager->loadChunk(world, chunkX, chunkZ);
}

/**
 * 加载单个区域 (使用 RegionManager)
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param regionX 区域 X 坐标
 * @param regionZ 区域 Z 坐标
 * @return 加载的 chunk 数量，失败返回 -1
 */
CRUST_API int crust_loadRegionEx(int managerId, int worldId,
                                  int32_t regionX, int32_t regionZ) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return -1;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return -1;
    
    return manager->loadRegion(world, regionX, regionZ);
}

/**
 * 加载指定范围内的 chunks
 * 
 * @param managerId RegionManager ID
 * @param worldId World ID
 * @param minCx, minCz 最小 chunk 坐标
 * @param maxCx, maxCz 最大 chunk 坐标
 * @return 加载的 chunk 数量，失败返回 -1
 */
CRUST_API int crust_loadChunksInRange(int managerId, int worldId,
                                       int32_t minCx, int32_t minCz,
                                       int32_t maxCx, int32_t maxCz) {
    RegionManager* manager = getManager(managerId);
    if (!manager) return -1;
    
    World* world = static_cast<World*>(WorldManager::getInstance().getWorld(worldId));
    if (!world) return false;
    
    return manager->loadChunksInRange(world, minCx, minCz, maxCx, maxCz);
}

