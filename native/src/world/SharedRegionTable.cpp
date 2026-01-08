/**
 * SharedRegionTable.cpp - 共享内存 Region 页表实现 (V2)
 */

#include "world/SharedRegionTable.h"
#include <cstring>

namespace crust {
namespace world {

// ============================================================================
// 静态方法
// ============================================================================

// Header 大小对齐到 64 字节边界，确保 RegionPage 数组正确对齐
static constexpr size_t ALIGNED_HEADER_SIZE = 
    (sizeof(SharedRegionTableHeader) + 63) & ~static_cast<size_t>(63);

size_t SharedRegionTable::getRequiredSize(size_t maxPages) {
    return ALIGNED_HEADER_SIZE + sizeof(RegionPage) * maxPages;
}

void SharedRegionTable::chunkToRegion(int cx, int cz, 
                                       int& rx, int& rz, 
                                       int& localX, int& localZ) {
    // Region 坐标：算术右移对于 2 的幂次分块天然正确
    // -1 >> 5 = -1 (正确，属于 Region -1)
    // -32 >> 5 = -1 (正确，属于 Region -1)
    // -33 >> 5 = -2 (正确，属于 Region -2)
    rx = cx >> REGION_CHUNK_BITS;
    rz = cz >> REGION_CHUNK_BITS;
    
    // 本地坐标：位与运算天然得到正数 0-31
    localX = cx & REGION_CHUNK_MASK;
    localZ = cz & REGION_CHUNK_MASK;
}

size_t SharedRegionTable::regionHash(int worldId, int rx, int rz) {
    // FNV-1a hash with worldId
    uint64_t hash = 14695981039346656037ULL;
    
    auto bytes = [&hash](int32_t val) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
        for (int i = 0; i < 4; ++i) {
            hash ^= p[i];
            hash *= 1099511628211ULL;
        }
    };
    
    bytes(worldId);
    bytes(rx);
    bytes(rz);
    
