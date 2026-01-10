/**
 * ContainerStorage.cpp - 容器页池实现
 * 
 * Per-World 存储，由 WorldContext 管理生命周期
 */

#include "memory/ContainerStorage.h"
#include <algorithm>
#include <stdexcept>

namespace crust {

// ============================================================================
// ContainerPagePool 实现 (分片 + 分块, Per-World)
// ============================================================================

// 移除全局单例 - 现在由 WorldContext 创建和管理
// ContainerPagePool& ContainerPagePool::instance() { ... }

ContainerPagePool::ContainerPagePool() {
    // 分片池由 std::array 自动初始化
}

ContainerPagePool::~ContainerPagePool() {
    clear();
}

PageType ContainerPagePool::selectPageType(uint8_t slotCount) {
    if (slotCount <= 5)  return PageType::PAGE_5;
    if (slotCount <= 9)  return PageType::PAGE_9;
    if (slotCount <= 27) return PageType::PAGE_27;
    return PageType::PAGE_54;
}

uint32_t ContainerPagePool::allocPage(uint8_t slotCount, uint32_t ownerId) {
    return allocPageByType(selectPageType(slotCount), ownerId);
}

// 模板化的分配实现
template <size_t N>
static uint32_t allocPageInShardedPool(
    std::array<ContainerPagePool::ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools,
    uint32_t shard, PageType type, uint32_t ownerId
) {
    auto& pool = pools[shard];
    SpinLockGuard guard(pool.lock);
    
    uint32_t localIndex;
    if (!pool.free_list.empty()) {
        localIndex = pool.free_list.back();
        pool.free_list.pop_back();
    } else {
        // 计算块索引和块内索引
        uint32_t blockIdx = static_cast<uint32_t>(pool.total_allocated / PAGE_BLOCK_SIZE);
        uint32_t innerIdx = static_cast<uint32_t>(pool.total_allocated % PAGE_BLOCK_SIZE);
        
        // 需要新块?
        if (blockIdx >= pool.blocks.size()) {
            pool.blocks.push_back(std::make_unique<ContainerPagePool::PageBlock<N>>());
        }
        
        localIndex = static_cast<uint32_t>(pool.total_allocated);
        pool.total_allocated++;
    }
    
    // 获取页并初始化
    uint32_t blockIdx = localIndex / PAGE_BLOCK_SIZE;
    uint32_t innerIdx = localIndex % PAGE_BLOCK_SIZE;
    auto& page = pool.blocks[blockIdx]->pages[innerIdx];
    page.header.init(static_cast<uint8_t>(N), type, ownerId);
    page.clearSlots();
    
    return ContainerPagePool::makePageId(type, shard, localIndex);
}

uint32_t ContainerPagePool::allocPageByType(PageType type, uint32_t ownerId) {
    // 轮询选择分片
    uint32_t shard = (alloc_counter_.fetch_add(1, std::memory_order_relaxed)) & PAGE_POOL_SHARD_MASK;
    
    switch (type) {
        case PageType::PAGE_5:
            return allocPageInShardedPool(pool5_shards_, shard, type, ownerId);
        case PageType::PAGE_9:
            return allocPageInShardedPool(pool9_shards_, shard, type, ownerId);
        case PageType::PAGE_27:
            return allocPageInShardedPool(pool27_shards_, shard, type, ownerId);
        case PageType::PAGE_54:
            return allocPageInShardedPool(pool54_shards_, shard, type, ownerId);
        default:
            return CONTAINER_NULL_REF;
    }
}

// 模板化的释放实现
template <size_t N>
static void freePageInShardedPool(
    std::array<ContainerPagePool::ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools,
    uint32_t shard, uint32_t localIndex
) {
    auto& pool = pools[shard];
    SpinLockGuard guard(pool.lock);
    
    // 清空 ownerId 以辅助调试
    uint32_t blockIdx = localIndex / PAGE_BLOCK_SIZE;
    uint32_t innerIdx = localIndex % PAGE_BLOCK_SIZE;
    if (blockIdx < pool.blocks.size()) {
        pool.blocks[blockIdx]->pages[innerIdx].header.owner_id = 0;
    }
    
    pool.free_list.push_back(localIndex);
}

void ContainerPagePool::freePage(uint32_t pageId) {
    if (pageId == CONTAINER_NULL_REF) return;
    
    PageType type;
    uint32_t shard, index;
    decodePageId(pageId, type, shard, index);
    
    switch (type) {
        case PageType::PAGE_5:
            freePageInShardedPool(pool5_shards_, shard, index);
            break;
        case PageType::PAGE_9:
            freePageInShardedPool(pool9_shards_, shard, index);
            break;
        case PageType::PAGE_27:
            freePageInShardedPool(pool27_shards_, shard, index);
            break;
        case PageType::PAGE_54:
            freePageInShardedPool(pool54_shards_, shard, index);
            break;
    }
}

// 获取页指针 (无锁，分块保证指针稳定)
template <size_t N>
ContainerPage<N>* ContainerPagePool::getPagePtr(
    std::array<ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools,
    uint32_t shard, uint32_t localIndex
) {
    auto& pool = pools[shard];
    uint32_t blockIdx = localIndex / PAGE_BLOCK_SIZE;
    uint32_t innerIdx = localIndex % PAGE_BLOCK_SIZE;
    
    if (blockIdx < pool.blocks.size() && pool.blocks[blockIdx]) {
        return &pool.blocks[blockIdx]->pages[innerIdx];
    }
    return nullptr;
}

PageHeader* ContainerPagePool::getPageHeader(uint32_t pageId) {
    if (pageId == CONTAINER_NULL_REF) return nullptr;
    
    PageType type;
    uint32_t shard, index;
    decodePageId(pageId, type, shard, index);
    
    switch (type) {
        case PageType::PAGE_5: {
            auto* page = getPagePtr(pool5_shards_, shard, index);
            return page ? &page->header : nullptr;
        }
        case PageType::PAGE_9: {
            auto* page = getPagePtr(pool9_shards_, shard, index);
            return page ? &page->header : nullptr;
        }
        case PageType::PAGE_27: {
            auto* page = getPagePtr(pool27_shards_, shard, index);
            return page ? &page->header : nullptr;
        }
        case PageType::PAGE_54: {
            auto* page = getPagePtr(pool54_shards_, shard, index);
            return page ? &page->header : nullptr;
        }
        default:
            return nullptr;
    }
}

const PageHeader* ContainerPagePool::getPageHeader(uint32_t pageId) const {
    return const_cast<ContainerPagePool*>(this)->getPageHeader(pageId);
}

SlotData* ContainerPagePool::getSlot(uint32_t pageId, uint8_t slotIndex) {
    if (pageId == CONTAINER_NULL_REF) return nullptr;
    
    PageType type;
    uint32_t shard, index;
    decodePageId(pageId, type, shard, index);
    
    switch (type) {
        case PageType::PAGE_5: {
            auto* page = getPagePtr(pool5_shards_, shard, index);
            return (page && slotIndex < 5) ? &page->slots[slotIndex] : nullptr;
        }
        case PageType::PAGE_9: {
            auto* page = getPagePtr(pool9_shards_, shard, index);
            return (page && slotIndex < 9) ? &page->slots[slotIndex] : nullptr;
        }
        case PageType::PAGE_27: {
            auto* page = getPagePtr(pool27_shards_, shard, index);
            return (page && slotIndex < 27) ? &page->slots[slotIndex] : nullptr;
        }
        case PageType::PAGE_54: {
            auto* page = getPagePtr(pool54_shards_, shard, index);
            return (page && slotIndex < 54) ? &page->slots[slotIndex] : nullptr;
        }
        default:
            return nullptr;
    }
}

const SlotData* ContainerPagePool::getSlot(uint32_t pageId, uint8_t slotIndex) const {
    return const_cast<ContainerPagePool*>(this)->getSlot(pageId, slotIndex);
}

SlotData* ContainerPagePool::getSlots(uint32_t pageId, uint8_t* outCount) {
    if (pageId == CONTAINER_NULL_REF) {
        if (outCount) *outCount = 0;
        return nullptr;
    }
    
    PageType type;
    uint32_t shard, index;
    decodePageId(pageId, type, shard, index);
    
    switch (type) {
        case PageType::PAGE_5: {
            auto* page = getPagePtr(pool5_shards_, shard, index);
            if (page) {
                if (outCount) *outCount = 5;
                return page->slots;
            }
            break;
        }
        case PageType::PAGE_9: {
            auto* page = getPagePtr(pool9_shards_, shard, index);
            if (page) {
                if (outCount) *outCount = 9;
                return page->slots;
            }
            break;
        }
        case PageType::PAGE_27: {
            auto* page = getPagePtr(pool27_shards_, shard, index);
            if (page) {
                if (outCount) *outCount = 27;
                return page->slots;
            }
            break;
        }
        case PageType::PAGE_54: {
            auto* page = getPagePtr(pool54_shards_, shard, index);
            if (page) {
                if (outCount) *outCount = 54;
                return page->slots;
            }
            break;
        }
    }
    if (outCount) *outCount = 0;
    return nullptr;
}

void ContainerPagePool::linkPages(uint32_t firstPageId, uint32_t secondPageId) {
    PageHeader* first = getPageHeader(firstPageId);
    if (first) {
        first->next_page = secondPageId;
    }
}

void ContainerPagePool::unlinkPage(uint32_t pageId) {
    PageHeader* header = getPageHeader(pageId);
    if (header) {
        header->next_page = CONTAINER_NULL_REF;
    }
}

// 统计辅助模板
template <size_t N>
static size_t countUsedInShardedPool(
    const std::array<ContainerPagePool::ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools
) {
    size_t total = 0;
    for (const auto& pool : pools) {
        // 不需要锁，统计是近似的
        total += pool.total_allocated - pool.free_list.size();
    }
    return total;
}

size_t ContainerPagePool::getUsedCount(PageType type) const {
    switch (type) {
        case PageType::PAGE_5:
            return countUsedInShardedPool(pool5_shards_);
        case PageType::PAGE_9:
            return countUsedInShardedPool(pool9_shards_);
        case PageType::PAGE_27:
            return countUsedInShardedPool(pool27_shards_);
        case PageType::PAGE_54:
            return countUsedInShardedPool(pool54_shards_);
        default:
            return 0;
    }
}

size_t ContainerPagePool::getTotalPageCount() const {
    return getUsedCount(PageType::PAGE_5) + 
           getUsedCount(PageType::PAGE_9) +
           getUsedCount(PageType::PAGE_27) + 
           getUsedCount(PageType::PAGE_54);
}

template <size_t N>
static size_t memoryUsageInShardedPool(
    const std::array<ContainerPagePool::ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools
) {
    size_t total = 0;
    for (const auto& pool : pools) {
        total += pool.blocks.size() * PAGE_BLOCK_SIZE * sizeof(ContainerPage<N>);
    }
    return total;
}

size_t ContainerPagePool::getMemoryUsage() const {
    return memoryUsageInShardedPool(pool5_shards_) +
           memoryUsageInShardedPool(pool9_shards_) +
           memoryUsageInShardedPool(pool27_shards_) +
           memoryUsageInShardedPool(pool54_shards_);
}

template <size_t N>
static void clearShardedPool(
    std::array<ContainerPagePool::ShardedPagePool<N>, PAGE_POOL_SHARD_COUNT>& pools
) {
    for (auto& pool : pools) {
        SpinLockGuard guard(pool.lock);
        pool.blocks.clear();
        pool.free_list.clear();
        pool.total_allocated = 0;
    }
}

void ContainerPagePool::clear() {
    clearShardedPool(pool5_shards_);
    clearShardedPool(pool9_shards_);
    clearShardedPool(pool27_shards_);
    clearShardedPool(pool54_shards_);
}

// ============================================================================
// BlobStore 实现 (Content-Based Deduplication, Per-World)
// ============================================================================

// 移除全局单例 - 现在由 WorldContext 创建和管理
// BlobStore& BlobStore::instance() { ... }

BlobStore::BlobStore() {
    entries_.reserve(1024);
}

BlobStore::~BlobStore() {
    clear();
}

uint64_t BlobStore::computeHash(const void* data, uint32_t size) {
    // FNV-1a 64-bit hash
    uint64_t hash = 0xcbf29ce484222325ULL;
    const uint64_t prime = 0x00000100000001B3ULL;
    
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    for (uint32_t i = 0; i < size; ++i) {
        hash ^= bytes[i];
        hash *= prime;
    }
    
    return hash;
}

uint32_t BlobStore::intern(const void* data, uint32_t size) {
    if (data == nullptr || size == 0) {
        return CONTAINER_NULL_REF;
    }
    
    uint64_t hash = computeHash(data, size);
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 查找相同哈希的条目
    auto it = hash_to_ids_.find(hash);
    if (it != hash_to_ids_.end()) {
        // 检查是否有内容完全相同的条目 (处理哈希冲突)
        for (uint32_t id : it->second) {
            const auto& entry = entries_[id];
            if (entry.data.size() == size &&
                std::memcmp(entry.data.data(), data, size) == 0) {
                // 找到相同内容，增加引用计数
                entries_[id].ref_count.fetch_add(1, std::memory_order_relaxed);
                return id;
            }
        }
    }
    
    // 创建新条目
    uint32_t id = static_cast<uint32_t>(entries_.size());
    entries_.emplace_back(data, size, 1);
    hash_to_ids_[hash].push_back(id);
    
    return id;
}

const void* BlobStore::get(uint32_t id, uint32_t* outSize) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id < entries_.size() && !entries_[id].data.empty()) {
        if (outSize) *outSize = static_cast<uint32_t>(entries_[id].data.size());
        return entries_[id].data.data();
    }
    if (outSize) *outSize = 0;
    return nullptr;
}

