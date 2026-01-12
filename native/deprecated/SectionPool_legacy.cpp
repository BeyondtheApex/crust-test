/**
 * SectionPool - Section 对象池实现
 */

#include "memory/SectionPool.h"
#include "memory/Allocator.h"
#include <cstring>
#include <new>

namespace crust {

// ============================================================================
// 线程局部缓存
// ============================================================================

static thread_local SectionThreadLocalCache tl_sectionCache;

SectionThreadLocalCache& SectionPool::getThreadCache() {
    return tl_sectionCache;
}

// ============================================================================
// 构造与析构
// ============================================================================

SectionPool::SectionPool()
    : freeListHead_(nullptr)
    , allocatedCount_(0)
    , freeCount_(0)
    , generation_(0)
    , initialized_(false)
{
}

SectionPool::~SectionPool() {
    cleanup();
}

// ============================================================================
// 初始化与清理
// ============================================================================

void SectionPool::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (initialized_) {
        return;
    }
    
    // 预分配一个 Arena
    allocateArena();
    initialized_ = true;
}

void SectionPool::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 递增 generation 使 TLS 缓存失效
    generation_++;
    
    freeAllArenas();
    freeListHead_ = nullptr;
    allocatedCount_.store(0, std::memory_order_relaxed);
    freeCount_ = 0;
    initialized_ = false;
}

void SectionPool::clearAllData() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    for (auto& arena : arenas_) {
        std::memset(arena.basePtr, 0, ARENA_SIZE);
    }
}

// ============================================================================
// Arena 管理
// ============================================================================

bool SectionPool::allocateArena() {
    // 分配 64 字节对齐的内存
    void* ptr = memory::allocate_aligned(ARENA_SIZE, 64);
    if (!ptr) {
        return false;
    }
    
    // 清零
    std::memset(ptr, 0, ARENA_SIZE);
    
    // 添加到 arena 列表
    arenas_.emplace_back(ptr, SLOTS_PER_ARENA);
    
    // 将所有 slot 加入空闲链表
    uint8_t* base = static_cast<uint8_t*>(ptr);
    for (size_t i = 0; i < SLOTS_PER_ARENA; ++i) {
        void* slot = base + i * SLOT_SIZE;
        pushFreeSlot(slot);
    }
    
    return true;
}

void SectionPool::freeAllArenas() {
    for (auto& arena : arenas_) {
        memory::deallocate_aligned(arena.basePtr);
    }
    arenas_.clear();
}

// ============================================================================
// 空闲链表操作
// ============================================================================

void SectionPool::pushFreeSlot(void* slot) {
    FreeNode* node = static_cast<FreeNode*>(slot);
    node->next = freeListHead_;
    freeListHead_ = node;
    freeCount_++;
}

void* SectionPool::popFreeSlot() {
    if (!freeListHead_) {
        return nullptr;
    }
    
    FreeNode* node = freeListHead_;
    freeListHead_ = node->next;
    freeCount_--;
    return node;
}

size_t SectionPool::popFreeSlotBatch(size_t count, void** outSlots) {
    size_t popped = 0;
    while (popped < count && freeListHead_) {
        outSlots[popped++] = popFreeSlot();
    }
    return popped;
}

void SectionPool::pushFreeSlotBatch(size_t count, void** slots) {
    for (size_t i = 0; i < count; ++i) {
        pushFreeSlot(slots[i]);
    }
}

// ============================================================================
// Handle-First 分配 (核心 API)
// ============================================================================

