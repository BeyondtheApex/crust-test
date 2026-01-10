/**
 * Crust API 实现 - 同步与统计
 */

#include "crust_api.h"
#include "world/World.h"
#include "world/ChunkColumn.h"
#include "memory/GlobalStats.h"
#include "memory/SectionPool.h"
#include "memory/GlobalPools.h"
#include "BlockStateRegistry.h"
#include "Logger.h"
#include <vector>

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
    
    // 更新 ProcessRegistry 中的 BlockRegistry 共享内存名称
    const auto& shmName = BlockStateRegistry::instance().getSharedMemoryName();
    if (!shmName.empty()) {
        GlobalPools::getInstance().getProcessRegistry().setBlockRegistryName(shmName.c_str());
    }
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

CRUST_API void crust_setBlockMapColor(uint16_t stateId, uint8_t colorId) {
    BlockStateRegistry::instance().setMapColor(stateId, colorId);
}

CRUST_API void crust_setBlockMapColorBulk(uint16_t* stateIds, uint8_t* colorIds, int count) {
    auto& registry = BlockStateRegistry::instance();
    for (int i = 0; i < count; i++) {
        registry.setMapColor(stateIds[i], colorIds[i]);
    }
}

// ============================================================================
// 进程注册表 API (GUI 使用)
// ============================================================================

#include "memory/GlobalPools.h"
#include "ipc/ProcessRegistry.h"

/**
 * 打开进程注册表 (只读模式)
 * @param outHandle 输出句柄
 * @return 是否成功
 */
CRUST_API int crust_openProcessRegistry(void** outHandle) {
    if (!outHandle) return 0;
    
    auto* registry = new ipc::ProcessRegistry();
    if (!registry->openReadOnly()) {
        delete registry;
        *outHandle = nullptr;
        return 0;
    }
    
    *outHandle = registry;
    return 1;
}

/**
 * 关闭进程注册表
 */
CRUST_API void crust_closeProcessRegistry(void* handle) {
    if (!handle) return;
    auto* registry = static_cast<ipc::ProcessRegistry*>(handle);
    delete registry;
}

/**
 * 获取活跃进程数量
 */
CRUST_API int crust_getActiveProcessCount(void* handle) {
    if (!handle) return 0;
    auto* registry = static_cast<ipc::ProcessRegistry*>(handle);
    auto processes = registry->getActiveProcesses();
    return static_cast<int>(processes.size());
}

/**
 * 获取活跃进程信息
 * @param handle 注册表句柄
 * @param index 进程索引
 * @param outPid 输出 PID
 * @param outIpcChannelName 输出 IPC 通道名 (需分配至少 128 字节)
 * @param outWorldCount 输出世界数量
 * @return 是否成功
 */
CRUST_API int crust_getProcessInfo(void* handle, int index,
                                   uint32_t* outPid,
                                   char* outIpcChannelName,
                                   int* outWorldCount) {
    if (!handle) return 0;
    auto* registry = static_cast<ipc::ProcessRegistry*>(handle);
    auto processes = registry->getActiveProcesses();
    
    if (index < 0 || index >= static_cast<int>(processes.size())) {
        return 0;
    }
    
    const auto& entry = processes[index];
    if (outPid) *outPid = entry.pid;
    if (outIpcChannelName) {
        std::strncpy(outIpcChannelName, entry.ipcChannelName, 
                     ipc::IPC_CHANNEL_NAME_MAX_LEN);
    }
    if (outWorldCount) *outWorldCount = entry.worldCount;
    
    return 1;
}

/**
 * 获取进程的世界信息
 * @param handle 注册表句柄
 * @param processIndex 进程索引
 * @param worldIndex 世界索引
 * @param outWorldId 输出世界 ID
 * @param outWorldName 输出世界名称 (需分配至少 64 字节)
 * @param outSharedMemoryName 输出共享内存名称 (需分配至少 128 字节)
 * @return 是否成功
 */
CRUST_API int crust_getProcessWorldInfo(void* handle, int processIndex, int worldIndex,
                                        int32_t* outWorldId,
                                        char* outWorldName,
                                        char* outSharedMemoryName) {
    if (!handle) return 0;
    auto* registry = static_cast<ipc::ProcessRegistry*>(handle);
    auto processes = registry->getActiveProcesses();
    
    if (processIndex < 0 || processIndex >= static_cast<int>(processes.size())) {
        return 0;
    }
    
    const auto& entry = processes[processIndex];
    if (worldIndex < 0 || worldIndex >= entry.worldCount) {
        return 0;
    }
    
    // 找到第 worldIndex 个活跃世界
    int activeIndex = 0;
    for (int i = 0; i < static_cast<int>(ipc::MAX_WORLDS_PER_PROCESS); ++i) {
        if (entry.worlds[i].isActive) {
            if (activeIndex == worldIndex) {
                const auto& world = entry.worlds[i];
                if (outWorldId) *outWorldId = world.worldId;
                if (outWorldName) {
                    std::strncpy(outWorldName, world.worldName, ipc::WORLD_NAME_MAX_LEN);
                }
                if (outSharedMemoryName) {
                    std::strncpy(outSharedMemoryName, world.sharedMemoryName, 
                                 ipc::SHM_NAME_MAX_LEN);
                }
                return 1;
            }
            ++activeIndex;
        }
    }
    
    return 0;
}

/**
 * 清理死进程
 * @param handle 注册表句柄 (需可写权限)
 * @param timeoutMs 心跳超时毫秒
 * @return 清理的进程数
 */
CRUST_API int crust_cleanupDeadProcesses(void* handle, int timeoutMs) {
    if (!handle) return 0;
    auto* registry = static_cast<ipc::ProcessRegistry*>(handle);
    return static_cast<int>(registry->cleanupDeadProcesses(static_cast<uint32_t>(timeoutMs)));
}

