/**
 * FixedObjectPool - 固定大小对象池模板 (分片锁版本)
 * 
 * 设计特性:
 * - Arena 分配大块内存，切分为固定大小 slot
 * - 分片锁设计：16 个分片减少锁竞争
 * - 线程局部缓存：95%+ 操作无锁
 * - 32位句柄节省内存
 * - 可选共享内存支持：用于跨进程数据访问
 * 
 * 分片锁设计:
 * - 16 个分片，每个分片有独立的 mutex 和空闲链表
 * - 分配时根据线程 ID 选择分片
 * - 释放时根据句柄解码分片（同一对象总是归还到原分片）
 * 
 * 句柄设计:
 * - 32位句柄: [shard:4 | arenaIndex:12 | slotIndex:16]
 * - 最多支持 16 分片，4096 个 Arena，每个 Arena 65536 个 slot
 * 
 * 共享内存模式 (Per-World):
 * - 通过 setSharedMemory(arena, poolId) 设置共享内存
 * - Arena 从 SharedMemoryArena 分配，跨进程可访问
 * - STL 容器 (如内部的 vector) 仍使用 mimalloc
 */

#ifndef CRUST_FIXED_OBJECT_POOL_H
#define CRUST_FIXED_OBJECT_POOL_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include <array>
#include <mutex>
#include <atomic>
#include <thread>
#include "Allocator.h"
#include "SharedMemoryArena.h"

namespace crust {

// ============================================================================
// 分片常量
// ============================================================================

constexpr size_t POOL_SHARD_COUNT = 16;
constexpr size_t POOL_SHARD_BITS = 4;
constexpr size_t POOL_SHARD_MASK = POOL_SHARD_COUNT - 1;

// ============================================================================
// ThreadLocalCache - 线程局部缓存（带析构回调）
// ============================================================================

// 前向声明（包含默认参数）
template <typename T, size_t SlotSize, size_t ArenaSize, size_t TLSCacheSize, 
          bool AutoConstruct, bool EnableGeneration = false>
class FixedObjectPool;

template <size_t CacheSize = 64>
struct PoolThreadLocalCache {
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    uint32_t handles[CacheSize];
    size_t count;
    uint64_t generation;
    void* ownerPool;  // 池指针，用于析构时归还
    void (*drainCallback)(void* pool, uint32_t* handles, size_t count);  // 归还回调
    
    PoolThreadLocalCache() : count(0), generation(0), ownerPool(nullptr), drainCallback(nullptr) {
        std::memset(handles, 0xFF, sizeof(handles));
    }
    
    ~PoolThreadLocalCache() {
        // 线程退出时归还所有缓存的句柄
        if (ownerPool && drainCallback && count > 0) {
            drainCallback(ownerPool, handles, count);
            count = 0;
        }
    }
    
    void setOwner(void* pool, void (*callback)(void*, uint32_t*, size_t)) {
        ownerPool = pool;
        drainCallback = callback;
    }
    
    uint32_t pop() {
        if (count > 0) return handles[--count];
        return INVALID_HANDLE;
    }
    
    bool push(uint32_t handle) {
        if (count < CacheSize) {
            handles[count++] = handle;
            return true;
        }
        return false;
    }
    
    bool isEmpty() const { return count == 0; }
    bool isFull() const { return count >= CacheSize; }
    size_t size() const { return count; }
    void clear() { count = 0; ownerPool = nullptr; drainCallback = nullptr; }
};

// ============================================================================
// FixedObjectPool - 分片锁版本
// ============================================================================

// 默认情况下禁用自动构造（生产环境性能优先）
// 测试环境通过 CRUST_ENABLE_AUTO_CONSTRUCT 宏启用
#ifndef CRUST_DEFAULT_AUTO_CONSTRUCT
    #ifdef CRUST_ENABLE_AUTO_CONSTRUCT
        #define CRUST_DEFAULT_AUTO_CONSTRUCT true
    #else
        #define CRUST_DEFAULT_AUTO_CONSTRUCT false
    #endif
#endif

template <typename T, 
          size_t SlotSize = sizeof(T), 
          size_t ArenaSize = 256 * 1024,
          size_t TLSCacheSize = 64,
          bool AutoConstruct = CRUST_DEFAULT_AUTO_CONSTRUCT,
          bool EnableGeneration>  // 是否启用 Generation 验证（跨进程安全），默认值在前向声明
class FixedObjectPool {
public:
    // ========================================================================
    // Generation 验证相关类型（仅当 EnableGeneration=true 时使用）
    // ========================================================================
    
    /**
     * Slot 元数据（4 字节）
     * 存储在 Arena 开头，用于验证句柄是否过期
     */
    struct SlotMetadata {
        uint8_t generation;    // 分配版本号（1-255，0 保留）
        uint8_t flags;         // 状态标志
        uint16_t reserved;     // 保留
        
        static constexpr uint8_t FLAG_FREE = 0;
        static constexpr uint8_t FLAG_ALLOCATED = 1;
    };
    
    // 编译时计算
    static constexpr size_t SLOT_SIZE = SlotSize < sizeof(void*) ? sizeof(void*) : SlotSize;
    static constexpr size_t SLOTS_PER_ARENA_RAW = ArenaSize / SLOT_SIZE;
    