void BlobStore::addRef(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id < entries_.size()) {
        entries_[id].ref_count.fetch_add(1, std::memory_order_relaxed);
    }
}

void BlobStore::release(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id < entries_.size()) {
        entries_[id].ref_count.fetch_sub(1, std::memory_order_relaxed);
        // 注意：不立即删除，留待 GC 或 compact 时处理
    }
}

size_t BlobStore::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    for (const auto& entry : entries_) {
        if (entry.ref_count.load(std::memory_order_relaxed) > 0) {
            count++;
        }
    }
    return count;
}

size_t BlobStore::totalRefs() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t total = 0;
    for (const auto& entry : entries_) {
        total += entry.ref_count.load(std::memory_order_relaxed);
    }
    return total;
}

void BlobStore::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    hash_to_ids_.clear();
}

// ============================================================================
// 辅助函数实现
// ============================================================================

bool hasCircularReference(uint32_t pageId, ContainerPagePool& pool, uint8_t maxDepth) {
    if (pageId == CONTAINER_NULL_REF) return false;
    
    std::vector<uint32_t> visited;
    visited.reserve(maxDepth);
    
    // 使用带深度的栈
    struct StackEntry {
        uint32_t pageId;
        uint8_t depth;
    };
    std::vector<StackEntry> stack;
    stack.push_back({pageId, 0});
    
    while (!stack.empty()) {
        StackEntry entry = stack.back();
        stack.pop_back();
        uint32_t current = entry.pageId;
        uint8_t depth = entry.depth;
        
        // 深度检查 - 超过最大深度视为有环（防止爆栈）
        if (depth > maxDepth) {
            return true;
        }
        
        // 检查是否已访问（环形引用）
        for (uint32_t v : visited) {
            if (v == current) return true;
        }
        visited.push_back(current);
        
        // 检查链接的页
        const PageHeader* header = pool.getPageHeader(current);
        if (header && header->next_page != CONTAINER_NULL_REF) {
            stack.push_back({header->next_page, depth});  // 链接页不增加深度
        }
        
        // 检查嵌套容器
        uint8_t slotCount;
        const SlotData* slots = pool.getSlots(current, &slotCount);
        if (slots) {
            for (uint8_t i = 0; i < slotCount; ++i) {
                if (slots[i].hasChildContainer() && 
                    slots[i].extra_ref != CONTAINER_NULL_REF) {
                    stack.push_back({slots[i].extra_ref, static_cast<uint8_t>(depth + 1)});
                }
            }
        }
    }
    
    return false;
}

