/**
 * SectionDataPool 实现
 * 
 * 支持 Thread-Local Cache 优化
 */

#include "memory/SectionDataPool.h"
#include "memory/Allocator.h"
#include <new>
#include <cstring>
#include <algorithm>

namespace crust {

// ============================================================================
// Thread-Local Cache
// ============================================================================

SectionDataThreadLocalCache& SectionDataPool::getThreadCache() {
    // C++11 thread_local 自动管理每个线程的实例
    thread_local SectionDataThreadLocalCache cache;
    return cache;
}

// ============================================================================
// 构造与析构
// ============================================================================

SectionDataPool::SectionDataPool()
    : freeListHead_(nullptr)
    , allocatedCount_(0)
    , freeCount_(0)
    , generation_(0)
    , initialized_(false)
{
}

SectionDataPool::~SectionDataPool() {
    cleanup();
}

// ============================================================================
// 初始化与清理
// ============================================================================

void SectionDataPool::initialize() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    
    if (initialized_) {
        return;
    }
    
    // 预分配第一个 Arena (64MB)
    if (!allocateArena()) {
        throw std::bad_alloc();
    }
    
    initialized_ = true;
}

void SectionDataPool::cleanup() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    
    if (!initialized_) {
        return;
    }
    
    // 释放所有 Arena
    freeAllArenas();
    
    // 重置状态
    freeListHead_ = nullptr;
    allocatedCount_ = 0;
    freeCount_ = 0;
    ++generation_;  // 递增代数,使所有 TLS 缓存失效
    initialized_ = false;
}

void SectionDataPool::clearAllData() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    
    if (!initialized_) {
        return;
    }
    
    // 清零所有 Arena 的内存
    for (auto& arena : arenas_) {
        std::memset(arena.basePtr, 0, ARENA_SIZE);
    }
}

// ============================================================================
// Arena 管理
// ============================================================================

bool SectionDataPool::allocateArena() {
    // 分配 128 字节对齐的大块内存
    void* mem = memory::allocate_aligned(ARENA_SIZE, 128);
    if (!mem) {
        return false;
    }
    
    // 记录 Arena 索引
    size_t arenaIdx = arenas_.size();
    arenas_.emplace_back(mem, SLOTS_PER_ARENA);
    
    // 维护排序的 (baseAddr, arenaIdx) 列表 (用于 O(logN) 二分查找)
    uintptr_t baseAddr = reinterpret_cast<uintptr_t>(mem);
    auto insertPos = std::lower_bound(
        sortedArenas_.begin(), sortedArenas_.end(),
        std::make_pair(baseAddr, size_t(0)),
        [](const auto& a, const auto& b) { return a.first < b.first; }
    );
    sortedArenas_.insert(insertPos, {baseAddr, arenaIdx});
    
    // 将所有 slot 加入空闲链表
    uint8_t* base = static_cast<uint8_t*>(mem);
    for (size_t i = 0; i < SLOTS_PER_ARENA; ++i) {
        void* slot = base + i * SLOT_SIZE;
        pushFreeSlot(slot);  // pushFreeSlot 内部会 ++freeCount_
    }
    
    return true;
}

void SectionDataPool::freeAllArenas() {
    for (auto& arena : arenas_) {
        memory::deallocate_aligned(arena.basePtr);
    }
    arenas_.clear();
    sortedArenas_.clear();  // 同时清空排序列表
}

// ============================================================================
// 空闲链表操作
// ============================================================================

void SectionDataPool::pushFreeSlot(void* slot) {
    // 侵入式链表: 在 slot 首部写入 next 指针
    FreeNode* node = static_cast<FreeNode*>(slot);
    node->next = freeListHead_;
    freeListHead_ = node;
    ++freeCount_;  // O(1) 计数
}

void* SectionDataPool::popFreeSlot() {
    if (!freeListHead_) {
        return nullptr;
    }
    
    // 取出头节点
    void* slot = freeListHead_;
    freeListHead_ = freeListHead_->next;
    --freeCount_;  // O(1) 计数
    return slot;
}

size_t SectionDataPool::popFreeSlotBatch(size_t count, void** outSlots) {
    size_t allocated = 0;
    
    while (allocated < count && freeListHead_) {
        outSlots[allocated] = freeListHead_;
        freeListHead_ = freeListHead_->next;
        --freeCount_;
        ++allocated;
    }
    
    return allocated;
}

void SectionDataPool::pushFreeSlotBatch(size_t count, void** slots) {
    for (size_t i = 0; i < count; ++i) {
        pushFreeSlot(slots[i]);
    }
}

// ============================================================================
// Handle-First API (核心实现)
// ============================================================================