    // Generation 元数据表大小（仅当启用时）
    static constexpr size_t METADATA_TABLE_SIZE = EnableGeneration 
        ? (SLOTS_PER_ARENA_RAW * sizeof(SlotMetadata))
        : 0;
    // 对齐到 64 字节
    static constexpr size_t METADATA_TABLE_ALIGNED = (METADATA_TABLE_SIZE + 63) & ~63;
    // 实际 slot 数量（考虑 metadata 占用的空间）
    static constexpr size_t SLOTS_PER_ARENA = EnableGeneration
        ? (ArenaSize - METADATA_TABLE_ALIGNED) / SLOT_SIZE
        : SLOTS_PER_ARENA_RAW;
    static constexpr size_t ACTUAL_ARENA_SIZE = EnableGeneration
        ? METADATA_TABLE_ALIGNED + SLOTS_PER_ARENA * SLOT_SIZE
        : SLOTS_PER_ARENA * SLOT_SIZE;
    static constexpr size_t DATA_OFFSET = EnableGeneration ? METADATA_TABLE_ALIGNED : 0;
    
    static constexpr uint32_t INVALID_HANDLE = 0xFFFFFFFF;
    
    // 句柄编码常量（根据是否启用 Generation 调整）
    // 启用 Generation: [gen:8 | shard:4 | arena:4 | slot:16]
    // 不启用:          [shard:4 | arena:12 | slot:16]
    static constexpr uint32_t SLOT_BITS = 16;
    static constexpr uint32_t GEN_BITS = EnableGeneration ? 8 : 0;
    static constexpr uint32_t ARENA_BITS = EnableGeneration ? 4 : 12;
    static constexpr uint32_t SLOT_MASK = (1u << SLOT_BITS) - 1;
    static constexpr uint32_t ARENA_MASK = (1u << ARENA_BITS) - 1;
    static constexpr uint32_t GEN_MASK = EnableGeneration ? 0xFF : 0;
    
    static_assert(SLOT_SIZE >= sizeof(void*), "SlotSize must be >= sizeof(void*)");
    static_assert(SLOTS_PER_ARENA <= 65536, "Too many slots per arena");
    static_assert(!EnableGeneration || SLOTS_PER_ARENA <= 65536, "Too many slots for generation mode");
    
    using ThreadCache = PoolThreadLocalCache<TLSCacheSize>;

    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    FixedObjectPool() 
        : allocatedCount_(0)
        , generation_(1)
        , initialized_(false)
        , sharedArena_(nullptr)
        , sharedPoolId_(memory::SharedPoolId::SECTION_POOL) {
        for (auto& shard : shards_) {
            shard.freeListHead = nullptr;
            shard.freeCount = 0;
        }
    }
    
    ~FixedObjectPool() {
        cleanup();
    }
    
    FixedObjectPool(const FixedObjectPool&) = delete;
    FixedObjectPool& operator=(const FixedObjectPool&) = delete;
    
    // ========================================================================
    // 共享内存配置 (Per-World)
    // ========================================================================
    
    /**
     * 设置 Per-World 共享内存
     * 必须在 initialize() 之前调用
     * 
     * @param arena Per-World SharedMemoryArena 指针 (nullptr = 使用 mimalloc)
     * @param poolId 池标识符 (用于调试和区分不同池的数据)
     */
    void setSharedMemory(memory::SharedMemoryArena* arena, memory::SharedPoolId poolId = memory::SharedPoolId::SECTION_POOL) {
        if (initialized_) return;  // 已初始化，不能更改
        sharedArena_ = arena;
        sharedPoolId_ = poolId;
    }
    
    bool isUsingSharedMemory() const { return sharedArena_ != nullptr; }
    
    // ========================================================================
    // 初始化与清理
    // ========================================================================
    
    void initialize() {
        if (initialized_) return;
        // 为每个分片预分配一个 Arena
        for (size_t s = 0; s < POOL_SHARD_COUNT; ++s) {
            std::lock_guard<std::mutex> lock(shards_[s].mutex);
            allocateArenaForShard(s);
        }
        initialized_ = true;
    }
    
    void cleanup() {
        // 清除呼叫線程的 TLS 緩存，避免析構後 TLS 回調訪問已釋放的 pool
        getThreadCache().clear();

        // 清理 Java 句柄
        clearJavaHandles();
        
        for (size_t s = 0; s < POOL_SHARD_COUNT; ++s) {
            std::lock_guard<std::mutex> lock(shards_[s].mutex);
            freeArenasForShard(s);
            shards_[s].freeListHead = nullptr;
            shards_[s].freeCount = 0;
        }
        allocatedCount_.store(0, std::memory_order_relaxed);
        generation_++;
        initialized_ = false;
    }
    
    /**
     * 清零所有 Arena 数据 (用于测试环境清理)
     * 不释放内存，只是清零
     */
    void clearAllData() {
        for (size_t s = 0; s < POOL_SHARD_COUNT; ++s) {
            std::lock_guard<std::mutex> lock(shards_[s].mutex);
            for (auto& arena : shards_[s].arenas) {
                std::memset(arena.basePtr, 0, ACTUAL_ARENA_SIZE);
            }
        }
    }
    
