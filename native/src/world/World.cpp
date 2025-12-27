/**
 * World 实现
 */

#include "world/World.h"
#include "world/ChunkColumn.h"
#include "memory/ChunkColumnPool.h"
#include "sync/TypedDirtyTracker.h"
#include "lighting/LightEngine.h"
#include "memory/Allocator.h"
#include "memory/GlobalStats.h"

namespace crust {

// ============================================================================
// World
// ============================================================================

World::World(int worldId, bool isClient)
    : worldId_(worldId)
    , isClient_(isClient)
{
    // 服务端创建类型化脏区块追踪器
    if (!isClient) {
        dirtyTracker_ = std::make_unique<TypedDirtyTracker>();
    }
    
    // 创建光照引擎 (客户端和服务端都需要)
    lightEngine_ = std::make_unique<LightEngine>();
}

World::~World() {
    // 清理所有 ChunkColumn（遍历所有分片）
    auto& pool = ChunkColumnPool::getInstance();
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
}

// ============================================================================
// 方块操作
// ============================================================================

uint16_t World::getBlock(int x, int y, int z) const {
    int sx, sy, sz, lx, ly, lz;
    worldToSection(x, y, z, sx, sy, sz);
    lx = x & 15;
    ly = y & 15;
    lz = z & 15;
    
    const Section* section = getSection(sx, sy, sz);
    return section ? section->getBlock(lx, ly, lz) : 0;
}

void World::setBlock(int x, int y, int z, uint16_t blockId) {
    int sx, sy, sz, lx, ly, lz;
    worldToSection(x, y, z, sx, sy, sz);
    lx = x & 15;
    ly = y & 15;
    lz = z & 15;
    
    Section* section = getOrCreateSection(sx, sy, sz);
    if (section) {
        // 获取旧方块 ID (用于高度图和光照更新)
        uint16_t oldBlockId = section->getBlock(lx, ly, lz);
        
        // 设置新方块
        section->setBlock(lx, ly, lz, blockId);
        
        // 更新 ChunkColumn 的非空状态
        ChunkColumn* column = getColumn(sx, sz);
        if (column) {
            // 检查 Section 是否非空（nonEmptyCount > 0）
            const LODHeader& lod = section->getLOD();
            bool isNonEmpty = (lod.nonEmptyCount > 0);
            column->updateNonEmptyStatus(sy, isNonEmpty);
            
            // 更新高度图 (根据方块ID和高度图类型判断)
            if (oldBlockId != blockId) {
                // 方块变化 → 触发3种高度图的增量更新
                column->updateHeight(lx, lz, y, blockId);
            }
        }
        
        // 更新光照 (加入光照更新队列)
        if (lightEngine_) {
            lightEngine_->checkBlock(this, x, y, z, oldBlockId, blockId);
        }
    }
    
    // 标记持久化脏标记
    if (dirtyTracker_) {
        dirtyTracker_->markDirty(DirtyType::PERSISTENCE, sx, sy, sz);
    }
}

void World::packBlockPos(int x, int y, int z, int64_t& packed) {
    // 原版格式: X (26-bit), Y (12-bit), Z (26-bit)
    // Layout: X << 38 | Z << 12 | Y << 0
    // 支持范围: X/Z = ±33,554,432 (覆盖 ±30,000,000), Y = ±2048
    int64_t i = 0;
    i |= (static_cast<int64_t>(x) & 0x3FFFFFF) << 38;  // X: 26 bits, offset 38
    i |= (static_cast<int64_t>(y) & 0xFFF) << 0;       // Y: 12 bits, offset 0
    i |= (static_cast<int64_t>(z) & 0x3FFFFFF) << 12;  // Z: 26 bits, offset 12
    packed = i;
}

void World::unpackBlockPos(int64_t packed, int& x, int& y, int& z) {
    // 原版解包: 使用算术右移恢复符号位
    x = static_cast<int>(packed << (64 - 38 - 26) >> (64 - 26));  // X: bits [63:38]
    y = static_cast<int>(packed << (64 - 12) >> (64 - 12));       // Y: bits [11:0]
    z = static_cast<int>(packed << (64 - 12 - 26) >> (64 - 26));  // Z: bits [37:12]
}

void World::getBlocksBulk(const int64_t* positions, int count, uint16_t* outBlocks) const {
    for (int i = 0; i < count; ++i) {
        int x, y, z;
        unpackBlockPos(positions[i], x, y, z);
        outBlocks[i] = getBlock(x, y, z);
    }
}

void World::setBlocksBulk(const int64_t* positions, const uint16_t* blockIds, int count) {
    for (int i = 0; i < count; ++i) {
        int x, y, z;
        unpackBlockPos(positions[i], x, y, z);
        setBlock(x, y, z, blockIds[i]);
    }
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
    
    // 使用 Handle-First API 创建新 Section (EMPTY 状态)
    auto [newSection, handle] = Section::createWithHandle();
    column->setSectionByHandle(sy, newSection, handle);
    GlobalStats::getInstance().onSectionAllocated();
    GlobalStats::getInstance().onSectionCreated(SectionState::EMPTY);
    
    return newSection;
}

SectionData* World::getSectionDataPtr(int sx, int sy, int sz) {
    Section* section = getOrCreateSection(sx, sy, sz);
    if (!section) return nullptr;
    
    // Java FFM访问需要INFLATED状态,自动inflate
    if (section->getState() != SectionState::INFLATED) {
        section->inflate();
    }
    
    // 返回完整的 SectionData 指针
    return section->getSectionData();
}

void World::loadSection(int sx, int sy, int sz) {
    // 确保 Section 存在
    getOrCreateSection(sx, sy, sz);
}

void World::unloadSection(int sx, int sy, int sz) {
    ChunkColumn* column = getColumn(sx, sz);
    if (!column) return;
    
    Section* section = column->getSection(sy);
    if (section && section->isInflated()) {
        // 只释放 SectionData，保留 Section 句柄
        // Section 句柄的生命周期跟随 ChunkColumn
        section->deflate();
    }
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
        auto& pool = ChunkColumnPool::getInstance();
        ChunkColumn* column = pool.handleToTyped(handle);
        if (column) {
            // ChunkColumn 析构时会自动删除其所有 Section
            column->~ChunkColumn();
        }
        pool.deallocateHandle(handle);
    }
}