uint32_t SectionDataPool::allocateHandleOnly() {
    auto& cache = getThreadCache();
    
    // 检查 TLS 缓存 generation
    if (cache.generation != generation_) {
        cache.clear();
        cache.generation = generation_;
    }
    
    // 快路径: 从 TLS 缓存获取句柄 (O(1))
    uint32_t handle = cache.pop();
    if (handle != INVALID_HANDLE) {
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
        return handle;
    }
    
    // 慢路径: 从全局池填充 TLS 缓存
    std::unique_lock<std::shared_mutex> lock(mutex_);
    
    // 批量获取 ptr
    constexpr size_t BATCH_SIZE = SectionDataThreadLocalCache::CACHE_SIZE / 2;
    void* batchPtrs[BATCH_SIZE];
    size_t filled = popFreeSlotBatch(BATCH_SIZE, batchPtrs);
    
    // 如果空闲链表不足，分配新 Arena
    if (filled == 0) {
        if (!allocateArena()) {
            return INVALID_HANDLE;  // 内存不足
        }
        filled = popFreeSlotBatch(BATCH_SIZE, batchPtrs);
    }
    
    // 【关键优化】在填充 TLS 时统一做 ptrToHandle (使用无锁版本)
    // 这是慢路径，可以接受
    for (size_t i = 0; i < filled; ++i) {
        uint32_t h = ptrToHandleLocked(static_cast<SectionData*>(batchPtrs[i]));
        cache.push(h);
    }
    cache.generation = generation_;
    
    // 从刚填充的缓存获取
    handle = cache.pop();
    if (handle != INVALID_HANDLE) {
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return handle;
}

std::pair<SectionData*, uint32_t> SectionDataPool::allocateWithHandle() {
    // 1. 获取句柄 (O(1) from TLS)
    uint32_t handle = allocateHandleOnly();
    if (handle == INVALID_HANDLE) {
        return {nullptr, INVALID_HANDLE};
    }
    
    // 2. 句柄转指针 (O(1) 算术运算)
    SectionData* ptr = handleToPtr(handle);
    
    return {ptr, handle};
}

void SectionDataPool::deallocateHandle(uint32_t handle) {
    if (handle == INVALID_HANDLE) return;
    
    auto& cache = getThreadCache();
    
    // 检查代数是否匹配
    if (cache.generation != generation_) {
        cache.clear();
        cache.generation = generation_;
    }
    
    // 快路径: 放入 TLS 缓存 (O(1))
    if (cache.push(handle)) {
        allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
        return;
    }
    
    // 慢路径: 缓存已满，批量归还到全局
    std::unique_lock<std::shared_mutex> lock(mutex_);
    
    // 将缓存中的一半归还全局 (使用无锁版本的 handleToPtr)
    constexpr size_t BATCH_SIZE = SectionDataThreadLocalCache::CACHE_SIZE / 2;
    void* batchSlots[BATCH_SIZE];
    size_t batchCount = 0;
    
    for (size_t i = 0; i < BATCH_SIZE; ++i) {
        uint32_t h = cache.pop();
        if (h != INVALID_HANDLE) {
            batchSlots[batchCount++] = handleToPtrLocked(h);
        } else {
            break;
        }
    }
    
    pushFreeSlotBatch(batchCount, batchSlots);
    
    // 当前要释放的 handle 放入缓存
    cache.push(handle);
    
    allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
}

// ============================================================================
// 兼容性 API (底层使用 Handle-First)
// ============================================================================

SectionData* SectionDataPool::allocate() {
    // 使用 Handle-First API
    uint32_t handle = allocateHandleOnly();
    if (handle == INVALID_HANDLE) {
        throw std::bad_alloc();
    }
    return handleToPtr(handle);
}

void SectionDataPool::deallocate(SectionData* ptr) {
    if (!ptr) {
        return;
    }
    
    // 使用 Handle-First API
    uint32_t handle = ptrToHandle(ptr);
    if (handle != INVALID_HANDLE) {
        deallocateHandle(handle);
    }
}

// ============================================================================
// 私有辅助方法
// ============================================================================

void SectionDataPool::initSectionData(SectionData* section) {
    // 性能优化策略:
    // 1. Header (128B): 必须清空并设置初始值
    // 2. Blocks (8KB): 不清空，由地形生成器负责填充
    // 3. Lights (4KB): 必须初始化 (block_light=0, sky_light=0xFF)
    
    // 清空 Header
    std::memset(&section->header, 0, sizeof(SectionHeader));
    
    // 设置关键初始值 (不能为0的字段)
    section->header.state = static_cast<uint8_t>(SectionState::EMPTY);
    section->header.biome_palette_size = 1;  // 默认单一 biome
    section->header.reserved_04 = 0;  // 保留字段
    section->header.version.store(0, std::memory_order_relaxed);  // 初始版本
    section->header.biome_palette[0] = 0;  // 默认 biome (plains)
    
    // 初始化光照数据 (block_light=0, sky_light=0xFF)
    std::memset(section->block_light, 0, sizeof(section->block_light));
    std::memset(section->sky_light, 0xFF, sizeof(section->sky_light));
    // reserved_09/reserved_0a 保持为 0（原光照有效标志已废弃，统一到 TypedDirtyTracker）
    
    // blocks[] 不清空，节省 8KB memset 时间
}

SectionData* SectionDataPool::allocateEmpty() {
    SectionData* section = allocate();
    if (section) {
        initSectionData(section);
    }
    return section;
}

std::pair<SectionData*, uint32_t> SectionDataPool::allocateEmptyWithHandle() {
    auto [section, handle] = allocateWithHandle();
    if (section) {
        initSectionData(section);
    }
    return {section, handle};
}

// ============================================================================
// 统计信息
// ============================================================================

SectionDataPool::PoolStats SectionDataPool::getStats() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    
    PoolStats stats;
    stats.arenasAllocated = arenas_.size();
    stats.totalCapacity = arenas_.size() * SLOTS_PER_ARENA;
    stats.activeSlots = allocatedCount_.load(std::memory_order_relaxed);
    
    // O(1) 读取空闲计数，避免遍历链表造成锁竞争
    stats.freeSlots = freeCount_;
    
    // 内存统计
    stats.memoryUsed = stats.arenasAllocated * ARENA_SIZE;
    
    // 碎片化率 = (已分配但未使用的空间) / 总容量
    if (stats.totalCapacity > 0) {
        stats.fragmentation = static_cast<double>(stats.freeSlots) / stats.totalCapacity;
    } else {
        stats.fragmentation = 0.0;
    }
    
    return stats;
}