    // ========================================================================
    // 分配操作 (Handle-First API)
    // ========================================================================
    
    /**
     * 分配并返回指针和句柄
     * 如果 AutoConstruct=true，会自动调用 T 的默认构造函数
     */
    std::pair<T*, uint32_t> allocateWithHandle() {
        uint32_t handle = allocateHandle();
        if (handle == INVALID_HANDLE) {
            return {nullptr, INVALID_HANDLE};
        }
        T* ptr = static_cast<T*>(handleToPtr(handle));
        
        // 如果启用自动构造，使用 C++20 construct_at 或 placement new
        if constexpr (AutoConstruct) {
            // 使用 ::new 绕过类的 operator new 重载，直接placement new
            ::new (static_cast<void*>(ptr)) T();
        }
        
        return {ptr, handle};
    }
    
    /**
     * 分配并使用自定义参数构造对象
     * 仅在 AutoConstruct=true 时可用
     */
    template<typename... Args>
    std::pair<T*, uint32_t> allocateWithArgs(Args&&... args) {
        static_assert(AutoConstruct, "allocateWithArgs requires AutoConstruct=true");
        
        uint32_t handle = allocateHandle();
        if (handle == INVALID_HANDLE) {
            return {nullptr, INVALID_HANDLE};
        }
        T* ptr = static_cast<T*>(handleToPtr(handle));
        
        // 使用 ::new 绕过类的 operator new 重载
        ::new (static_cast<void*>(ptr)) T(std::forward<Args>(args)...);
        
        return {ptr, handle};
    }
    
    /**
     * 仅分配句柄
     */
    uint32_t allocateHandle() {
        ThreadCache& cache = getThreadCache();
        
        // 检查 generation
        if (cache.generation != generation_) {
            cache.clear();
            cache.generation = generation_;
        }
        
        // 快路径: 从 TLS Cache 获取
        uint32_t handle = cache.pop();
        if (handle != INVALID_HANDLE) {
            allocatedCount_.fetch_add(1, std::memory_order_relaxed);
            return handle;
        }
        
        // 慢路径: 从分片获取
        return allocateFromShard(cache);
    }
    
    /**
     * 分配裸指针
     */
    void* allocate() {
        auto [ptr, handle] = allocateWithHandle();
        (void)handle;
        return ptr;
    }
    
    // ========================================================================
    // 释放操作
    // ========================================================================
    
    /**
     * 通过句柄释放
     * 如果 AutoConstruct=true，会自动调用 T 的析构函数
     */
    void deallocateHandle(uint32_t handle) {
        if (handle == INVALID_HANDLE) return;
        
        // 如果启用自动构造，显式调用析构函数
        if constexpr (AutoConstruct) {
            T* ptr = static_cast<T*>(handleToPtr(handle));
            if (ptr) {
                ptr->~T();  // 调用析构函数
            }
        }
        
        ThreadCache& cache = getThreadCache();
        
        if (cache.generation != generation_) {
            cache.clear();
            cache.generation = generation_;
        }
        
        allocatedCount_.fetch_sub(1, std::memory_order_relaxed);
        
        // 快路径: 归还到 TLS Cache
        if (cache.push(handle)) {
            return;
        }
        
        // 慢路径: TLS 已满，归还到分片
        deallocateToShard(cache, handle);
    }
    
    /**
     * 通过指针释放
     */
    void deallocate(void* ptr) {
        if (!ptr) return;
        uint32_t handle = ptrToHandle(ptr);
        if (handle != INVALID_HANDLE) {
            deallocateHandle(handle);
        }
    }
    
    // ========================================================================
    // 句柄转换 (无锁，O(1))
    // ========================================================================
    
    /**
     * 句柄编码:
     * - EnableGeneration=true:  [gen:8 | shard:4 | arenaIndex:4 | slotIndex:16]
     * - EnableGeneration=false: [shard:4 | arenaIndex:12 | slotIndex:16]
     */
    static uint32_t makeHandle(uint32_t shard, uint32_t arenaIdx, uint32_t slotIdx, uint8_t gen = 0) {
        if constexpr (EnableGeneration) {
            return (static_cast<uint32_t>(gen) << 24) | 
                   ((shard & 0xF) << 20) | 
                   ((arenaIdx & 0xF) << 16) | 
                   (slotIdx & SLOT_MASK);
        } else {
            (void)gen;  // 未使用
            return (shard << 28) | ((arenaIdx & ARENA_MASK) << SLOT_BITS) | (slotIdx & SLOT_MASK);
        }
    }
    
    static void decodeHandle(uint32_t handle, uint32_t& shard, uint32_t& arenaIdx, 
                             uint32_t& slotIdx, uint8_t& gen) {
        if constexpr (EnableGeneration) {
            gen = static_cast<uint8_t>((handle >> 24) & 0xFF);
            shard = (handle >> 20) & 0xF;
            arenaIdx = (handle >> 16) & 0xF;
            slotIdx = handle & SLOT_MASK;
        } else {
            gen = 0;
            shard = (handle >> 28) & POOL_SHARD_MASK;
            arenaIdx = (handle >> SLOT_BITS) & ARENA_MASK;
            slotIdx = handle & SLOT_MASK;
        }
    }
    
