/**
 * World 实现
 */

#include "world/World.h"
#include "world/WorldContext.h"
#include "world/ChunkColumn.h"
#include "world/RegionTable.h"
#include "io/CrustRegionManagerV4.h"
#include "memory/ChunkColumnPool.h"
#include "memory/SectionPool.h"
#include "memory/SharedMemoryArena.h"
#include "memory/GlobalPools.h"  // 替代 SharedRegistry
#include "sync/DirtyTracker.h"
#include "lighting/LightEngine.h"
#include "memory/Allocator.h"
#include "Logger.h"

static const char* const LOG_CAT = "World";

namespace crust {

// ============================================================================
// World
// ============================================================================

World::World(int worldId, bool isClient, const std::string& worldName)
    : worldId_(worldId)
    , isClient_(isClient)
    , worldName_(worldName.empty() ? "world_" + std::to_string(worldId) : worldName)
    , regionManager_(nullptr)
{
    // 创建 Per-World 资源上下文
    context_ = std::make_unique<WorldContext>(worldId_, worldName_);
    if (!context_->initialize()) {
        LOG_ERROR(LOG_CAT, "Failed to initialize WorldContext for world %d", worldId_);
    }
    
    // 创建光照引擎 (客户端和服务端都需要)
    lightEngine_ = std::make_unique<LightEngine>();
    
    LOG_INFO(LOG_CAT, "World %d (%s) created", worldId_, worldName_.c_str());
}

World::~World() {
    // 清理所有 ChunkColumn（使用 Per-World 的池）
    auto& pool = context_->getChunkColumnPool();
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        // 不需要加锁，因为析构时不应该有其他线程访问
        for (auto& [key, handle] : shards_[i].columns) {
            if (handle != INVALID_COLUMN_HANDLE) {
                ChunkColumn* column = pool.handleToTyped(handle);
                if (column) {
                    // ChunkColumn 析构时会自动删除其所有 Section
                    column->~ChunkColumn();
                }
                pool.deallocateHandle(handle);
            }
        }
        shards_[i].columns.clear();
    }
    
    // WorldContext 会在析构时自动清理
    LOG_INFO(LOG_CAT, "World %d destroyed", worldId_);
}

// ============================================================================
// RegionManager 关联
// ============================================================================

void World::bindRegionManager(io::RegionManagerV4* manager) {
    regionManager_ = manager;
    LOG_INFO(LOG_CAT, "World %d bound to RegionManager %p", worldId_, (void*)manager);
}

// ============================================================================
// Section 操作
// ============================================================================

Section* World::getSection(int sx, int sy, int sz) {
    ChunkColumn* column = getColumn(sx, sz);
    return column ? column->getSection(sy) : nullptr;
}

const Section* World::getSection(int sx, int sy, int sz) const {
    const ChunkColumn* column = getColumn(sx, sz);
    return column ? column->getSection(sy) : nullptr;
}

Section* World::getOrCreateSection(int sx, int sy, int sz) {
    ChunkColumn* column = getOrCreateColumn(sx, sz);
    if (!column) return nullptr;
    
    Section* section = column->getSection(sy);
    if (section) {
        return section;
    }
    
    // 使用 Handle-First API 创建新 Section (使用 per-world 池)
    auto [newSection, handle] = Section::createWithHandle(context_->getSectionPool());
    column->setSectionByHandle(sy, newSection, handle);
    
    return newSection;
}

void World::unloadChunk(int cx, int cz) {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    
    uint32_t handle = INVALID_COLUMN_HANDLE;
    
    {
        std::unique_lock<std::shared_mutex> lock(shards_[shardIdx].mutex);
        auto it = shards_[shardIdx].columns.find(key);
        if (it != shards_[shardIdx].columns.end()) {
            handle = it->second;
            shards_[shardIdx].columns.erase(it);
        }
    }
    
    if (handle != INVALID_COLUMN_HANDLE) {
        // 从 per-world RegionTable 注销
        if (context_->getRegionTable().unregisterChunk(cx, cz)) {
            // Region 变空，可在后续 prune 中回收
        }
        
        auto& pool = context_->getChunkColumnPool();
        ChunkColumn* column = pool.handleToTyped(handle);
        if (column) {
            if (column->isGpuInFlight()) {
                // GPU 仍在使用此 column — 延遲釋放
                // 只從 map 移除（已完成），不析構也不歸還內存
                // ReadbackThread 完成後會負責釋放
                column->markDeferredRelease();
                return;
            }
            // 無 GPU 引用，立即釋放
            column->~ChunkColumn();
        }
        pool.deallocateHandle(handle);
    }
}

