/**
 * RegionTable.cpp - Per-World Region 页表实现
 */

#include "world/RegionTable.h"
#include <cstring>

namespace crust {
namespace world {

// ============================================================================
// RTRegionPage 实现
// ============================================================================

void RTRegionPage::clear() {
    for (int i = 0; i < RT_REGION_CHUNK_SIZE; ++i) {
        chunkMask[i] = 0;
        for (int j = 0; j < RT_REGION_CHUNK_SIZE; ++j) {
            handles[i][j] = RT_INVALID_CHUNK_HANDLE;
        }
    }
    chunkCount.store(0, std::memory_order_release);
}

void RTRegionPage::init(int32_t regionX, int32_t regionZ, uint32_t idx) {
    rx = regionX;
    rz = regionZ;
    pageIndex = idx;
    freeNext = 0xFFFFFFFF;
    nextPage.store(0, std::memory_order_release);
    flags.store(FLAG_IN_USE, std::memory_order_release);
    clear();
}

bool RTRegionPage::setHandle(int localX, int localZ, uint32_t handle) {
    if (localX < 0 || localX >= RT_REGION_CHUNK_SIZE) return false;
    if (localZ < 0 || localZ >= RT_REGION_CHUNK_SIZE) return false;
    
    uint32_t bit = 1u << localX;
    bool wasSet = (chunkMask[localZ] & bit) != 0;
    
    handles[localZ][localX] = handle;
    
    if (handle != RT_INVALID_CHUNK_HANDLE) {
        if (!wasSet) {
            chunkMask[localZ] |= bit;
            chunkCount.fetch_add(1, std::memory_order_relaxed);
        }
    } else {
        if (wasSet) {
            chunkMask[localZ] &= ~bit;
            chunkCount.fetch_sub(1, std::memory_order_relaxed);
        }
    }
    return true;
}

uint32_t RTRegionPage::getHandle(int localX, int localZ) const {
    if (localX < 0 || localX >= RT_REGION_CHUNK_SIZE) return RT_INVALID_CHUNK_HANDLE;
    if (localZ < 0 || localZ >= RT_REGION_CHUNK_SIZE) return RT_INVALID_CHUNK_HANDLE;
    return handles[localZ][localX];
}

bool RTRegionPage::hasChunk(int localX, int localZ) const {
    if (localX < 0 || localX >= RT_REGION_CHUNK_SIZE) return false;
    if (localZ < 0 || localZ >= RT_REGION_CHUNK_SIZE) return false;
    return (chunkMask[localZ] & (1u << localX)) != 0;
}

// ============================================================================
// RegionTable 实现
// ============================================================================

size_t RegionTable::getRequiredSize() {
    // Header + Pages
    size_t headerSize = (sizeof(RegionTableHeader) + 63) & ~static_cast<size_t>(63);
    return headerSize + sizeof(RTRegionPage) * RT_MAX_REGION_PAGES;
}

void RegionTable::chunkToRegion(int cx, int cz, int& rx, int& rz, int& localX, int& localZ) {
    rx = cx >> RT_REGION_CHUNK_BITS;
    rz = cz >> RT_REGION_CHUNK_BITS;
    localX = cx & RT_REGION_CHUNK_MASK;
    localZ = cz & RT_REGION_CHUNK_MASK;
}

size_t RegionTable::regionHash(int rx, int rz) {
    // 空间哈希
    constexpr uint32_t HASH_A = 73856093;
    constexpr uint32_t HASH_C = 19349663;
    uint32_t hash = (static_cast<uint32_t>(rx) * HASH_A) ^ 
                    (static_cast<uint32_t>(rz) * HASH_C);
    return hash & RT_HASH_BUCKET_MASK;
}

bool RegionTable::initialize(void* baseAddress) {
    if (!baseAddress) return false;
    
    header_ = static_cast<RegionTableHeader*>(baseAddress);
    
    // 初始化头部
    std::memset(header_, 0, sizeof(RegionTableHeader));
    header_->magic = RT_MAGIC;
    header_->version = RTABLE_VERSION;
    header_->pageCount.store(0, std::memory_order_relaxed);
    header_->freeStackTop.store(0xFFFFFFFF, std::memory_order_relaxed);
    
    // 初始化哈希桶
    for (size_t i = 0; i < RT_HASH_BUCKET_COUNT; ++i) {
        header_->hashBuckets[i].store(0, std::memory_order_relaxed);
    }
    
    // 页数组紧跟头部
    size_t headerSize = (sizeof(RegionTableHeader) + 63) & ~static_cast<size_t>(63);
    pages_ = reinterpret_cast<RTRegionPage*>(
        static_cast<uint8_t*>(baseAddress) + headerSize);
    
    readOnly_ = false;
    return true;
}

bool RegionTable::attach(void* baseAddress, bool readOnly) {
    if (!baseAddress) return false;
    
    RegionTableHeader* hdr = static_cast<RegionTableHeader*>(baseAddress);
    if (hdr->magic != RT_MAGIC || hdr->version != RTABLE_VERSION) {
        return false;
    }
    
    header_ = hdr;
    size_t headerSize = (sizeof(RegionTableHeader) + 63) & ~static_cast<size_t>(63);
    pages_ = reinterpret_cast<RTRegionPage*>(
        static_cast<uint8_t*>(baseAddress) + headerSize);
    readOnly_ = readOnly;
    return true;
}

void RegionTable::detach() {
    header_ = nullptr;
    pages_ = nullptr;
    readOnly_ = false;
}

// ============================================================================
// Chunk 操作
// ============================================================================

bool RegionTable::registerChunk(int cx, int cz, uint32_t handle) {
    if (!header_ || readOnly_) return false;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    RTRegionPage* region = findRegion(rx, rz);
    if (!region) {
        region = allocateRegion(rx, rz);
        if (!region) return false;
    }
    
    return region->setHandle(localX, localZ, handle);
}

bool RegionTable::unregisterChunk(int cx, int cz) {
    if (!header_ || readOnly_) return false;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    RTRegionPage* region = findRegion(rx, rz);
    if (!region) return false;
    
    return region->setHandle(localX, localZ, RT_INVALID_CHUNK_HANDLE);
}

uint32_t RegionTable::getChunkHandle(int cx, int cz) const {
    if (!header_) return RT_INVALID_CHUNK_HANDLE;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    const RTRegionPage* region = findRegion(rx, rz);
    if (!region) return RT_INVALID_CHUNK_HANDLE;
    
    return region->getHandle(localX, localZ);
}

bool RegionTable::isChunkLoaded(int cx, int cz) const {
    return getChunkHandle(cx, cz) != RT_INVALID_CHUNK_HANDLE;
}

const RTRegionPage* RegionTable::getRegionPage(int rx, int rz) const {
    return findRegion(rx, rz);
}

uint32_t RegionTable::getRegionCount() const {
    if (!header_) return 0;
    return header_->pageCount.load(std::memory_order_acquire);
}

// ============================================================================
// 内部方法
// ============================================================================

const RTRegionPage* RegionTable::findRegion(int rx, int rz) const {
    if (!header_ || !pages_) return nullptr;
    
    size_t bucket = regionHash(rx, rz);
    uint32_t pageIndex = header_->hashBuckets[bucket].load(std::memory_order_acquire);
    
    while (pageIndex != 0 && pageIndex != 0xFFFFFFFF) {
        if (pageIndex > RT_MAX_REGION_PAGES) break;
        
        const RTRegionPage& page = pages_[pageIndex - 1];
        if (page.rx == rx && page.rz == rz && 
            page.flags.load(std::memory_order_acquire) == RTRegionPage::FLAG_IN_USE) {
            return &page;
        }
        pageIndex = page.nextPage.load(std::memory_order_acquire);
    }
    
    return nullptr;
}

RTRegionPage* RegionTable::findRegion(int rx, int rz) {
    return const_cast<RTRegionPage*>(
        static_cast<const RegionTable*>(this)->findRegion(rx, rz));
}

RTRegionPage* RegionTable::allocateRegion(int rx, int rz) {
    if (!header_ || !pages_ || readOnly_) return nullptr;
    
    // 尝试从空闲栈分配
    uint32_t freeIdx = header_->freeStackTop.load(std::memory_order_acquire);
    RTRegionPage* page = nullptr;
    
    if (freeIdx != 0xFFFFFFFF && freeIdx < RT_MAX_REGION_PAGES) {
        // 从空闲栈取出
        page = &pages_[freeIdx];
        uint32_t nextFree = page->freeNext;
        if (header_->freeStackTop.compare_exchange_strong(freeIdx, nextFree)) {
            page->init(rx, rz, freeIdx);
        } else {
            // CAS 失败，重试
            return allocateRegion(rx, rz);
        }
    } else {
        // 从尾部分配新页
        uint32_t newIndex = header_->pageCount.fetch_add(1, std::memory_order_acq_rel);
        if (newIndex >= RT_MAX_REGION_PAGES) {
            header_->pageCount.fetch_sub(1, std::memory_order_relaxed);
            return nullptr;  // 已满
        }
        page = &pages_[newIndex];
        page->init(rx, rz, newIndex);
    }
    
    // 插入哈希桶
    size_t bucket = regionHash(rx, rz);
    uint32_t pageIdx = page->pageIndex + 1;  // 1-based
    uint32_t oldHead = header_->hashBuckets[bucket].load(std::memory_order_acquire);
    
    do {
        page->nextPage.store(oldHead, std::memory_order_relaxed);
    } while (!header_->hashBuckets[bucket].compare_exchange_weak(
        oldHead, pageIdx, std::memory_order_release, std::memory_order_acquire));
    
    return page;
}

} // namespace world
} // namespace crust