    // 兼容旧接口（不带 gen 参数）
    static void decodeHandle(uint32_t handle, uint32_t& shard, uint32_t& arenaIdx, uint32_t& slotIdx) {
        uint8_t gen;
        decodeHandle(handle, shard, arenaIdx, slotIdx, gen);
    }
    
    /**
     * 获取 Slot 的 metadata（仅当 EnableGeneration=true）
     */
    SlotMetadata* getSlotMetadata(uint32_t shard, uint32_t arenaIdx, uint32_t slotIdx) const {
        if constexpr (EnableGeneration) {
            if (shard >= POOL_SHARD_COUNT) return nullptr;
            if (arenaIdx >= shards_[shard].arenas.size()) return nullptr;
            char* base = static_cast<char*>(shards_[shard].arenas[arenaIdx].basePtr);
            // Metadata 表在 Arena 开头
            return reinterpret_cast<SlotMetadata*>(base) + slotIdx;
        } else {
            (void)shard; (void)arenaIdx; (void)slotIdx;
            return nullptr;
        }
    }
    
    /**
     * 句柄 → 指针 (O(1)，无锁)
     * 当 EnableGeneration=true 时，会验证 generation 是否匹配
     */
    void* handleToPtr(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return nullptr;
        
        uint32_t shard, arenaIdx, slotIdx;
        uint8_t gen;
        decodeHandle(handle, shard, arenaIdx, slotIdx, gen);
        
        if (shard >= POOL_SHARD_COUNT) return nullptr;
        if (arenaIdx >= shards_[shard].arenas.size()) return nullptr;
        if (slotIdx >= SLOTS_PER_ARENA) return nullptr;
        
        // Generation 验证（仅当启用时）
        if constexpr (EnableGeneration) {
            SlotMetadata* meta = getSlotMetadata(shard, arenaIdx, slotIdx);
            if (!meta) return nullptr;
            if (meta->generation != gen || meta->flags != SlotMetadata::FLAG_ALLOCATED) {
                return nullptr;  // 句柄过期
            }
        }
        
        char* base = static_cast<char*>(shards_[shard].arenas[arenaIdx].basePtr);
        return base + DATA_OFFSET + (static_cast<size_t>(slotIdx) * SLOT_SIZE);
    }
    
    /**
     * 检查句柄是否有效（仅当 EnableGeneration=true 时有意义）
     */
    bool isHandleValid(uint32_t handle) const {
        if constexpr (EnableGeneration) {
            return handleToPtr(handle) != nullptr;
        } else {
            // 无 generation 时只做基本边界检查
            if (handle == INVALID_HANDLE) return false;
            uint32_t shard, arenaIdx, slotIdx;
            decodeHandle(handle, shard, arenaIdx, slotIdx);
            return shard < POOL_SHARD_COUNT && 
                   arenaIdx < shards_[shard].arenas.size() &&
                   slotIdx < SLOTS_PER_ARENA;
        }
    }
    
    /**
     * 指针 → 句柄 (O(N) 搜索，无锁)
     * 注意：返回的句柄包含当前的 generation（如果启用）
     */
    uint32_t ptrToHandle(void* ptr) const {
        if (!ptr) return INVALID_HANDLE;
        
        for (size_t shard = 0; shard < POOL_SHARD_COUNT; ++shard) {
            const auto& arenas = shards_[shard].arenas;
            for (size_t arenaIdx = 0; arenaIdx < arenas.size(); ++arenaIdx) {
                char* base = static_cast<char*>(arenas[arenaIdx].basePtr);
                char* dataStart = base + DATA_OFFSET;
                char* dataEnd = dataStart + SLOTS_PER_ARENA * SLOT_SIZE;
                char* p = static_cast<char*>(ptr);
                
                if (p >= dataStart && p < dataEnd) {
                    size_t offset = static_cast<size_t>(p - dataStart);
                    if (offset % SLOT_SIZE != 0) return INVALID_HANDLE;
                    uint32_t slotIdx = static_cast<uint32_t>(offset / SLOT_SIZE);
                    
                    uint8_t gen = 0;
                    if constexpr (EnableGeneration) {
                        SlotMetadata* meta = reinterpret_cast<SlotMetadata*>(base) + slotIdx;
                        gen = meta->generation;
                    }
                    
                    return makeHandle(static_cast<uint32_t>(shard), 
                                      static_cast<uint32_t>(arenaIdx), slotIdx, gen);
                }
            }
        }
        return INVALID_HANDLE;
    }
    
    T* handleToTyped(uint32_t handle) const {
        return static_cast<T*>(handleToPtr(handle));
    }
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    struct PoolStats {
        size_t arenasAllocated;
        size_t totalCapacity;
        size_t activeSlots;
        size_t freeSlots;
        size_t memoryUsed;
    };
    