bool World::hasSection(int sx, int sy, int sz) const {
    const ChunkColumn* column = getColumn(sx, sz);
    return column ? column->hasSection(sy) : false;
}

// ============================================================================
// 高度图
// ============================================================================

int World::getHeight(int x, int z, int type) const {
    int cx = x >> 4;
    int cz = z >> 4;
    const ChunkColumn* column = getColumn(cx, cz);
    
    if (!column) {
        return ChunkColumn::MIN_WORLD_Y;
    }
    
    int localX = x & 15;
    int localZ = z & 15;
    
    // 支持所有高度图类型
    HeightmapType hmType = static_cast<HeightmapType>(type);
    if (type >= static_cast<int>(HeightmapType::COUNT)) {
        hmType = HeightmapType::WORLD_SURFACE;
    }
    
    return column->getHeight(localX, localZ, hmType);
}

int16_t* World::getHeightmapPtr(int chunkX, int chunkZ, int type) {
    ChunkColumn* column = getColumn(chunkX, chunkZ);
    if (!column) {
        return nullptr;
    }
    
    HeightmapType hmType = static_cast<HeightmapType>(type);
    if (type >= static_cast<int>(HeightmapType::COUNT)) {
        return nullptr;
    }
    
    return column->getHeightmapArray(hmType);
}

int16_t* World::getHeightmapDataPtr(int chunkX, int chunkZ) {
    ChunkColumn* column = getColumn(chunkX, chunkZ);
    if (!column) {
        return nullptr;
    }
    return column->getHeightmapDataPtr();
}

void World::updateHeight(int x, int y, int z, uint16_t blockId) {
    int cx = x >> 4;
    int cz = z >> 4;
    int sectionY = y >> 4;  // 计算 Section Y
    
    ChunkColumn* column = getColumn(cx, cz);
    
    if (column) {
        int localX = x & 15;
        int localZ = z & 15;
        
        // 【修复】如果放置非空气方块，确保 Section 被标记为非空
        // 这修复了 Java 直接写入内存时 nonEmptyMask_ 不同步的问题
        if (blockId != 0) {
            column->updateNonEmptyStatus(sectionY, true);
        }
        // 注意：我们不能在这里将 Section 标记为空，因为我们不知道整个 Section 是否真的变空了
        // 这需要 Java 端在 recalcBlockCounts 后调用专门的同步函数
        
        column->updateHeight(localX, localZ, y, blockId);
    }
}

void World::recalculateHeightmap(int chunkX, int chunkZ) {
    ChunkColumn* column = getColumn(chunkX, chunkZ);
    if (column) {
        column->recalculateHeightmap();
    }
}

void World::setHeightmapData(int chunkX, int chunkZ, int type, const int16_t* data) {
    ChunkColumn* column = getOrCreateColumn(chunkX, chunkZ);
    if (!column || !data) {
        return;
    }
    
    HeightmapType hmType = static_cast<HeightmapType>(type);
    if (type >= static_cast<int>(HeightmapType::COUNT)) {
        return;
    }
    
    int16_t* heightmap = column->getHeightmapArray(hmType);
    std::memcpy(heightmap, data, 256 * sizeof(int16_t));
}

bool World::getHeightmapData(int chunkX, int chunkZ, int type, int16_t* outData) const {
    const ChunkColumn* column = getColumn(chunkX, chunkZ);
    if (!column || !outData) {
        return false;
    }
    
    HeightmapType hmType = static_cast<HeightmapType>(type);
    if (type >= static_cast<int>(HeightmapType::COUNT)) {
        return false;
    }
    
    const int16_t* heightmap = column->getHeightmapArray(hmType);
    std::memcpy(outData, heightmap, 256 * sizeof(int16_t));
    return true;
}

// ============================================================================
// 统计
// ============================================================================

size_t World::getSectionCount() const {
    size_t count = 0;
    const auto& pool = context_->getChunkColumnPool();
    // 遍历所有分片，使用读锁
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        std::shared_lock<std::shared_mutex> lock(shards_[i].mutex);
        for (const auto& [key, handle] : shards_[i].columns) {
            const ChunkColumn* column = pool.handleToTyped(handle);
            if (column) {
                count += column->getSectionCount();
            }
        }
    }
    return count;
}