void World::fillSection(int sx, int sy, int sz, uint16_t blockId) {
    Section* section = getOrCreateSection(sx, sy, sz);
    if (section) {
        section->fill(blockId);
        if (dirtyTracker_) {
            dirtyTracker_->markDirty(DirtyType::PERSISTENCE, sx, sy, sz);
        }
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
// 类型化脏标记追踪
// ============================================================================

int World::getDirtySections(int64_t* outPositions, int maxCount) {
    // 默认获取 PERSISTENCE 类型
    return getDirtySections(DirtyType::PERSISTENCE, outPositions, maxCount);
}

int World::getDirtySections(DirtyType type, int64_t* outPositions, int maxCount) {
    if (!dirtyTracker_) return 0;
    return dirtyTracker_->consumeDirtySections(type, outPositions, maxCount);
}

void World::markSectionClean(int sx, int sy, int sz) {
    // 默认清除 PERSISTENCE 类型
    markSectionClean(DirtyType::PERSISTENCE, sx, sy, sz);
}

void World::markSectionClean(DirtyType type, int sx, int sy, int sz) {
    if (dirtyTracker_) {
        dirtyTracker_->markClean(type, sx, sy, sz);
    }
}

void World::markSectionDirty(int sx, int sy, int sz) {
    // 默认标记 PERSISTENCE 类型
    markSectionDirty(DirtyType::PERSISTENCE, sx, sy, sz);
}

void World::markSectionDirty(DirtyType type, int sx, int sy, int sz) {
    if (dirtyTracker_) {
        dirtyTracker_->markDirty(type, sx, sy, sz);
    }
}

void World::markSectionLightAffected(int sx, int sy, int sz) {
    if (dirtyTracker_) {
        dirtyTracker_->markDirty(DirtyType::LIGHT_AFFECTED, sx, sy, sz);
    }
}

int World::getLightAffectedSections(int64_t* outPositions, int maxCount) {
    if (!dirtyTracker_) return 0;
    return dirtyTracker_->consumeDirtySections(DirtyType::LIGHT_AFFECTED, outPositions, maxCount);
}

// ============================================================================
// 统计
// ============================================================================

size_t World::getSectionCount() const {
    size_t count = 0;
    const auto& pool = ChunkColumnPool::getInstance();
    // 遍历所有分片，使用读锁
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        std::shared_lock<std::shared_mutex> lock(shards_[i].mutex);
        for (const auto& [key, handle] : shards_[i].columns) {
            ChunkColumn* column = pool.handleToTyped(handle);
            if (column) {
                count += column->getSectionCount();
            }
        }
    }
    return count;
}

size_t World::getEstimatedMemoryUsage() const {
    size_t total = 0;
    const auto& pool = ChunkColumnPool::getInstance();
    
    // 遍历所有分片
    for (size_t i = 0; i < SHARD_COUNT; ++i) {
        std::shared_lock<std::shared_mutex> lock(shards_[i].mutex);
        
        // 计算所有 Column 和 Section 的内存
        for (const auto& [key, handle] : shards_[i].columns) {
            ChunkColumn* column = pool.handleToTyped(handle);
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

int64_t World::packColumnPos(int cx, int cz) {
    // 原版格式: X (32-bit low) | Z (32-bit high)
    // Layout: (cx & 0xFFFFFFFF) | (cz << 32)
    return (static_cast<int64_t>(cx) & 0xFFFFFFFF) | 
           ((static_cast<int64_t>(cz) & 0xFFFFFFFF) << 32);
}

ChunkColumn* World::getOrCreateColumn(int cx, int cz) {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    auto& pool = ChunkColumnPool::getInstance();
    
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
    
    // 使用 ::new 绕过 ChunkColumn::operator new 重载
    ::new (static_cast<void*>(column)) ChunkColumn(cx, cz);
    
    shards_[shardIdx].columns[key] = handle;
    
    return column;
}

ChunkColumn* World::getColumn(int cx, int cz) {
    int64_t key = packColumnPos(cx, cz);
    size_t shardIdx = getShardIndex(cx, cz);
    auto& pool = ChunkColumnPool::getInstance();
    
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
    const auto& pool = ChunkColumnPool::getInstance();
    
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
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 检查是否已存在
    auto it = worlds_.find(worldId);
    if (it != worlds_.end()) {
        return it->second.get();
    }
    
    // 创建新世界
    auto world = std::make_unique<World>(worldId, isClient);
    World* ptr = world.get();
    worlds_[worldId] = std::move(world);
    
    return ptr;
}

World* WorldManager::getWorld(int worldId) {
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = worlds_.find(worldId);
    if (it != worlds_.end()) {
        return it->second.get();
    }
    return nullptr;
}

void WorldManager::destroyWorld(int worldId) {
    std::lock_guard<std::mutex> lock(mutex_);
    worlds_.erase(worldId);
}

void WorldManager::destroyAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    worlds_.clear();
}

size_t WorldManager::getWorldCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return worlds_.size();
}

} // namespace crust