    PoolStats getStats() const {
        PoolStats stats = {0, 0, 0, 0, 0};
        for (size_t s = 0; s < POOL_SHARD_COUNT; ++s) {
            std::lock_guard<std::mutex> lock(shards_[s].mutex);
            stats.arenasAllocated += shards_[s].arenas.size();
            stats.freeSlots += shards_[s].freeCount;
        }
        stats.totalCapacity = stats.arenasAllocated * SLOTS_PER_ARENA;
        stats.activeSlots = allocatedCount_.load(std::memory_order_relaxed);
        stats.memoryUsed = stats.arenasAllocated * ACTUAL_ARENA_SIZE;
        return stats;
    }
    
    size_t getAllocatedCount() const {
        return allocatedCount_.load(std::memory_order_relaxed);
    }
    
    size_t getGeneration() const { return generation_; }
    
    // ========================================================================
    // Java 安全句柄 API
    // ========================================================================
    
    /**
     * Java 句柄条目结构
     * 包含 generation 字段用于检测过期句柄
     */
    struct JavaHandleEntry {
        T* object = nullptr;                     ///< 对应的对象指针
        uint32_t poolHandle = INVALID_HANDLE;    ///< Pool 原生句柄
        int ownerId = -1;                        ///< 所有者 ID (世界ID/实体ID等)
        int x = 0, y = 0, z = 0;                 ///< 坐标 (可选)
        uint32_t generation = 0;                 ///< 用于检测过期句柄
        bool valid = false;                      ///< 是否有效
    };
    
    /**
     * 为 Java 端分配一个安全句柄
     * 
     * @param object 对象指针
     * @param ownerId 所有者 ID
     * @param x, y, z 坐标
     * @return Java 句柄 (int)，失败返回 -1
     * 
     * 句柄格式: [generation(8bit)][slot(24bit)]
     * - generation: 8位，0-255，用于检测过期句柄
     * - slot: 24位，支持最多 16,777,215 个 slots
     */
    int allocateJavaHandle(T* object, int ownerId = -1, int x = 0, int y = 0, int z = 0) {
        std::lock_guard<std::mutex> lock(javaMutex_);
        
        int slot;
        if (!freeJavaSlots_.empty()) {
            slot = freeJavaSlots_.back();
            freeJavaSlots_.pop_back();
        } else {
            slot = static_cast<int>(javaEntries_.size());
            // 检查 slot 是否超过 24 位限制
            if (slot > 0xFFFFFF) {
                return -1;  // 超过限制
            }
            javaEntries_.emplace_back();
        }
        
        JavaHandleEntry& entry = javaEntries_[slot];
        entry.object = object;
        entry.poolHandle = ptrToHandle(object);
        entry.ownerId = ownerId;
        entry.x = x;
        entry.y = y;
        entry.z = z;
        entry.generation = (entry.generation + 1) & 0xFF;  // 8位循环
        entry.valid = true;
        
        // 编码 Java 句柄: [generation(8bit)][slot(24bit)]
        return static_cast<int>((entry.generation << 24) | static_cast<uint32_t>(slot));
    }
    
    /**
     * 通过 Java 句柄获取对象指针
     * 句柄格式: [generation(8bit)][slot(24bit)]
     */
    T* getByJavaHandle(int javaHandle) const {
        std::lock_guard<std::mutex> lock(javaMutex_);
        
        int slot = javaHandle & 0xFFFFFF;  // 24位 slot
        uint32_t gen = (javaHandle >> 24) & 0xFF;  // 8位 generation
        
        if (slot >= 0 && slot < static_cast<int>(javaEntries_.size())) {
            const JavaHandleEntry& entry = javaEntries_[slot];
            if (entry.valid && entry.generation == gen) {
                return entry.object;
            }
        }
        return nullptr;
    }
    
    /**
     * 检查 Java 句柄是否有效
     */
    bool isJavaHandleValid(int javaHandle) const {
        return getByJavaHandle(javaHandle) != nullptr;
    }
    
    /**
     * 获取 Java 句柄的元信息
     * @param javaHandle Java 句柄
     * @param outOwnerId 输出所有者 ID (worldId)
     * @param outX, outY, outZ 输出坐标
     * @return 是否成功获取
     */
    bool getJavaHandleInfo(int javaHandle, int* outOwnerId, int* outX = nullptr, int* outY = nullptr, int* outZ = nullptr) const {
        std::lock_guard<std::mutex> lock(javaMutex_);
        
        int slot = javaHandle & 0xFFFFFF;
        uint32_t gen = (javaHandle >> 24) & 0xFF;
        
        if (slot >= 0 && slot < static_cast<int>(javaEntries_.size())) {
            const JavaHandleEntry& entry = javaEntries_[slot];
            if (entry.valid && entry.generation == gen) {
                if (outOwnerId) *outOwnerId = entry.ownerId;
                if (outX) *outX = entry.x;
                if (outY) *outY = entry.y;
                if (outZ) *outZ = entry.z;
                return true;
            }
        }
        return false;
    }
    
    /**
     * 释放 Java 句柄
     * 句柄格式: [generation(8bit)][slot(24bit)]
     */
    void releaseJavaHandle(int javaHandle) {
        std::lock_guard<std::mutex> lock(javaMutex_);
        
        int slot = javaHandle & 0xFFFFFF;  // 24位 slot
        uint32_t gen = (javaHandle >> 24) & 0xFF;  // 8位 generation
        
        if (slot >= 0 && slot < static_cast<int>(javaEntries_.size())) {
            JavaHandleEntry& entry = javaEntries_[slot];
            if (entry.valid && entry.generation == gen) {
                entry.valid = false;
                entry.object = nullptr;
                freeJavaSlots_.push_back(slot);
            }
        }
    }
    