size_t World::getEstimatedMemoryUsage() const {
    size_t total = 0;
    const auto& pool = context_->getChunkColumnPool();
    
    // 遍历所有分片
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        std::shared_lock<std::shared_mutex> lock(shards_[i].mutex);
        
        // 计算所有 Column 和 Section 的内存
        for (const auto& [key, handle] : shards_[i].columns) {
            const ChunkColumn* column = pool.handleToTyped(handle);
            if (!column) continue;
            
            total += sizeof(ChunkColumn);
            
            // 遍历 Column 中的所有 Section
            for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
                const Section* section = column->getSection(sy);
                if (!section) continue;
                
                total += sizeof(Section);
                
                // INFLATED 状态有额外的 SectionData
                if (section->getState() == SectionState::INFLATED) {
                    total += sizeof(SectionData);
                }
            }
        }
    }
    
    return total;
}

// ============================================================================
// 辅助方法
// ============================================================================

int64_t World::packSectionPos(int sx, int sy, int sz) {
    // 原版格式: X (22-bit), Y (20-bit), Z (22-bit)
    // Layout: X << 42 | Z << 20 | Y << 0
    int64_t i = 0;
    i |= (static_cast<int64_t>(sx) & 0x3FFFFF) << 42;  // X: 22 bits, offset 42
    i |= (static_cast<int64_t>(sy) & 0xFFFFF) << 0;   // Y: 20 bits, offset 0
    i |= (static_cast<int64_t>(sz) & 0x3FFFFF) << 20; // Z: 22 bits, offset 20
    return i;
}

void World::worldToSection(int x, int y, int z, int& sx, int& sy, int& sz) {
    sx = x >> 4;
    sy = y >> 4;
    sz = z >> 4;
}

void World::packBlockPos(int x, int y, int z, int64_t& packed) {
    // 打包格式: [X: 22 bits signed] [Y: 20 bits signed] [Z: 22 bits signed]
    // Layout: X << 42 | Z << 20 | (Y & 0xFFFFF)
    packed = 0;
    packed |= (static_cast<int64_t>(x) & 0x3FFFFF) << 42;  // X: 22 bits, offset 42
    packed |= (static_cast<int64_t>(z) & 0x3FFFFF) << 20;  // Z: 22 bits, offset 20
    packed |= (static_cast<int64_t>(y) & 0xFFFFF);         // Y: 20 bits, offset 0
}

void World::unpackBlockPos(int64_t packed, int& x, int& y, int& z) {
    // 解包并符号扩展
    x = static_cast<int>(packed >> 42);           // 直接使用算术右移保留符号
    z = static_cast<int>((packed >> 20) << 42 >> 42);  // 符号扩展 22-bit
    y = static_cast<int>((packed << 44) >> 44);        // 符号扩展 20-bit
}

int64_t World::packColumnPos(int cx, int cz) {
    // 原版格式: X (32-bit low) | Z (32-bit high)
    // Layout: (cx & 0xFFFFFFFF) | (cz << 32)
    return (static_cast<int64_t>(cx) & 0xFFFFFFFF) | 
           ((static_cast<int64_t>(cz) & 0xFFFFFFFF) << 32);
}

ChunkColumn* World::getOrCreateColumn(int cx, int cz) {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    auto& pool = context_->getChunkColumnPool();
    
    // 先使用读锁检查
    {
        std::shared_lock<std::shared_mutex> lock(shards_[shardIdx].mutex);
        auto it = shards_[shardIdx].columns.find(key);
        if (it != shards_[shardIdx].columns.end()) {
            return pool.handleToTyped(it->second);
        }
    }
    
    // 不存在，使用写锁创建
    std::unique_lock<std::shared_mutex> lock(shards_[shardIdx].mutex);
    
    // Double-check (防止竞争条件)
    auto it = shards_[shardIdx].columns.find(key);
    if (it != shards_[shardIdx].columns.end()) {
        return pool.handleToTyped(it->second);
    }
    
    // 创建新 ChunkColumn (使用池分配)
    auto [column, handle] = pool.allocateWithHandle();
    if (!column || handle == ChunkColumnPoolImpl::INVALID_HANDLE) {
        return nullptr;
    }
    
    // 使用 ::new 绕过 ChunkColumn::operator new 重载，传入 this 指针
    ::new (static_cast<void*>(column)) ChunkColumn(this, cx, cz);
    column->setPoolHandle(handle);
    
    shards_[shardIdx].columns[key] = handle;
    
    // 注册到 per-world RegionTable
    context_->getRegionTable().registerChunk(cx, cz, handle);
    
    return column;
}