// ============================================================================
// ContainerSerializer 实现 - 第一部分: 收集和大小计算
// ============================================================================

void ContainerSerializer::collectPagesAndBlobs(uint32_t pageId,
                                                std::vector<uint32_t>& pageIds,
                                                std::vector<uint32_t>& blobIds,
                                                ContainerPagePool& pool,
                                                uint8_t depth) {
    if (pageId == CONTAINER_NULL_REF || depth > MAX_CONTAINER_NESTING_DEPTH) return;
    
    // 检查是否已收集
    for (uint32_t id : pageIds) {
        if (id == pageId) return;
    }
    
    const PageHeader* header = pool.getPageHeader(pageId);
    if (!header) return;
    
    pageIds.push_back(pageId);
    
    // 收集槽位中的 Blob 和嵌套容器
    uint8_t slotCount;
    const SlotData* slots = pool.getSlots(pageId, &slotCount);
    if (slots) {
        for (uint8_t i = 0; i < slotCount; ++i) {
            const SlotData& slot = slots[i];
            if (slot.isEmpty()) continue;
            
            if (slot.hasData() && slot.extra_ref != CONTAINER_NULL_REF) {
                // 收集 Blob ID (去重)
                bool found = false;
                for (uint32_t id : blobIds) {
                    if (id == slot.extra_ref) { found = true; break; }
                }
                if (!found) blobIds.push_back(slot.extra_ref);
            }
            
            if (slot.hasChildContainer() && slot.extra_ref != CONTAINER_NULL_REF) {
                // 递归收集嵌套容器
                collectPagesAndBlobs(slot.extra_ref, pageIds, blobIds, pool, depth + 1);
            }
        }
    }
    
    // 收集链接的页
    if (header->next_page != CONTAINER_NULL_REF) {
        collectPagesAndBlobs(header->next_page, pageIds, blobIds, pool, depth);
    }
}

