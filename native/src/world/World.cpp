/**
 * World 实现
 */

#include "world/World.h"
#include "sync/DirtyTracker.h"

namespace crust {

// ============================================================================
// World
// ============================================================================

World::World(int worldId, bool isClient)
    : worldId_(worldId)
    , isClient_(isClient)
    , sections_(std::make_unique<SectionIndex>())
{
    // 服务端创建脏区块追踪器
    if (!isClient) {
        dirtyTracker_ = std::make_unique<DirtyTracker>();
    }
}

World::~World() = default;

// ============================================================================
// 方块操作
// ============================================================================

uint16_t World::getBlock(int x, int y, int z) const {
    return sections_->getBlock(x, y, z);
}

void World::setBlock(int x, int y, int z, uint16_t blockId) {
    sections_->setBlock(x, y, z, blockId);
    
    // 标记脏区块
    if (dirtyTracker_) {
        int sx, sy, sz;
        SectionIndex::worldToSection(x, y, z, sx, sy, sz);
        dirtyTracker_->markDirty(sx, sy, sz);
    }
}

void World::packBlockPos(int x, int y, int z, int64_t& packed) {
    // 简单打包: 21位X + 22位Y + 21位Z
    uint64_t ux = static_cast<uint64_t>(x + (1 << 20));
    uint64_t uy = static_cast<uint64_t>(y + (1 << 21));
    uint64_t uz = static_cast<uint64_t>(z + (1 << 20));
    packed = static_cast<int64_t>((ux << 43) | (uy << 21) | uz);
}

void World::unpackBlockPos(int64_t packed, int& x, int& y, int& z) {
    uint64_t u = static_cast<uint64_t>(packed);
    z = static_cast<int>((u & ((1ULL << 21) - 1)) - (1 << 20));
    u >>= 21;
    y = static_cast<int>((u & ((1ULL << 22) - 1)) - (1 << 21));
    u >>= 22;
    x = static_cast<int>((u & ((1ULL << 21) - 1)) - (1 << 20));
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
    return sections_->get(sx, sy, sz);
}

const Section* World::getSection(int sx, int sy, int sz) const {
    return sections_->get(sx, sy, sz);
}

Section* World::getOrCreateSection(int sx, int sy, int sz) {
    return sections_->getOrCreate(sx, sy, sz);
}

uint16_t* World::getSectionDataPtr(int sx, int sy, int sz) {
    // 自动创建 Section（如果不存在）
    // Java 端请求数据指针意味着要开始操作这个 Section
    Section* section = sections_->getOrCreate(sx, sy, sz);
    if (section) {
        return section->getBlockDataPtr();
    }
    return nullptr;
}

void World::loadSection(int sx, int sy, int sz) {
    // 确保 Section 存在
    sections_->getOrCreate(sx, sy, sz);
}

void World::unloadSection(int sx, int sy, int sz) {
    sections_->remove(sx, sy, sz);
}

void World::fillSection(int sx, int sy, int sz, uint16_t blockId) {
    Section* section = sections_->getOrCreate(sx, sy, sz);
    if (section) {
        section->fill(blockId);
        if (dirtyTracker_) {
            dirtyTracker_->markDirty(sx, sy, sz);
        }
    }
}

bool World::hasSection(int sx, int sy, int sz) const {
    return sections_->contains(sx, sy, sz);
}

// ============================================================================
// 高度图
// ============================================================================

int World::getHeight(int x, int z, int type) const {
    // TODO: 实现分级高度图缓存
    // 目前使用简单遍历
    
    // 从最高处向下搜索
    for (int y = 320; y >= -64; --y) {
        if (getBlock(x, y, z) != AIR_BLOCK_ID) {
            return y + 1;
        }
    }
    return -64;
}

// ============================================================================
// 同步
// ============================================================================

int World::getDirtySections(int64_t* outPositions, int maxCount) {
    if (!dirtyTracker_) return 0;
    return dirtyTracker_->consumeDirtySections(outPositions, maxCount);
}

void World::markSectionClean(int sx, int sy, int sz) {
    if (dirtyTracker_) {
        dirtyTracker_->markClean(sx, sy, sz);
    }
}

void World::markSectionDirty(int sx, int sy, int sz) {
    if (dirtyTracker_) {
        dirtyTracker_->markDirty(sx, sy, sz);
    }
}

// ============================================================================
// 统计
// ============================================================================

size_t World::getSectionCount() const {
    return sections_->size();
}

size_t World::getEstimatedMemoryUsage() const {
    // 每个 Section 约 10KB
    return sections_->size() * 10 * 1024;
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
