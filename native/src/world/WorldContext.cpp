/**
 * WorldContext.cpp - Per-World 资源上下文实现
 */

#include "world/WorldContext.h"
#include "memory/SectionPool.h"
#include "memory/SectionDataPool.h"
#include "memory/ChunkColumnPool.h"
#include "memory/SharedMemoryArena.h"
#include "memory/UnifiedComplexDataStore.h"
#include "memory/ContainerStorage.h"
#include "memory/SectionTickData.h"
#include "memory/GlobalPools.h"
#include "sync/DirtyTracker.h"
#include "world/RegionTable.h"
#include "entity/EntityRegistry.h"
#include "entity/BlockEntityRegistry.h"
#include "Logger.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

static const char* const LOG_CAT = "WorldContext";

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

WorldContext::WorldContext(int worldId, const std::string& worldName, 
                           const WorldMemoryConfig& config)
    : worldId_(worldId)
    , worldName_(worldName)
    , config_(config)
    , initialized_(false)
{
    LOG_INFO(LOG_CAT, "Creating WorldContext for world %d (%s)", 
             worldId, worldName.c_str());
}

WorldContext::~WorldContext() {
    shutdown();
}

// ============================================================================
// 初始化
// ============================================================================

bool WorldContext::initialize() {
    if (initialized_) {
        LOG_WARN(LOG_CAT, "WorldContext %d already initialized", worldId_);
        return true;
    }
    
    LOG_INFO(LOG_CAT, "Initializing WorldContext %d (%s)...", 
             worldId_, worldName_.c_str());
    
    // 1. 创建共享内存 Arena
    if (config_.enableSharedMemory) {
        sharedMemoryName_ = makeSharedMemoryName();  // 缓存名称
        sharedMemory_ = std::make_unique<memory::SharedMemoryArena>();
        if (!sharedMemory_->create(sharedMemoryName_.c_str(), config_.arenaSegmentSize)) {
            LOG_ERROR(LOG_CAT, "Failed to create SharedMemoryArena for world %d", worldId_);
            return false;
        }
        LOG_INFO(LOG_CAT, "SharedMemoryArena created: %s", sharedMemoryName_.c_str());
    }
    
    // 2. 创建 Section 对象池
    sectionPool_ = std::make_unique<SectionPool>(
        sharedMemory_.get(),
        config_.sectionArenaSize
    );
    LOG_INFO(LOG_CAT, "SectionPool created for world %d", worldId_);
    
    // 3. 创建 SectionData 数据池
    sectionDataPool_ = std::make_unique<SectionDataPool>(
        sharedMemory_.get(),
        config_.sectionDataArenaSize
    );
    LOG_INFO(LOG_CAT, "SectionDataPool created for world %d", worldId_);
    
    // 4. 创建 ChunkColumn 对象池
    columnPool_ = std::make_unique<ChunkColumnPool>(
        sharedMemory_.get(),
        config_.columnArenaSize
    );
    LOG_INFO(LOG_CAT, "ChunkColumnPool created for world %d", worldId_);
    
    // 5. 创建脏状态追踪器
    dirtyTracker_ = std::make_unique<DirtyTracker>();
    if (sharedMemory_) {
        void* dirtyMemory = sharedMemory_->allocate(DirtyTracker::getRequiredSize(), 64);
        if (dirtyMemory) {
            dirtyTracker_->initialize(dirtyMemory);
        }
    }
    LOG_INFO(LOG_CAT, "DirtyTracker created for world %d", worldId_);
    
    // 6. 创建 Region 页表
    regionTable_ = std::make_unique<world::RegionTable>();
    if (sharedMemory_) {
        void* tableMemory = sharedMemory_->allocate(
            world::RegionTable::getRequiredSize(), 64);
        if (tableMemory) {
            regionTable_->initialize(tableMemory);
            
            // 更新 MasterHeader 中的 RegionTable 偏移量，供 GUI 访问
            auto* masterHeader = sharedMemory_->getMasterHeader();
            if (masterHeader) {
                // 计算偏移量
                uintptr_t baseAddr = reinterpret_cast<uintptr_t>(sharedMemory_->getBaseAddress());
                uintptr_t tableAddr = reinterpret_cast<uintptr_t>(tableMemory);
                masterHeader->regionTableOffset = static_cast<uint64_t>(tableAddr - baseAddr);
                masterHeader->regionTableSize = static_cast<uint64_t>(world::RegionTable::getRequiredSize());
            }
        }
    }
    LOG_INFO(LOG_CAT, "RegionTable created for world %d", worldId_);
    
    // 7. 创建统一复杂数据存储 (Per-World)
    complexDataStore_ = std::make_unique<UnifiedComplexDataStore>();
    LOG_INFO(LOG_CAT, "UnifiedComplexDataStore created for world %d", worldId_);
    
    // 8. 创建容器页池 (Per-World)
    containerPagePool_ = std::make_unique<ContainerPagePool>();
    LOG_INFO(LOG_CAT, "ContainerPagePool created for world %d", worldId_);
    
    // 9. 创建 Blob 存储 (Per-World)
    blobStore_ = std::make_unique<BlobStore>();
    LOG_INFO(LOG_CAT, "BlobStore created for world %d", worldId_);
    
    // 10. 创建 Tick 数据池 (Per-World)
    tickDataPool_ = std::make_unique<SectionTickDataPool>();
    LOG_INFO(LOG_CAT, "SectionTickDataPool created for world %d", worldId_);
    
    // 11. 创建实体注册表 (Per-World)
    entityRegistry_ = std::make_unique<EntityRegistry>();
    LOG_INFO(LOG_CAT, "EntityRegistry created for world %d", worldId_);
    
    // 12. 创建方块实体注册表 (Per-World)
    blockEntityRegistry_ = std::make_unique<BlockEntityRegistry>();
    LOG_INFO(LOG_CAT, "BlockEntityRegistry created for world %d", worldId_);
    
    // 13. 向进程注册表注册世界
    {
        std::string shmName = makeSharedMemoryName();
        GlobalPools::getInstance().registerWorld(worldId_, worldName_.c_str(), shmName.c_str());
        LOG_INFO(LOG_CAT, "World %d registered to ProcessRegistry (shm: %s)", 
                 worldId_, shmName.c_str());
    }
    
    initialized_ = true;
    LOG_INFO(LOG_CAT, "WorldContext %d initialized successfully", worldId_);
    return true;
}