size_t ContainerSerializer::getSerializedSize(const std::vector<uint32_t>& rootPageIds,
                                               ContainerPagePool& pool, BlobStore& blobStore) {
    std::vector<uint32_t> allPages;
    std::vector<uint32_t> allBlobs;
    
    for (uint32_t pageId : rootPageIds) {
        collectPagesAndBlobs(pageId, allPages, allBlobs, pool, 0);
    }
    
    if (allPages.empty()) return 0;
    
    // Header (8B) + Page Index (N×8B)
    size_t size = 8 + allPages.size() * sizeof(PageIndexEntry);
    
    // Pages Data
    for (uint32_t pageId : allPages) {
        const PageHeader* header = pool.getPageHeader(pageId);
        if (header) {
            size += 16 + header->slot_count * 16;  // PageHeader + Slots
        }
    }
    
    // Blob Index (M×8B)
    size += allBlobs.size() * sizeof(BlobIndexEntry);
    
    // Blob Data
    for (uint32_t blobId : allBlobs) {
        uint32_t blobSize = 0;
        blobStore.get(blobId, &blobSize);
        size += blobSize;
    }
    
    return size;
}

// ============================================================================
// ContainerSerializer 实现 - 第二部分: serialize
// ============================================================================

size_t ContainerSerializer::serialize(const std::vector<uint32_t>& rootPageIds,
                                       std::vector<uint8_t>& buffer,
                                       ContainerPagePool& pool, BlobStore& blobStore) {
    std::vector<uint32_t> allPages;
    std::vector<uint32_t> allBlobs;
    
    for (uint32_t pageId : rootPageIds) {
        collectPagesAndBlobs(pageId, allPages, allBlobs, pool, 0);
    }
    
    if (allPages.empty()) return 0;
    
    // 计算各区域大小
    size_t headerSize = 8;
    size_t pageIndexSize = allPages.size() * sizeof(PageIndexEntry);
    size_t pagesDataSize = 0;
    
    for (uint32_t pageId : allPages) {
        const PageHeader* header = pool.getPageHeader(pageId);
        if (header) {
            pagesDataSize += 16 + header->slot_count * 16;
        }
    }
    
    size_t blobIndexSize = allBlobs.size() * sizeof(BlobIndexEntry);
    size_t blobDataSize = 0;
    for (uint32_t blobId : allBlobs) {
        uint32_t sz = 0;
        blobStore.get(blobId, &sz);
        blobDataSize += sz;
    }
    
    size_t totalSize = headerSize + pageIndexSize + pagesDataSize + blobIndexSize + blobDataSize;
    buffer.resize(totalSize);
    uint8_t* ptr = buffer.data();
    
    // 写入 Header
    *reinterpret_cast<uint16_t*>(ptr) = SERIALIZATION_VERSION;
    ptr += 2;
    *reinterpret_cast<uint16_t*>(ptr) = static_cast<uint16_t>(allPages.size());
    ptr += 2;
    *reinterpret_cast<uint32_t*>(ptr) = static_cast<uint32_t>(allBlobs.size());
    ptr += 4;
    
    // 写入 Page Index
    uint16_t dataOffset = 0;
    for (uint32_t pageId : allPages) {
        const PageHeader* header = pool.getPageHeader(pageId);
        PageIndexEntry entry;
        entry.old_page_id = pageId;
        entry.page_type = header ? header->page_type : 0;
        entry.slot_count = header ? header->slot_count : 0;
        entry.data_offset = dataOffset;
        
        std::memcpy(ptr, &entry, sizeof(entry));
        ptr += sizeof(entry);
        
        dataOffset += static_cast<uint16_t>((16 + entry.slot_count * 16) / 16);
    }
    
    // 写入 Pages Data
    for (uint32_t pageId : allPages) {
        const PageHeader* header = pool.getPageHeader(pageId);
        if (!header) continue;
        
        // 写入 PageHeader
        std::memcpy(ptr, header, 16);
        ptr += 16;
        
        // 写入 Slots
        uint8_t slotCount;
        const SlotData* slots = pool.getSlots(pageId, &slotCount);
        if (slots && slotCount > 0) {
            std::memcpy(ptr, slots, slotCount * 16);
            ptr += slotCount * 16;
        }
    }
    
    // 写入 Blob Index
    for (uint32_t blobId : allBlobs) {
        uint32_t sz = 0;
        blobStore.get(blobId, &sz);
        
        BlobIndexEntry entry;
        entry.old_blob_id = blobId;
        entry.data_size = sz;
        std::memcpy(ptr, &entry, sizeof(entry));
        ptr += sizeof(entry);
    }
    
    // 写入 Blob Data
    for (uint32_t blobId : allBlobs) {
        uint32_t sz = 0;
        const void* data = blobStore.get(blobId, &sz);
        if (data && sz > 0) {
            std::memcpy(ptr, data, sz);
            ptr += sz;
        }
    }
    
    return totalSize;
}