    /**
     * 释放指定所有者的所有 Java 句柄
     */
    void releaseJavaHandlesForOwner(int ownerId) {
        std::lock_guard<std::mutex> lock(javaMutex_);
        
        for (size_t i = 0; i < javaEntries_.size(); i++) {
            JavaHandleEntry& entry = javaEntries_[i];
            if (entry.valid && entry.ownerId == ownerId) {
                entry.valid = false;
                entry.object = nullptr;
                freeJavaSlots_.push_back(static_cast<int>(i));
            }
        }
    }
    
    /**
     * 清空所有 Java 句柄
     */
    void clearJavaHandles() {
        std::lock_guard<std::mutex> lock(javaMutex_);
        javaEntries_.clear();
        freeJavaSlots_.clear();
    }

private:
    // ========================================================================
    // 内部函数
    // ========================================================================
    
    /**
     * 句柄 → 指针（内部版本，不验证 generation）
     * 仅用于空闲链表管理等内部操作
     */
    void* handleToPtrInternal(uint32_t handle) const {
        if (handle == INVALID_HANDLE) return nullptr;
        
        uint32_t shard, arenaIdx, slotIdx;
        uint8_t gen;
        decodeHandle(handle, shard, arenaIdx, slotIdx, gen);
        
        if (shard >= POOL_SHARD_COUNT) return nullptr;
        if (arenaIdx >= shards_[shard].arenas.size()) return nullptr;
        if (slotIdx >= SLOTS_PER_ARENA) return nullptr;
        
        char* base = static_cast<char*>(shards_[shard].arenas[arenaIdx].basePtr);
        return base + DATA_OFFSET + (static_cast<size_t>(slotIdx) * SLOT_SIZE);
    }
    
    // ========================================================================
    // 分片结构
    // ========================================================================
    
    struct Arena {
        void* basePtr;
        size_t capacity;
        Arena(void* ptr, size_t cap) : basePtr(ptr), capacity(cap) {}
    };
    
    struct FreeNode {
        uint32_t nextHandle;  // 使用句柄而非指针
    };
    
    // alignas(64) 防止伪共享 - 确保每个分片在不同的缓存行
    // 注意: Shard 大小可能超过 64 字节（mutex + vector），
    // alignas(64) 确保起始地址对齐，减少跨缓存行访问
    struct alignas(64) Shard {
        mutable std::mutex mutex;
        std::vector<Arena> arenas;
        FreeNode* freeListHead;
        size_t freeCount;
        bool useSharedMemory;  // 标记此 arena 是否使用共享内存
        
        Shard() : freeListHead(nullptr), freeCount(0), useSharedMemory(false) {}
    };
    
    // ========================================================================
    // Arena 管理 (需持有分片锁)
    // ========================================================================
    
    bool allocateArenaForShard(size_t shardIdx) {
        void* ptr = nullptr;
        bool isShared = false;
        
        if (sharedArena_) {
            // 从 Per-World 共享内存分配 (自动扩容)
            if (sharedArena_->isInitialized() && !sharedArena_->isReadOnly()) {
                ptr = sharedArena_->allocateArena(
                    ACTUAL_ARENA_SIZE, 
                    64, 
                    sharedPoolId_, 
                    static_cast<uint32_t>(SLOT_SIZE)
                );
                if (ptr) {
                    isShared = true;
                } else {
                    // 共享内存分配失败 (可能达到最大段数)
                    // 不再回退到 mimalloc，因为那会导致 GUI 无法访问数据
                    return false;
                }
            } else {
                // 共享内存未初始化或只读模式
                return false;
            }
        } else {
            // 非共享内存模式 (仅用于测试或特殊情况)
            ptr = memory::allocate_aligned(ACTUAL_ARENA_SIZE, 64);
            isShared = false;
        }
        
        if (!ptr) return false;
        
        Shard& shard = shards_[shardIdx];
        shard.useSharedMemory = isShared;
        uint32_t arenaIdx = static_cast<uint32_t>(shard.arenas.size());
        shard.arenas.emplace_back(ptr, SLOTS_PER_ARENA);
        
        char* base = static_cast<char*>(ptr);
        
        // 初始化 metadata 表（如果启用 generation）
        if constexpr (EnableGeneration) {
            SlotMetadata* metaTable = reinterpret_cast<SlotMetadata*>(base);
            for (size_t i = 0; i < SLOTS_PER_ARENA; ++i) {
                metaTable[i].generation = 0;
                metaTable[i].flags = SlotMetadata::FLAG_FREE;
                metaTable[i].reserved = 0;
            }
        }
        
        // 将所有 slot 加入空闲链表
        char* dataStart = base + DATA_OFFSET;
        for (size_t i = 0; i < SLOTS_PER_ARENA; ++i) {
            uint32_t handle = makeHandle(static_cast<uint32_t>(shardIdx), arenaIdx, 
                                          static_cast<uint32_t>(i));
            FreeNode* node = reinterpret_cast<FreeNode*>(dataStart + i * SLOT_SIZE);
            node->nextHandle = shard.freeListHead ? 
                ptrToHandleInShard(shardIdx, shard.freeListHead) : INVALID_HANDLE;
            shard.freeListHead = node;
            shard.freeCount++;
        }
        
        return true;
    }
    