void WorldContext::shutdown() {
    if (!initialized_) return;
    
    LOG_INFO(LOG_CAT, "Shutting down WorldContext %d...", worldId_);
    
    // 从进程注册表注销世界
    GlobalPools::getInstance().unregisterWorld(worldId_);
    LOG_INFO(LOG_CAT, "World %d unregistered from ProcessRegistry", worldId_);
    
    // 按照依赖顺序逆序销毁
    blockEntityRegistry_.reset();
    entityRegistry_.reset();
    tickDataPool_.reset();
    blobStore_.reset();
    containerPagePool_.reset();
    complexDataStore_.reset();
    regionTable_.reset();
    dirtyTracker_.reset();
    columnPool_.reset();
    sectionDataPool_.reset();
    sectionPool_.reset();
    sharedMemory_.reset();
    
    initialized_ = false;
    LOG_INFO(LOG_CAT, "WorldContext %d shutdown complete", worldId_);
}

// ============================================================================
// 资源访问
// ============================================================================

SectionPool& WorldContext::getSectionPool() {
    return *sectionPool_;
}

const SectionPool& WorldContext::getSectionPool() const {
    return *sectionPool_;
}

SectionDataPool& WorldContext::getSectionDataPool() {
    return *sectionDataPool_;
}

const SectionDataPool& WorldContext::getSectionDataPool() const {
    return *sectionDataPool_;
}

ChunkColumnPool& WorldContext::getChunkColumnPool() {
    return *columnPool_;
}

const ChunkColumnPool& WorldContext::getChunkColumnPool() const {
    return *columnPool_;
}

memory::SharedMemoryArena& WorldContext::getSharedMemory() {
    return *sharedMemory_;
}

const memory::SharedMemoryArena& WorldContext::getSharedMemory() const {
    return *sharedMemory_;
}

DirtyTracker& WorldContext::getDirtyTracker() {
    return *dirtyTracker_;
}

const DirtyTracker& WorldContext::getDirtyTracker() const {
    return *dirtyTracker_;
}

world::RegionTable& WorldContext::getRegionTable() {
    return *regionTable_;
}

const world::RegionTable& WorldContext::getRegionTable() const {
    return *regionTable_;
}

UnifiedComplexDataStore& WorldContext::getComplexDataStore() {
    return *complexDataStore_;
}

const UnifiedComplexDataStore& WorldContext::getComplexDataStore() const {
    return *complexDataStore_;
}

ContainerPagePool& WorldContext::getContainerPagePool() {
    return *containerPagePool_;
}

const ContainerPagePool& WorldContext::getContainerPagePool() const {
    return *containerPagePool_;
}

BlobStore& WorldContext::getBlobStore() {
    return *blobStore_;
}

const BlobStore& WorldContext::getBlobStore() const {
    return *blobStore_;
}

SectionTickDataPool& WorldContext::getTickDataPool() {
    return *tickDataPool_;
}

const SectionTickDataPool& WorldContext::getTickDataPool() const {
    return *tickDataPool_;
}

EntityRegistry& WorldContext::getEntityRegistry() {
    return *entityRegistry_;
}

const EntityRegistry& WorldContext::getEntityRegistry() const {
    return *entityRegistry_;
}

BlockEntityRegistry& WorldContext::getBlockEntityRegistry() {
    return *blockEntityRegistry_;
}

const BlockEntityRegistry& WorldContext::getBlockEntityRegistry() const {
    return *blockEntityRegistry_;
}

// ============================================================================
// 统计
// ============================================================================

size_t WorldContext::getMemoryUsage() const {
    size_t total = 0;
    if (sharedMemory_) {
        total += sharedMemory_->getAllocatedSize();
    }
    return total;
}

size_t WorldContext::getSectionCount() const {
    if (sectionPool_) {
        return sectionPool_->getAllocatedCount();
    }
    return 0;
}

size_t WorldContext::getColumnCount() const {
    if (columnPool_) {
        return columnPool_->getAllocatedCount();
    }
    return 0;
}

// ============================================================================
// 内部辅助
// ============================================================================

std::string WorldContext::makeSharedMemoryName() const {
    // 格式: Local\crust_world_{id}_{pid}_memory
    // 添加 PID 来区分不同的游戏进程实例
#ifdef _WIN32
    DWORD pid = GetCurrentProcessId();
#else
    pid_t pid = getpid();
#endif
    return "Local\\crust_world_" + std::to_string(worldId_) + "_" + std::to_string(pid) + "_memory";
}

} // namespace crust