ChunkColumn* World::getColumn(int cx, int cz) {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    auto& pool = context_->getChunkColumnPool();
    
    std::shared_lock<std::shared_mutex> lock(shards_[shardIdx].mutex);
    auto it = shards_[shardIdx].columns.find(key);
    if (it != shards_[shardIdx].columns.end()) {
        return pool.handleToTyped(it->second);
    }
    return nullptr;
}

const ChunkColumn* World::getColumn(int cx, int cz) const {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    const auto& pool = context_->getChunkColumnPool();
    
    std::shared_lock<std::shared_mutex> lock(shards_[shardIdx].mutex);
    auto it = shards_[shardIdx].columns.find(key);
    if (it != shards_[shardIdx].columns.end()) {
        return pool.handleToTyped(it->second);
    }
    return nullptr;
}

// ============================================================================
// WorldManager
// ============================================================================

WorldManager& WorldManager::getInstance() {
    static WorldManager instance;
    return instance;
}

WorldManager::~WorldManager() {
    destroyAll();
}

World* WorldManager::createWorld(int worldId, bool isClient) {
    std::unique_lock<std::shared_mutex> lock(mutex_);  // 写锁
    
    // 检查是否已存在
    auto it = worlds_.find(worldId);
    if (it != worlds_.end()) {
        LOG_WARN("WorldManager", "createWorld - worldId=%d already exists", worldId);
        return it->second.get();
    }
    
    // 创建新世界
    auto world = std::make_unique<World>(worldId, isClient);
    World* ptr = world.get();
    worlds_[worldId] = std::move(world);
    
    LOG_INFO("WorldManager", "createWorld - created worldId=%d, isClient=%d, total worlds: %zu", 
             worldId, (int)isClient, worlds_.size());
    
    // 注册到 ProcessRegistry 供外部工具发现
    // 使用 per-world 共享内存名称（包含 PID）
    const std::string& sharedMemoryName = ptr->getContext().getSharedMemoryName();
    std::string worldName = "World_" + std::to_string(worldId);
    if (GlobalPools::getInstance().registerWorld(worldId, worldName.c_str(), sharedMemoryName.c_str())) {
        LOG_INFO("WorldManager", "Registered world %d to ProcessRegistry, shm=%s", worldId, sharedMemoryName.c_str());
    }
    
    return ptr;
}

World* WorldManager::getWorld(int worldId) {
    std::shared_lock<std::shared_mutex> lock(mutex_);  // 读锁
    
    auto it = worlds_.find(worldId);
    if (it != worlds_.end()) {
        return it->second.get();
    }
    return nullptr;
}

void WorldManager::destroyWorld(int worldId) {
    std::unique_lock<std::shared_mutex> lock(mutex_);  // 写锁
    
    auto it = worlds_.find(worldId);
    if (it != worlds_.end()) {
        LOG_INFO("WorldManager", "destroyWorld - destroying worldId=%d", worldId);
        
        // 从 ProcessRegistry 取消注册
        GlobalPools::getInstance().unregisterWorld(worldId);
        LOG_INFO("WorldManager", "Unregistered world %d from ProcessRegistry", worldId);
        
        // 释放该世界关联的所有 Java 句柄 (通过 context)
        if (it->second) {
            it->second->getContext().getSectionPool().releaseJavaHandlesForWorld(worldId);
        }
        worlds_.erase(it);
        LOG_INFO("WorldManager", "destroyWorld - worldId=%d destroyed, remaining worlds: %zu", 
                 worldId, worlds_.size());
    } else {
        LOG_WARN("WorldManager", "destroyWorld - worldId=%d not found", worldId);
    }
}

void WorldManager::destroyAll() {
    std::unique_lock<std::shared_mutex> lock(mutex_);  // 写锁
    size_t count = worlds_.size();
    
    // 释放所有世界的 Java 句柄 (通过各自的 context)
    for (auto& [worldId, world] : worlds_) {
        if (world) {
            world->getContext().getSectionPool().releaseJavaHandlesForWorld(worldId);
        }
    }
    
    worlds_.clear();
    LOG_INFO("WorldManager", "destroyAll - destroyed %zu worlds", count);
}

size_t WorldManager::getWorldCount() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);  // 读锁
    return worlds_.size();
}

} // namespace crust
