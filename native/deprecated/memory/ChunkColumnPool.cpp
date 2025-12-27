/**
 * ChunkColumnPool 实现
 * 
 * 支持 Thread-Local Cache 优化
 */

#include "memory/ChunkColumnPool.h"
#include "memory/Allocator.h"
#include <new>
#include <cstring>

namespace crust {

// ============================================================================
// Thread-Local Cache
// ============================================================================

ChunkColumnThreadCache& ChunkColumnPool::getThreadCache() {
    // C++11 thread_local 自动管理每个线程的实例
    thread_local ChunkColumnThreadCache cache;
    return cache;
}

// ============================================================================
// 构造与析构
// ============================================================================

ChunkColumnPool::ChunkColumnPool()
    : freeListHead_(nullptr)
    , allocatedCount_(0)
    , freeCount_(0)
    , generation_(0)
    , initialized_(false)
{
}

ChunkColumnPool::~ChunkColumnPool() {
    cleanup();
}

ChunkColumnPool& ChunkColumnPool::getInstance() {
    static ChunkColumnPool instance;
    return instance;
}

// ============================================================================
// 初始化与清理
// ============================================================================

void ChunkColumnPool::initialize() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (initialized_) {
        return;
    }
    
    // 预分配第一个 Arena (8MB)
    if (!allocateArena()) {
        throw std::bad_alloc();
    }
    
    initialized_ = true;
}

void ChunkColumnPool::cleanup() {
    std::lock_guard<std::mutex> lock(mutex_);
    
    if (!initialized_) {
        return;
    }
    
    // 释放所有 Arena
    freeAllArenas();
    
    // 重置状态
    freeListHead_ = nullptr;
    allocatedCount_.store(0, std::memory_order_relaxed);
    freeCount_ = 0;
    ++generation_;  // 递增代数,使所有 TLS 缓存失效
    initialized_ = false;
}

// ============================================================================
// Arena 管理
// ============================================================================

bool ChunkColumnPool::allocateArena() {
    // 分配 64 字节对齐的大块内存
    void* mem = memory::allocate_aligned(ARENA_SIZE, ALIGNMENT);
    if (!mem) {
        return false;
    }
    
    // 记录 Arena
    arenas_.emplace_back(mem, SLOTS_PER_ARENA);
    
    // 将所有 slot 加入空闲链表
    uint8_t* base = static_cast<uint8_t*>(mem);
    for (size_t i = 0; i < SLOTS_PER_ARENA; ++i) {
        void* slot = base + i * SLOT_SIZE;
        pushFreeSlot(slot);  // pushFreeSlot 内部会 ++freeCount_
    }
    
    return true;
}

void ChunkColumnPool::freeAllArenas() {
    for (auto& arena : arenas_) {
        memory::deallocate_aligned(arena.basePtr);
    }
    arenas_.clear();
}

// ============================================================================
// 空闲链表操作
// ============================================================================

void ChunkColumnPool::pushFreeSlot(void* slot) {
    // 侵入式链表: 在 slot 首部写入 next 指针
    FreeNode* node = static_cast<FreeNode*>(slot);
    node->next = freeListHead_;
    freeListHead_ = node;
    ++freeCount_;  // O(1) 计数
}

void* ChunkColumnPool::popFreeSlot() {
    if (!freeListHead_) {
        return nullptr;
    }
    
    // 取出头节点
    void* slot = freeListHead_;
    freeListHead_ = freeListHead_->next;
    --freeCount_;  // O(1) 计数
    return slot;
}

size_t ChunkColumnPool::popFreeSlotBatch(size_t count, void** outSlots) {
    size_t allocated = 0;
    
    while (allocated < count && freeListHead_) {
        outSlots[allocated] = freeListHead_;
        freeListHead_ = freeListHead_->next;
        --freeCount_;
        ++allocated;
    }
    
    return allocated;
}

void ChunkColumnPool::pushFreeSlotBatch(size_t count, void** slots) {
    for (size_t i = 0; i < count; ++i) {
        pushFreeSlot(slots[i]);
    }
}

// ============================================================================
// 对象池分配操作
// ============================================================================

void* ChunkColumnPool::allocate() {
    // 第一步: 尝试从线程本地缓存获取 (无锁)
    ChunkColumnThreadCache& cache = getThreadCache();
    
    // 检查代数是否匹配
    uint64_t currentGen = generation_;
    if (cache.generation != currentGen) {
        // Pool 已重启,清空缓存
        cache.count = 0;
        cache.generation = currentGen;
    }
    
    void* slot = cache.pop();
    
    if (slot) {
        // 🚀 缓存命中快路径：只有原子递增，没有锁！
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
        return slot;
    }
    
    // 第二步: 缓存为空,批量从全局获取 (需要锁)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 批量获取多个slot填充本地缓存
        constexpr size_t BATCH_SIZE = ChunkColumnThreadCache::CACHE_SIZE / 2;  // 一次取32个
        void* batchSlots[BATCH_SIZE];
        size_t fetched = popFreeSlotBatch(BATCH_SIZE, batchSlots);
        
        // 如果全局也没有,分配新Arena
        if (fetched == 0) {
            if (!allocateArena()) {
                throw std::bad_alloc();
            }
            fetched = popFreeSlotBatch(BATCH_SIZE, batchSlots);
        }
        
        // 第一个slot用于返回,其余放入缓存
        slot = batchSlots[0];
        for (size_t i = 1; i < fetched; ++i) {
            cache.push(batchSlots[i]);
        }
        
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
    }
    
    return slot;
}

void ChunkColumnPool::deallocate(void* ptr) {
    if (!ptr) {
        return;
    }
    
    // 第一步: 尝试放入线程本地缓存 (无锁)
    ChunkColumnThreadCache& cache = getThreadCache();
    
    // 检查代数是否匹配
    uint64_t currentGen = generation_;
    if (cache.generation != currentGen) {
        // Pool 已重启,清空缓存
        cache.count = 0;
        cache.generation = currentGen;
    }
    
    if (cache.push(ptr)) {
        // 🚀 缓存未满快路径：只有原子递减，没有锁！
        allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
        return;
    }
    
    // 第二步: 缓存已满,批量归还到全局 (需要锁)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        
        // 将缓存中的一半归还全局
        constexpr size_t BATCH_SIZE = ChunkColumnThreadCache::CACHE_SIZE / 2;
        void* batchSlots[BATCH_SIZE];
        
        for (size_t i = 0; i < BATCH_SIZE; ++i) {
            batchSlots[i] = cache.pop();
        }
        
        pushFreeSlotBatch(BATCH_SIZE, batchSlots);
        
        // 当前要释放的slot放入缓存
        cache.push(ptr);
        
        allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
    }
}

// ============================================================================
// 统计信息
// ============================================================================

ChunkColumnPool::PoolStats ChunkColumnPool::getStats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    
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

size_t ChunkColumnPool::getAllocatedCount() const {
    // 原子读取，不需要锁
    return allocatedCount_.load(std::memory_order_relaxed);
}

} // namespace crust