    return static_cast<size_t>(hash & REGION_HASH_BUCKET_MASK);
}

// ============================================================================
// 初始化
// ============================================================================

bool SharedRegionTable::initialize(void* baseAddress, size_t maxPages) {
    if (!baseAddress || maxPages == 0) return false;
    
    header_ = static_cast<SharedRegionTableHeader*>(baseAddress);
    // ★ 强制对齐：pages_ 起始地址必须是 64 字节对齐
    pages_ = reinterpret_cast<RegionPage*>(
        static_cast<uint8_t*>(baseAddress) + ALIGNED_HEADER_SIZE);
    readOnly_ = false;
    
    // 初始化头部
    std::memset(header_, 0, sizeof(SharedRegionTableHeader));
    header_->magic = REGION_TABLE_MAGIC;
    header_->version = REGION_TABLE_VERSION;
    header_->maxPages = static_cast<uint32_t>(maxPages);
    header_->allocatedPages.store(0, std::memory_order_release);
    header_->totalChunks.store(0, std::memory_order_release);
    header_->activeRegions.store(0, std::memory_order_release);
    header_->freeStackTop.store(INVALID_PAGE_INDEX, std::memory_order_release);
    header_->freeStackCount.store(0, std::memory_order_release);
    
    // 初始化所有哈希桶
    for (size_t i = 0; i < REGION_HASH_BUCKET_COUNT; ++i) {
        header_->buckets[i].store(0, std::memory_order_release);
    }
    
    // 初始化所有页为空闲
    for (size_t i = 0; i < maxPages; ++i) {
        pages_[i].flags.store(RegionPage::FLAG_FREE, std::memory_order_release);
        pages_[i].pageIndex = static_cast<uint32_t>(i + 1);  // 索引从 1 开始
    }
    
    return true;
}

bool SharedRegionTable::attach(void* baseAddress, bool readOnly) {
    if (!baseAddress) return false;
    
    SharedRegionTableHeader* hdr = static_cast<SharedRegionTableHeader*>(baseAddress);
    
    // 验证魔数和版本
    if (hdr->magic != REGION_TABLE_MAGIC) return false;
    if (hdr->version != REGION_TABLE_VERSION) return false;
    
    header_ = hdr;
    // ★ 强制对齐：使用与 initialize 相同的对齐计算
    pages_ = reinterpret_cast<RegionPage*>(
        static_cast<uint8_t*>(baseAddress) + ALIGNED_HEADER_SIZE);
    readOnly_ = readOnly;
    
    return true;
}

void SharedRegionTable::detach() {
    header_ = nullptr;
    pages_ = nullptr;
    readOnly_ = false;
}

// ============================================================================
// Chunk 操作
// ============================================================================

bool SharedRegionTable::registerChunk(int worldId, int cx, int cz, uint32_t handle) {
    if (!header_ || readOnly_) return false;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    RegionPage* page = findOrCreateRegion(worldId, rx, rz);
    if (!page) return false;
    
    bool wasEmpty = page->isEmpty();
    if (page->setHandle(localX, localZ, handle)) {
        if (wasEmpty && !page->isEmpty()) {
            // 从空变非空，增加总 Chunk 计数
        }
        header_->totalChunks.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool SharedRegionTable::unregisterChunk(int worldId, int cx, int cz) {
    if (!header_ || readOnly_) return false;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    RegionPage* page = findRegion(worldId, rx, rz);
    if (!page) return false;
    
    if (page->setHandle(localX, localZ, INVALID_CHUNK_HANDLE)) {
        header_->totalChunks.fetch_sub(1, std::memory_order_relaxed);
        
        // 检查 Region 是否变空
        if (page->isEmpty()) {
            // 立即回收空 Region，重用页
            size_t bucketIdx = regionHash(worldId, rx, rz);
            if (unlinkFromBucket(page, bucketIdx)) {
                freePage(page);
            }
            return true;  // 返回 true 表示 Region 已回收
        }
    }
    return false;
}

uint32_t SharedRegionTable::getChunkHandle(int worldId, int cx, int cz) const {
    if (!header_) return INVALID_CHUNK_HANDLE;
    
    int rx, rz, localX, localZ;
    chunkToRegion(cx, cz, rx, rz, localX, localZ);
    
    const RegionPage* page = findRegion(worldId, rx, rz);
    if (!page) return INVALID_CHUNK_HANDLE;
    
    return page->getHandle(localX, localZ);
}

bool SharedRegionTable::isChunkLoaded(int worldId, int cx, int cz) const {
    return getChunkHandle(worldId, cx, cz) != INVALID_CHUNK_HANDLE;
}

const RegionPage* SharedRegionTable::getRegionPage(int worldId, int rx, int rz) const {
    return findRegion(worldId, rx, rz);
}

// ============================================================================
// Region 查找
// ============================================================================

const RegionPage* SharedRegionTable::findRegion(int worldId, int rx, int rz) const {
    if (!header_) return nullptr;
    
    size_t bucketIdx = regionHash(worldId, rx, rz);
    uint32_t pageIdx = header_->buckets[bucketIdx].load(std::memory_order_acquire);
    
    while (pageIdx != 0 && pageIdx <= header_->maxPages) {
        const RegionPage* page = &pages_[pageIdx - 1];
        if (page->rx == rx && page->rz == rz && 
            page->worldId == worldId && page->isInUse()) {
            return page;
        }
        pageIdx = page->next.load(std::memory_order_acquire);
    }
    
    return nullptr;
}

RegionPage* SharedRegionTable::findRegion(int worldId, int rx, int rz) {
    return const_cast<RegionPage*>(
        static_cast<const SharedRegionTable*>(this)->findRegion(worldId, rx, rz));
}

RegionPage* SharedRegionTable::findOrCreateRegion(int worldId, int rx, int rz) {
    if (!header_ || readOnly_) return nullptr;
    
    size_t bucketIdx = regionHash(worldId, rx, rz);
    
    // 先尝试查找
    uint32_t pageIdx = header_->buckets[bucketIdx].load(std::memory_order_acquire);
    while (pageIdx != 0 && pageIdx <= header_->maxPages) {
        RegionPage* page = &pages_[pageIdx - 1];
        if (page->rx == rx && page->rz == rz && 
            page->worldId == worldId && page->isInUse()) {
            return page;
        }
        pageIdx = page->next.load(std::memory_order_acquire);
    }
    
    // 不存在，分配新页
    return allocatePage(worldId, rx, rz, bucketIdx);
}

// ============================================================================
// 页分配与回收
// ============================================================================

RegionPage* SharedRegionTable::allocatePage(int worldId, int rx, int rz, size_t bucketIdx) {
    if (!header_ || readOnly_) return nullptr;
    
    RegionPage* page = nullptr;
    uint32_t pageIdx = 0;
    
    // 首先尝试从 FreeStack 获取
    uint32_t freeTop = header_->freeStackTop.load(std::memory_order_acquire);
    while (freeTop != INVALID_PAGE_INDEX) {
        RegionPage* freePage = &pages_[freeTop - 1];
        uint32_t nextFree = freePage->freeNext;
        
        if (header_->freeStackTop.compare_exchange_weak(
                freeTop, nextFree,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            // 成功从 FreeStack 获取
            page = freePage;
            pageIdx = freeTop;
            header_->freeStackCount.fetch_sub(1, std::memory_order_relaxed);
            break;
        }
        // CAS 失败，重试
        freeTop = header_->freeStackTop.load(std::memory_order_acquire);
    }
    
    // FreeStack 为空，分配新页
    if (!page) {
        uint32_t newIdx = header_->allocatedPages.fetch_add(1, std::memory_order_acq_rel) + 1;
        if (newIdx > header_->maxPages) {
            header_->allocatedPages.fetch_sub(1, std::memory_order_relaxed);
            return nullptr;  // 页池已满
        }
        page = &pages_[newIdx - 1];
        pageIdx = newIdx;
    }
    
    // 初始化页
    page->init(rx, rz, worldId, pageIdx);
    header_->activeRegions.fetch_add(1, std::memory_order_relaxed);
    
    // 插入到哈希桶头部 (CAS)
    uint32_t oldHead = header_->buckets[bucketIdx].load(std::memory_order_acquire);
    do {
        page->next.store(oldHead, std::memory_order_release);
    } while (!header_->buckets[bucketIdx].compare_exchange_weak(
        oldHead, pageIdx,
        std::memory_order_acq_rel,
        std::memory_order_acquire));
    
    return page;
}

void SharedRegionTable::freePage(RegionPage* page) {
    if (!page || readOnly_) return;
    
    page->clear();
    page->flags.store(RegionPage::FLAG_FREE, std::memory_order_release);
    header_->activeRegions.fetch_sub(1, std::memory_order_relaxed);
    
    // 放入 FreeStack (CAS)
    uint32_t pageIdx = page->pageIndex;
    uint32_t oldTop = header_->freeStackTop.load(std::memory_order_acquire);
    do {
        page->freeNext = oldTop;
    } while (!header_->freeStackTop.compare_exchange_weak(
        oldTop, pageIdx,
        std::memory_order_acq_rel,
        std::memory_order_acquire));
    
    header_->freeStackCount.fetch_add(1, std::memory_order_relaxed);
}

bool SharedRegionTable::unlinkFromBucket(RegionPage* page, size_t bucketIdx) {
    if (!header_ || !page || readOnly_) return false;
    
    uint32_t targetIdx = page->pageIndex;
    
    // 检查是否为桶头
    uint32_t headIdx = header_->buckets[bucketIdx].load(std::memory_order_acquire);
    if (headIdx == targetIdx) {
        // 是桶头，直接更新桶指针
        uint32_t nextIdx = page->next.load(std::memory_order_acquire);
        if (header_->buckets[bucketIdx].compare_exchange_strong(
                headIdx, nextIdx,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            return true;
        }
        // 失败意味着有并发修改，需要重试
    }
    
    // 遍历链表找到前一个节点
    uint32_t prevIdx = headIdx;
    while (prevIdx != 0 && prevIdx <= header_->maxPages) {
        RegionPage* prevPage = &pages_[prevIdx - 1];
        uint32_t nextIdx = prevPage->next.load(std::memory_order_acquire);
        
        if (nextIdx == targetIdx) {
            // 找到前一个节点，更新其 next
            uint32_t targetNext = page->next.load(std::memory_order_acquire);
            if (prevPage->next.compare_exchange_strong(
                    nextIdx, targetNext,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                return true;
            }
            // CAS 失败需要重试整个操作
            return false;
        }
        prevIdx = nextIdx;
    }
    
    return false;  // 未找到
}

void SharedRegionTable::recycleEmptyRegion(RegionPage* page) {
    if (!page || !page->isEmpty()) return;
    
    size_t bucketIdx = regionHash(page->worldId, page->rx, page->rz);
    if (unlinkFromBucket(page, bucketIdx)) {
        freePage(page);
    }
}

uint32_t SharedRegionTable::pruneEmptyRegions() {
    if (!header_ || readOnly_) return 0;
    
    uint32_t recycled = 0;
    uint32_t allocated = header_->allocatedPages.load(std::memory_order_acquire);
    
    for (uint32_t i = 1; i <= allocated && i <= header_->maxPages; ++i) {
        RegionPage* page = &pages_[i - 1];
        if (page->isPendingFree() && page->isEmpty()) {
            size_t bucketIdx = regionHash(page->worldId, page->rx, page->rz);
            if (unlinkFromBucket(page, bucketIdx)) {
                freePage(page);
                recycled++;
            }
        }
    }
    
    return recycled;
}

// ============================================================================
// 统计
// ============================================================================

uint32_t SharedRegionTable::getTotalChunks() const {
    return header_ ? header_->totalChunks.load(std::memory_order_acquire) : 0;
}

uint32_t SharedRegionTable::getActiveRegionCount() const {
    return header_ ? header_->activeRegions.load(std::memory_order_acquire) : 0;
}

uint32_t SharedRegionTable::getMaxRegions() const {
    return header_ ? header_->maxPages : 0;
}

uint32_t SharedRegionTable::getAllocatedPages() const {
    return header_ ? header_->allocatedPages.load(std::memory_order_acquire) : 0;
}

uint32_t SharedRegionTable::getFreeStackCount() const {
    return header_ ? header_->freeStackCount.load(std::memory_order_acquire) : 0;
}

} // namespace world
} // namespace crust