    void freeArenasForShard(size_t shardIdx) {
        Shard& shard = shards_[shardIdx];
        // 只释放非共享内存的 arena
        // 共享内存的 arena 由 SharedMemoryArena 统一管理，不单独释放
        if (!shard.useSharedMemory) {
            for (auto& arena : shard.arenas) {
                memory::deallocate_aligned(arena.basePtr);
            }
        }
        shard.arenas.clear();
    }
    
    uint32_t ptrToHandleInShard(size_t shardIdx, void* ptr) const {
        if (!ptr) return INVALID_HANDLE;
        const auto& arenas = shards_[shardIdx].arenas;
        for (size_t arenaIdx = 0; arenaIdx < arenas.size(); ++arenaIdx) {
            char* base = static_cast<char*>(arenas[arenaIdx].basePtr);
            char* dataStart = base + DATA_OFFSET;
            char* dataEnd = dataStart + SLOTS_PER_ARENA * SLOT_SIZE;
            char* p = static_cast<char*>(ptr);
            if (p >= dataStart && p < dataEnd) {
                size_t offset = static_cast<size_t>(p - dataStart);
                uint32_t slotIdx = static_cast<uint32_t>(offset / SLOT_SIZE);
                return makeHandle(static_cast<uint32_t>(shardIdx), 
                                  static_cast<uint32_t>(arenaIdx), slotIdx);
            }
        }
        return INVALID_HANDLE;
    }
    
    // ========================================================================
    // 分片空闲链表操作 (需持有分片锁)
    // ========================================================================
    
    void pushFreeHandle(size_t shardIdx, uint32_t handle) {
        void* ptr = handleToPtrInternal(handle);
        if (!ptr) return;
        
        Shard& shard = shards_[shardIdx];
        FreeNode* node = reinterpret_cast<FreeNode*>(ptr);
        node->nextHandle = shard.freeListHead ? 
            ptrToHandleInShard(shardIdx, shard.freeListHead) : INVALID_HANDLE;
        shard.freeListHead = node;
        shard.freeCount++;
        
        // 更新 metadata（释放时标记为 FREE，但不改变 generation）
        if constexpr (EnableGeneration) {
            uint32_t shardId, arenaIdx, slotIdx;
            uint8_t gen;
            decodeHandle(handle, shardId, arenaIdx, slotIdx, gen);
            SlotMetadata* meta = getSlotMetadata(shardId, arenaIdx, slotIdx);
            if (meta) {
                meta->flags = SlotMetadata::FLAG_FREE;
            }
        }
    }
    
    uint32_t popFreeHandle(size_t shardIdx) {
        Shard& shard = shards_[shardIdx];
        if (!shard.freeListHead) return INVALID_HANDLE;
        
        FreeNode* node = shard.freeListHead;
        uint32_t handle = ptrToHandleInShard(shardIdx, node);
        
        if (node->nextHandle != INVALID_HANDLE) {
            shard.freeListHead = reinterpret_cast<FreeNode*>(handleToPtrInternal(node->nextHandle));
        } else {
            shard.freeListHead = nullptr;
        }
        shard.freeCount--;
        
        // 更新 metadata（分配时递增 generation 并标记为 ALLOCATED）
        if constexpr (EnableGeneration) {
            uint32_t s, arenaIdx, slotIdx;
            uint8_t gen;
            decodeHandle(handle, s, arenaIdx, slotIdx, gen);
            SlotMetadata* meta = getSlotMetadata(static_cast<uint32_t>(shardIdx), arenaIdx, slotIdx);
            if (meta) {
                // 递增 generation（0 保留，所以跳过）
                meta->generation = (meta->generation == 255) ? 1 : (meta->generation + 1);
                meta->flags = SlotMetadata::FLAG_ALLOCATED;
                // 重新生成句柄，包含新的 generation
                handle = makeHandle(static_cast<uint32_t>(shardIdx), arenaIdx, slotIdx, meta->generation);
            }
        }
        
        return handle;
    }
    
    // ========================================================================
    // TLS 缓存交互
    // ========================================================================
    
    /**
     * TLS 析构时的批量归还回调
     * 
     * 注意: TLS 缓存中的句柄已经被计入 allocatedCount_，
     * 这里只是归还到分片的空闲链表，不应该减少 allocatedCount_
     */
    static void drainTLSCallback(void* poolPtr, uint32_t* handles, size_t count) {
        auto* pool = static_cast<FixedObjectPool*>(poolPtr);
        if (!pool || !pool->initialized_) return;
        
        // 按分片分组归还
        for (size_t i = 0; i < count; ++i) {
            uint32_t h = handles[i];
            if (h != INVALID_HANDLE) {
                uint32_t shardIdx, arenaIdx, slotIdx;
                pool->decodeHandle(h, shardIdx, arenaIdx, slotIdx);
                
                std::lock_guard<std::mutex> lock(pool->shards_[shardIdx].mutex);
                pool->pushFreeHandle(shardIdx, h);
                // BUG FIX: 不减 allocatedCount_，因为这些句柄仍被用户持有
                // 只有显式 deallocate() 才应该减少计数
            }
        }
    }
    
