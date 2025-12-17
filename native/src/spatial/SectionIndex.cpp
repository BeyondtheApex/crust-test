/**
 * SectionIndex 实现
 */

#include "spatial/SectionIndex.h"

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

SectionIndex::SectionIndex()
    : pool_(&MemoryManager::getInstance().getSectionPool())
    , ownsPool_(false)
{
}

SectionIndex::SectionIndex(SectionPool* pool)
    : pool_(pool)
    , ownsPool_(false)
{
    if (!pool_) {
        pool_ = new SectionPool();
        ownsPool_ = true;
    }
}

SectionIndex::~SectionIndex() {
    clear();
    if (ownsPool_ && pool_) {
        delete pool_;
    }
}

// ============================================================================
// 基本操作
// ============================================================================

Section* SectionIndex::get(int sx, int sy, int sz) const {
    int64_t key = packSectionPos(sx, sy, sz);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        return it->second;
    }
    return nullptr;
}

Section* SectionIndex::getOrCreate(int sx, int sy, int sz) {
    int64_t key = packSectionPos(sx, sy, sz);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        return it->second;
    }
    
    // 创建新 Section
    Section* section = pool_->allocate();
    sections_[key] = section;
    return section;
}

void SectionIndex::set(int sx, int sy, int sz, Section* section) {
    if (!section) {
        remove(sx, sy, sz);
        return;
    }
    
    int64_t key = packSectionPos(sx, sy, sz);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 移除旧的
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        Section* old = it->second;
        if (old != section) {
            pool_->release(old);
        }
    }
    
    // 设置新的
    section->addRef();
    sections_[key] = section;
}

Section* SectionIndex::remove(int sx, int sy, int sz) {
    int64_t key = packSectionPos(sx, sy, sz);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    auto it = sections_.find(key);
    if (it != sections_.end()) {
        Section* section = it->second;
        sections_.erase(it);
        return section;  // 调用者负责释放
    }
    return nullptr;
}

bool SectionIndex::contains(int sx, int sy, int sz) const {
    int64_t key = packSectionPos(sx, sy, sz);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    return sections_.find(key) != sections_.end();
}

// ============================================================================
// 方块操作
// ============================================================================

uint16_t SectionIndex::getBlock(int x, int y, int z) const {
    int sx, sy, sz;
    worldToSection(x, y, z, sx, sy, sz);
    
    Section* section = get(sx, sy, sz);
    if (!section) {
        return AIR_BLOCK_ID;
    }
    
    int lx, ly, lz;
    worldToLocal(x, y, z, lx, ly, lz);
    
    return section->getBlock(lx, ly, lz);
}

void SectionIndex::setBlock(int x, int y, int z, uint16_t blockId) {
    int sx, sy, sz;
    worldToSection(x, y, z, sx, sy, sz);
    
    Section* section = getOrCreate(sx, sy, sz);
    
    // COW: 确保可写
    if (section->isShared()) {
        section = pool_->getWritable(section);
        set(sx, sy, sz, section);
    }
    
    int lx, ly, lz;
    worldToLocal(x, y, z, lx, ly, lz);
    
    section->setBlock(lx, ly, lz, blockId);
}

// ============================================================================
// 遍历
// ============================================================================

void SectionIndex::forEach(const std::function<void(int64_t, Section*)>& callback) const {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (const auto& pair : sections_) {
        callback(pair.first, pair.second);
    }
}

void SectionIndex::forEachInRange(int minSx, int minSy, int minSz,
                                   int maxSx, int maxSy, int maxSz,
                                   const std::function<void(int, int, int, Section*)>& callback) const {
    for (int sy = minSy; sy <= maxSy; ++sy) {
        for (int sz = minSz; sz <= maxSz; ++sz) {
            for (int sx = minSx; sx <= maxSx; ++sx) {
                Section* section = get(sx, sy, sz);
                if (section) {
                    callback(sx, sy, sz, section);
                }
            }
        }
    }
}

std::vector<int64_t> SectionIndex::getAllPositions() const {
    std::lock_guard<std::mutex> lock(mutex_);
    
    std::vector<int64_t> positions;
    positions.reserve(sections_.size());
    
    for (const auto& pair : sections_) {
        positions.push_back(pair.first);
    }
    
    return positions;
}

// ============================================================================
// 统计
// ============================================================================

size_t SectionIndex::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sections_.size();
}

bool SectionIndex::empty() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sections_.empty();
}

void SectionIndex::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (auto& pair : sections_) {
        pool_->release(pair.second);
    }
    sections_.clear();
}

// ============================================================================
// 静态工具方法
// ============================================================================

void SectionIndex::worldToSection(int x, int y, int z, int& sx, int& sy, int& sz) {
    // C++ 的算术右移对负数是正确的：
    // -16 >> 4 = -1, -17 >> 4 = -2, -1 >> 4 = -1
    // 这符合 floor(x / 16) 的语义
    sx = x >> 4;
    sy = y >> 4;
    sz = z >> 4;
}

void SectionIndex::worldToLocal(int x, int y, int z, int& lx, int& ly, int& lz) {
    // 对于负数: -1 & 15 = 15, -16 & 15 = 0
    lx = x & 15;
    ly = y & 15;
    lz = z & 15;
}

} // namespace crust
