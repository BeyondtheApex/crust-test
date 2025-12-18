/**
 * World 实现
 */

#include "world/World.h"
#include "sync/DirtyTracker.h"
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
    // 服务端创建脏区块追踪器
    if (!isClient) {
        dirtyTracker_ = std::make_unique<DirtyTracker>();
    }
}

World::~World() {
    // 清理所有 Section
    for (auto& pair : sections_) {
        Section* section = pair.second;
        SectionState state = section->getState();
        // 统计状态销毁
        GlobalStats::getInstance().onSectionDestroyed(state);
        // 如果是 INFLATED 状态，Section 析构会释放 SectionData
        // 但我们这里不额外统计，因为 Section 析构不应该知道 GlobalStats
        // 所以不调用 onSectionDataReleased，让计数在 Section::~Section 中处理
        delete section;
        GlobalStats::getInstance().onSectionReleased();
    }
    sections_.clear();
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
        section->setBlock(lx, ly, lz, blockId);
    }
    
    // 标记脏区块
    if (dirtyTracker_) {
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
    int64_t key = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    auto it = sections_.find(key);
    return it != sections_.end() ? it->second : nullptr;
}

const Section* World::getSection(int sx, int sy, int sz) const {
    int64_t key = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    auto it = sections_.find(key);
    return it != sections_.end() ? it->second : nullptr;
}

Section* World::getOrCreateSection(int sx, int sy, int sz) {
    int64_t key = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        return it->second;
    }
    
    // 创建新 Section (EMPTY 状态)
    Section* section = new Section();
    sections_[key] = section;
    GlobalStats::getInstance().onSectionAllocated();
    GlobalStats::getInstance().onSectionCreated(SectionState::EMPTY);
    return section;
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
    int64_t key = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        delete it->second;
        GlobalStats::getInstance().onSectionReleased();
        sections_.erase(it);
    }
}

void World::fillSection(int sx, int sy, int sz, uint16_t blockId) {
    Section* section = getOrCreateSection(sx, sy, sz);
    if (section) {
        section->fill(blockId);
        if (dirtyTracker_) {
            dirtyTracker_->markDirty(sx, sy, sz);
        }
    }
}

bool World::hasSection(int sx, int sy, int sz) const {
    int64_t key = packSectionPos(sx, sy, sz);
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    return sections_.find(key) != sections_.end();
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
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    return sections_.size();
}

size_t World::getEstimatedMemoryUsage() const {
    std::lock_guard<std::mutex> lock(sectionsMutex_);
    size_t total = 0;
    for (const auto& pair : sections_) {
        const Section* section = pair.second;
        // LOD_ONLY=12B, UNIFORM=20B, INFLATED=8KB+12B
        if (section->getState() == SectionState::INFLATED) {
            total += 8192 + 12;
        } else if (section->getState() == SectionState::UNIFORM) {
            total += 20;
        } else {
            total += 12; // EMPTY, LOD_ONLY
        }
    }
    return total;
}

// ============================================================================
// 辅助方法
// ============================================================================

int64_t World::packSectionPos(int sx, int sy, int sz) {
    // 21位X + 22位Y + 21位Z
    uint64_t ux = static_cast<uint64_t>(sx + (1 << 20));
    uint64_t uy = static_cast<uint64_t>(sy + (1 << 21));
    uint64_t uz = static_cast<uint64_t>(sz + (1 << 20));
    return static_cast<int64_t>((ux << 43) | (uy << 21) | uz);
}

void World::worldToSection(int x, int y, int z, int& sx, int& sy, int& sz) {
    sx = x >> 4;
    sy = y >> 4;
    sz = z >> 4;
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