bool ContainerSerializer::readHeader(const void* data, size_t size, Header& header) {
    if (!data || size < 8) return false;
    
    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    header.version = *reinterpret_cast<const uint16_t*>(ptr);
    header.pageCount = *reinterpret_cast<const uint16_t*>(ptr + 2);
    header.blobCount = *reinterpret_cast<const uint32_t*>(ptr + 4);
    
    return header.version == SERIALIZATION_VERSION;
}

// ============================================================================
// ContainerSerializer 实现 - 第三部分: deserialize
// ============================================================================

bool ContainerSerializer::deserialize(const void* data, size_t size,
                                       std::unordered_map<uint32_t, uint32_t>& idMapping,
                                       ContainerPagePool& pool, BlobStore& blobStore) {
    Header header;
    if (!readHeader(data, size, header)) return false;
    if (header.pageCount == 0) return true;  // 空数据
    
    const uint8_t* ptr = static_cast<const uint8_t*>(data) + 8;
    const uint8_t* end = static_cast<const uint8_t*>(data) + size;
    
    // 读取 Page Index
    std::vector<PageIndexEntry> pageIndex(header.pageCount);
    size_t pageIndexBytes = header.pageCount * sizeof(PageIndexEntry);
    if (ptr + pageIndexBytes > end) return false;
    std::memcpy(pageIndex.data(), ptr, pageIndexBytes);
    ptr += pageIndexBytes;
    
    // 计算 Pages Data 区域大小并定位
    const uint8_t* pagesDataStart = ptr;
    size_t pagesDataSize = 0;
    for (const auto& entry : pageIndex) {
        pagesDataSize += 16 + entry.slot_count * 16;
    }
    if (ptr + pagesDataSize > end) return false;
    ptr += pagesDataSize;
    
    // 读取 Blob Index
    std::vector<BlobIndexEntry> blobIndex(header.blobCount);
    if (header.blobCount > 0) {
        size_t blobIndexBytes = header.blobCount * sizeof(BlobIndexEntry);
        if (ptr + blobIndexBytes > end) return false;
        std::memcpy(blobIndex.data(), ptr, blobIndexBytes);
        ptr += blobIndexBytes;
    }
    
    // 先反序列化 Blob，建立 old_blob_id → new_blob_id 映射
    std::unordered_map<uint32_t, uint32_t> blobMapping;
    for (const auto& entry : blobIndex) {
        if (ptr + entry.data_size > end) return false;
        uint32_t newBlobId = blobStore.intern(ptr, entry.data_size);
        blobMapping[entry.old_blob_id] = newBlobId;
        ptr += entry.data_size;
    }
    
    // 分配新页并建立映射
    std::unordered_map<uint32_t, uint32_t> pageMapping;
    for (const auto& entry : pageIndex) {
        PageType type = static_cast<PageType>(entry.page_type);
        uint32_t newPageId = pool.allocPageByType(type, CONTAINER_NULL_REF);
        if (newPageId == CONTAINER_NULL_REF) return false;
        pageMapping[entry.old_page_id] = newPageId;
    }
    
    // 复制页数据并重映射引用
    const uint8_t* pagePtr = pagesDataStart;
    for (const auto& entry : pageIndex) {
        uint32_t newPageId = pageMapping[entry.old_page_id];
        PageHeader* newHeader = pool.getPageHeader(newPageId);
        if (!newHeader) continue;
        
        // 复制 PageHeader (部分字段需要重映射)
        const PageHeader* oldHeader = reinterpret_cast<const PageHeader*>(pagePtr);
        newHeader->flags = oldHeader->flags;
        // next_page 重映射
        if (oldHeader->next_page != CONTAINER_NULL_REF) {
            auto it = pageMapping.find(oldHeader->next_page);
            newHeader->next_page = (it != pageMapping.end()) ? it->second : CONTAINER_NULL_REF;
        }
        // parent_slot 暂不映射（跨 Section 引用复杂）
        newHeader->owner_id = oldHeader->owner_id;
        pagePtr += 16;
        
        // 复制 Slots 并重映射 extra_ref
        uint8_t slotCount;
        SlotData* newSlots = pool.getSlots(newPageId, &slotCount);
        if (newSlots && entry.slot_count > 0) {
            std::memcpy(newSlots, pagePtr, entry.slot_count * 16);
            // 重映射 extra_ref
            for (uint8_t i = 0; i < entry.slot_count; ++i) {
                SlotData& slot = newSlots[i];
                if (slot.extra_ref == CONTAINER_NULL_REF) continue;
                
                if (slot.hasData()) {
                    auto it = blobMapping.find(slot.extra_ref);
                    slot.extra_ref = (it != blobMapping.end()) ? it->second : CONTAINER_NULL_REF;
                } else if (slot.hasChildContainer()) {
                    auto it = pageMapping.find(slot.extra_ref);
                    slot.extra_ref = (it != pageMapping.end()) ? it->second : CONTAINER_NULL_REF;
                }
            }
            pagePtr += entry.slot_count * 16;
        }
    }
    
    // 输出页映射
    idMapping = std::move(pageMapping);
    return true;
}

} // namespace crust