    ThreadCache& getThreadCache() {
        thread_local ThreadCache cache;
        // 设置归还回调，并在 generation 变化时清空缓存
        if (cache.ownerPool != this || cache.generation != generation_) {
            // generation 变化说明池被重置过，旧句柄无效
            cache.clear();
            cache.setOwner(const_cast<FixedObjectPool*>(this), drainTLSCallback);
            cache.generation = generation_;
        }
        return cache;
    }
    
    /**
     * 选择分片（分片粘性 - 线程固定到特定分片）
     * 使用纯线程 ID 哈希，让线程始终使用同一分片，提高 TLS 命中率
     */
    size_t selectShard() {
        // 线程固定分片，不用 allocCounter，提高局部性
        thread_local size_t cachedShard = std::hash<std::thread::id>{}(std::this_thread::get_id()) & POOL_SHARD_MASK;
        return cachedShard;
    }
    
    /**
     * 从分片获取句柄（TLS Cache 为空时调用）
     */
    uint32_t allocateFromShard(ThreadCache& cache) {
        size_t shardIdx = selectShard();
        std::lock_guard<std::mutex> lock(shards_[shardIdx].mutex);
        
        // 尝试从空闲链表获取
        uint32_t result = popFreeHandle(shardIdx);
        if (result == INVALID_HANDLE) {
            // 分配新 Arena
            if (!allocateArenaForShard(shardIdx)) {
                return INVALID_HANDLE;
            }
            result = popFreeHandle(shardIdx);
        }
        
        if (result == INVALID_HANDLE) {
            return INVALID_HANDLE;
        }
        
        // 批量填充 TLS Cache
        size_t toFill = TLSCacheSize / 2;
        for (size_t i = 0; i < toFill && shards_[shardIdx].freeListHead; ++i) {
            uint32_t h = popFreeHandle(shardIdx);
            if (h != INVALID_HANDLE) {
                cache.push(h);
            }
        }
        
        allocatedCount_.fetch_add(1, std::memory_order_relaxed);
        return result;
    }
    
    /**
     * 归还到分片（TLS Cache 已满时调用）
     * 智能批量归还：将缓存中所有属于目标分片的句柄一起归还
     */
    void deallocateToShard(ThreadCache& cache, uint32_t newHandle) {
        // 根据句柄解码分片
        uint32_t shardIdx, arenaIdx, slotIdx;
        decodeHandle(newHandle, shardIdx, arenaIdx, slotIdx);
        
        // 收集当前缓存中所有属于该分片的句柄
        std::array<uint32_t, TLSCacheSize> sameShardHandles;
        std::array<uint32_t, TLSCacheSize> otherShardHandles;
        size_t sameCount = 0;
        size_t otherCount = 0;
        
        // 扫描缓存，分类句柄
        while (!cache.isEmpty()) {
            uint32_t h = cache.pop();
            if (h != INVALID_HANDLE) {
                uint32_t hShard, hArena, hSlot;
                decodeHandle(h, hShard, hArena, hSlot);
                if (hShard == shardIdx) {
                    sameShardHandles[sameCount++] = h;
                } else {
                    otherShardHandles[otherCount++] = h;
                }
            }
        }
        
        // 只归还一半同分片句柄（保留一些在缓存中）
        size_t toDrain = (sameCount + 1) / 2;  // 至少归还一半
        
        {
            std::lock_guard<std::mutex> lock(shards_[shardIdx].mutex);
            
            // 归还新句柄
            pushFreeHandle(shardIdx, newHandle);
            
            // 批量归还同分片句柄
            for (size_t i = 0; i < toDrain && i < sameCount; ++i) {
                pushFreeHandle(shardIdx, sameShardHandles[i]);
            }
        }
        
        // 将剩余句柄放回缓存
        for (size_t i = toDrain; i < sameCount; ++i) {
            cache.push(sameShardHandles[i]);
        }
        for (size_t i = 0; i < otherCount; ++i) {
            cache.push(otherShardHandles[i]);
        }
    }

    // ========================================================================
    // 成员变量
    // ========================================================================
    
    mutable std::array<Shard, POOL_SHARD_COUNT> shards_;
    std::atomic<size_t> allocatedCount_;
    size_t generation_;
    bool initialized_;
    
    // 共享内存配置 (Per-World)
    memory::SharedMemoryArena* sharedArena_;    // Per-World 共享内存指针 (nullptr = 使用 mimalloc)
    memory::SharedPoolId sharedPoolId_;
    
    // Java 安全句柄相关
    mutable std::mutex javaMutex_;
    std::vector<JavaHandleEntry> javaEntries_;
    std::vector<int> freeJavaSlots_;
};

} // namespace crust

#endif // CRUST_FIXED_OBJECT_POOL_H