uint32_t SectionPool::allocateHandleOnly() {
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
    std::lock_guard<std::mutex> lock(mutex_);
    
    // 批量获取 ptr
    void* batchPtrs[SectionThreadLocalCache::CACHE_SIZE];
    size_t filled = popFreeSlotBatch(SectionThreadLocalCache::CACHE_SIZE, batchPtrs);
    
    // 如果空闲链表不足，分配新 Arena
    if (filled == 0) {
        if (!allocateArena()) {
            return INVALID_HANDLE;  // 内存不足
        }
        filled = popFreeSlotBatch(SectionThreadLocalCache::CACHE_SIZE, batchPtrs);
    }
    
    // 【关键优化】在填充 TLS 时统一做 ptrToHandle
    // 这是慢路径，可以接受；而且刚分配的 ptr 通常在同一个 Arena
    for (size_t i = 0; i < filled; ++i) {
        uint32_t h = ptrToHandle(batchPtrs[i]);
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

std::pair<Section*, uint32_t> SectionPool::allocateWithHandle() {
    // 1. 获取句柄 (O(1) from TLS)
    uint32_t handle = allocateHandleOnly();
    if (handle == INVALID_HANDLE) {
        return {nullptr, INVALID_HANDLE};
    }
    
    // 2. 句柄转指针 (O(1) 算术运算)
    void* ptr = handleToPtr(handle);
    
    // 3. 原地构造 (全局 Placement New，绕过 Section::operator new)
    Section* section = ::new (ptr) Section();
    
    return {section, handle};
}

// ============================================================================
// 兼容性 API (底层使用 Handle-First)
// ============================================================================

void* SectionPool::allocate() {
    // 直接使用 allocateHandleOnly + handleToPtr
    uint32_t handle = allocateHandleOnly();
    if (handle == INVALID_HANDLE) {
        return nullptr;
    }
    return handleToPtr(handle);
}

void SectionPool::deallocate(void* ptr) {
    if (!ptr) return;
    
    // 需要将 ptr 转换为 handle 存入 TLS
    uint32_t handle = ptrToHandle(ptr);
    if (handle == INVALID_HANDLE) return;
    
    deallocateHandle(handle);
}

// ============================================================================
// 统计信息
// ============================================================================

SectionPool::PoolStats SectionPool::getStats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    
    PoolStats stats;
    stats.arenasAllocated = arenas_.size();
    stats.totalCapacity = arenas_.size() * SLOTS_PER_ARENA;
    stats.activeSlots = allocatedCount_.load(std::memory_order_relaxed);
    stats.freeSlots = freeCount_;
    stats.memoryUsed = arenas_.size() * ARENA_SIZE;
    return stats;
}

size_t SectionPool::getAllocatedCount() const {
    return allocatedCount_.load(std::memory_order_relaxed);
}

// ============================================================================
// 句柄转换
// ============================================================================

uint32_t SectionPool::ptrToHandle(void* ptr) const {
    if (!ptr) {
        return INVALID_HANDLE;
    }
    
    // 遍历 Arena 查找
    for (size_t arenaIdx = 0; arenaIdx < arenas_.size(); ++arenaIdx) {
        const Arena& arena = arenas_[arenaIdx];
        uint8_t* base = static_cast<uint8_t*>(arena.basePtr);
        uint8_t* p = static_cast<uint8_t*>(ptr);
        
        if (p >= base && p < base + ARENA_SIZE) {
            size_t offset = p - base;
            size_t slotIdx = offset / SLOT_SIZE;
            
            // 句柄格式: (arenaIndex << 16) | slotIndex
            return static_cast<uint32_t>((arenaIdx << 16) | slotIdx);
        }
    }
    
    return INVALID_HANDLE;
}

void* SectionPool::handleToPtr(uint32_t handle) const {
    if (handle == INVALID_HANDLE) {
        return nullptr;
    }
    
    size_t arenaIdx = handle >> 16;
    size_t slotIdx = handle & 0xFFFF;
    
    if (arenaIdx >= arenas_.size() || slotIdx >= SLOTS_PER_ARENA) {
        return nullptr;
    }
    
    uint8_t* base = static_cast<uint8_t*>(arenas_[arenaIdx].basePtr);
    return base + slotIdx * SLOT_SIZE;
}

// ============================================================================
// 兼容性：旧版 allocateHandle (已由 allocateHandleOnly 替代)
// ============================================================================

uint32_t SectionPool::allocateHandle() {
    // 直接委托给新的实现
    return allocateHandleOnly();
}

void SectionPool::deallocateHandle(uint32_t handle) {
    if (handle == INVALID_HANDLE) return;
    
    auto& cache = getThreadCache();
    
    // 检查 TLS 缓存 generation
    if (cache.generation != generation_) {
        cache.clear();
        cache.generation = generation_;
    }
    
    allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
    
    // 快路径: 归还句柄到 TLS 缓存
    if (cache.push(handle)) {
        return;
    }
    
    // 慢路径: TLS 缓存已满，归还一半到全局池
    std::lock_guard<std::mutex> lock(mutex_);
    
    size_t halfCount = cache.count / 2;
    for (size_t i = 0; i < halfCount; ++i) {
        uint32_t h = cache.pop();
        void* ptr = handleToPtr(h);
        if (ptr) {
            pushFreeSlot(ptr);
        }
    }
    
    // 现在 TLS 缓存有空间了
    cache.push(handle);
}

// ============================================================================
// Java 安全句柄 API 实现
// ============================================================================

int SectionPool::allocateJavaHandle(Section* section, int worldId, int sx, int sy, int sz) {
    std::lock_guard<std::mutex> lock(javaMutex_);
    
    int slot;
    if (!freeJavaSlots_.empty()) {
        slot = freeJavaSlots_.back();
        freeJavaSlots_.pop_back();
    } else {
        slot = static_cast<int>(javaEntries_.size());
        javaEntries_.emplace_back();
    }
    
    JavaHandleEntry& entry = javaEntries_[slot];
    entry.section = section;
    entry.poolHandle = ptrToHandle(section);
    entry.worldId = worldId;
    entry.sx = sx;
    entry.sy = sy;
    entry.sz = sz;
    entry.generation++;
    entry.valid = true;
    
    // 编码 Java 句柄: [generation(16bit)][slot(16bit)]
    return static_cast<int>((entry.generation << 16) | static_cast<uint32_t>(slot));
}

Section* SectionPool::getByJavaHandle(int javaHandle) const {
    std::lock_guard<std::mutex> lock(javaMutex_);
    
    int slot = javaHandle & 0xFFFF;
    uint32_t gen = (javaHandle >> 16) & 0xFFFF;
    
    if (slot >= 0 && slot < static_cast<int>(javaEntries_.size())) {
        const JavaHandleEntry& entry = javaEntries_[slot];
        if (entry.valid && entry.generation == gen) {
            return entry.section;
        }
    }
    return nullptr;
}

bool SectionPool::isJavaHandleValid(int javaHandle) const {
    return getByJavaHandle(javaHandle) != nullptr;
}

void SectionPool::releaseJavaHandle(int javaHandle) {
    std::lock_guard<std::mutex> lock(javaMutex_);
    
    int slot = javaHandle & 0xFFFF;
    uint32_t gen = (javaHandle >> 16) & 0xFFFF;
    
    if (slot >= 0 && slot < static_cast<int>(javaEntries_.size())) {
        JavaHandleEntry& entry = javaEntries_[slot];
        if (entry.valid && entry.generation == gen) {
            entry.valid = false;
            entry.section = nullptr;
            freeJavaSlots_.push_back(slot);
        }
    }
}

void SectionPool::releaseJavaHandlesForWorld(int worldId) {
    std::lock_guard<std::mutex> lock(javaMutex_);
    
    for (size_t i = 0; i < javaEntries_.size(); i++) {
        JavaHandleEntry& entry = javaEntries_[i];
        if (entry.valid && entry.worldId == worldId) {
            entry.valid = false;
            entry.section = nullptr;
            freeJavaSlots_.push_back(static_cast<int>(i));
        }
    }
}

void SectionPool::clearJavaHandles() {
    std::lock_guard<std::mutex> lock(javaMutex_);
    javaEntries_.clear();
    freeJavaSlots_.clear();
}

} // namespace crust