size_t SectionDataPool::getAllocatedCount() const {
    // 原子读取，不需要锁
    return allocatedCount_.load(std::memory_order_relaxed);
}

// ============================================================================
// 句柄转换
// ============================================================================

// 内部无锁版本，调用者必须已持有 mutex_
uint32_t SectionDataPool::ptrToHandleLocked(SectionData* ptr) const {
    if (!ptr) {
        return INVALID_HANDLE;
    }
    
    uintptr_t ptrAddr = reinterpret_cast<uintptr_t>(ptr);
    
    // 使用二分查找快速定位 Arena O(logN)
    // upper_bound 返回第一个大于 ptrAddr 的迭代器
    auto it = std::upper_bound(
        sortedArenas_.begin(), sortedArenas_.end(),
        std::make_pair(ptrAddr, size_t(0)),
        [](const auto& a, const auto& b) { return a.first < b.first; }
    );
    
    // 如果 it == begin()，表示 ptrAddr 小于所有 Arena 基址
    if (it == sortedArenas_.begin()) {
        return INVALID_HANDLE;
    }
    
    // 向前一个就是可能包含 ptr 的 Arena
    --it;
    uintptr_t candidateBase = it->first;
    size_t arenaIdx = it->second;
    
    // 直接使用 arenaIdx 访问 Arena (O(1) 无需线性查找)
    if (arenaIdx >= arenas_.size()) {
        return INVALID_HANDLE;
    }
    
    const Arena& arena = arenas_[arenaIdx];
    uintptr_t baseAddr = reinterpret_cast<uintptr_t>(arena.basePtr);
    
    // 验证一致性 (baseAddr 应该等于 candidateBase)
    if (baseAddr != candidateBase) {
        return INVALID_HANDLE;  // 数据不一致
    }
    
    uintptr_t endAddr = baseAddr + (arena.capacity * SLOT_SIZE);
    
    // 验证指针在此 Arena 范围内
    if (ptrAddr < baseAddr || ptrAddr >= endAddr) {
        return INVALID_HANDLE;
    }
    
    size_t offset = ptrAddr - baseAddr;
    size_t slotIdx = offset / SLOT_SIZE;
    
    // 验证对齐
    if (offset % SLOT_SIZE != 0) {
        return INVALID_HANDLE;
    }
    
    // 编码句柄
    if (arenaIdx > 0xFFFF || slotIdx > 0xFFFF) {
        return INVALID_HANDLE;
    }
    
    return static_cast<uint32_t>((arenaIdx << 16) | slotIdx);
}

// 内部无锁版本，调用者必须已持有 mutex_
SectionData* SectionDataPool::handleToPtrLocked(uint32_t handle) const {
    if (handle == INVALID_HANDLE) {
        return nullptr;
    }
    
    // 解码句柄
    uint16_t arenaIdx = static_cast<uint16_t>(handle >> 16);
    uint16_t slotIdx = static_cast<uint16_t>(handle & 0xFFFF);
    
    // 检查 Arena 索引有效性
    if (arenaIdx >= arenas_.size()) {
        return nullptr;
    }
    
    const Arena& arena = arenas_[arenaIdx];
    
    // 检查 Slot 索引有效性
    if (slotIdx >= arena.capacity) {
        return nullptr;
    }
    
    // 计算指针
    uint8_t* base = static_cast<uint8_t*>(arena.basePtr);
    return reinterpret_cast<SectionData*>(base + slotIdx * SLOT_SIZE);
}

uint32_t SectionDataPool::ptrToHandle(SectionData* ptr) const {
    if (!ptr) {
        return INVALID_HANDLE;
    }
    
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return ptrToHandleLocked(ptr);
}

SectionData* SectionDataPool::handleToPtr(uint32_t handle) const {
    if (handle == INVALID_HANDLE) {
        return nullptr;
    }
    
    std::shared_lock<std::shared_mutex> lock(mutex_);
    return handleToPtrLocked(handle);
}

} // namespace crust
