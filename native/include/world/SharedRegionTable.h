/**
 * SharedRegionTable.h - 共享内存 Region 页表 (V2)
 * 
 * 设计目标:
 * 1. 支持无限世界范围
 * 2. O(1) 查询和更新
 * 3. GUI 可直接读取共享内存
 * 4. 动态 Region 分配/回收 (FreeStack)
 * 5. 多世界支持 (worldId)
 * 6. 高效位操作迭代器 (CTZ)
 * 
 * 数据结构:
 * - 使用开放地址哈希表存储 Region 页
 * - 每个 Region 管理 32x32 个 Chunk
 * - 每个 Chunk 存储一个 handle
 * - FreeStack 用于回收空闲页
 */

#ifndef CRUST_SHARED_REGION_TABLE_H
#define CRUST_SHARED_REGION_TABLE_H

#include <cstdint>
#include <atomic>

#ifdef _MSC_VER
#include <intrin.h>
#pragma intrinsic(_BitScanForward)
#endif

namespace crust {
namespace world {

// ============================================================================
// 常量定义
// ============================================================================

/** 每个 Region 包含的 Chunk 数量 (每轴) */
constexpr int REGION_CHUNK_BITS = 5;
constexpr int REGION_CHUNK_SIZE = 1 << REGION_CHUNK_BITS;  // 32
constexpr int REGION_CHUNK_MASK = REGION_CHUNK_SIZE - 1;   // 31

/** 无效句柄 */
constexpr uint32_t INVALID_CHUNK_HANDLE = 0xFFFFFFFF;

/** 无效页索引 (空闲栈哨兵) */
constexpr uint32_t INVALID_PAGE_INDEX = 0xFFFFFFFF;

/** Region 哈希表大小 (必须是 2 的幂) */
constexpr size_t REGION_HASH_BUCKET_BITS = 12;
constexpr size_t REGION_HASH_BUCKET_COUNT = 1 << REGION_HASH_BUCKET_BITS;  // 4096
constexpr size_t REGION_HASH_BUCKET_MASK = REGION_HASH_BUCKET_COUNT - 1;

/** 最大 Region 页数 */
constexpr size_t MAX_REGION_PAGES = 16384;  // 支持 ~16K regions = 512K x 512K chunks

/** 最大世界数量 */
constexpr size_t MAX_WORLDS = 8;

/** Region 表魔数和版本 */
constexpr uint32_t REGION_TABLE_MAGIC = 0x52474E54;  // "RGNT"
constexpr uint32_t REGION_TABLE_VERSION = 2;

// ============================================================================
// RegionPage - 一个 Region 的 Chunk 句柄存储
// ============================================================================

/**
 * Region 页结构 (~4.2KB)
 * 
 * 存储 32x32 = 1024 个 Chunk 的句柄
 */
struct alignas(64) RegionPage {
    int32_t rx;                             // [0-3]   Region X 坐标
    int32_t rz;                             // [4-7]   Region Z 坐标
    int32_t worldId;                        // [8-11]  所属世界 ID
    std::atomic<uint32_t> next;             // [12-15] 哈希链表下一个页索引 (0 = 无)
    std::atomic<uint32_t> chunkCount;       // [16-19] 已加载的 Chunk 数量
    std::atomic<uint32_t> flags;            // [20-23] 标志位 (0=空闲, 1=使用中, 2=待清理)
    uint32_t freeNext;                      // [24-27] 空闲链表下一个 (用于 FreeStack)
    uint32_t pageIndex;                     // [28-31] 自身页索引 (用于快速定位)
    uint32_t chunkMask[REGION_CHUNK_SIZE];  // [32-159] 存在位图 (32 * 4 = 128 bytes)
    uint32_t handles[REGION_CHUNK_SIZE][REGION_CHUNK_SIZE];  // [160-4255] 句柄表
    
    // 标志常量
    static constexpr uint32_t FLAG_FREE = 0;
    static constexpr uint32_t FLAG_IN_USE = 1;
    static constexpr uint32_t FLAG_PENDING_FREE = 2;
    
    void clear() {
        for (int i = 0; i < REGION_CHUNK_SIZE; ++i) {
            chunkMask[i] = 0;
            for (int j = 0; j < REGION_CHUNK_SIZE; ++j) {
                handles[i][j] = INVALID_CHUNK_HANDLE;
            }
        }
        chunkCount.store(0, std::memory_order_release);
    }
    
    void init(int32_t regionX, int32_t regionZ, int32_t wid, uint32_t idx) {
        rx = regionX;
        rz = regionZ;
        worldId = wid;
        pageIndex = idx;
        freeNext = INVALID_PAGE_INDEX;
        next.store(0, std::memory_order_release);
        flags.store(FLAG_IN_USE, std::memory_order_release);
        clear();
    }
    
    // 设置 Chunk handle
    bool setHandle(int localX, int localZ, uint32_t handle) {
        if (localX < 0 || localX >= REGION_CHUNK_SIZE) return false;
        if (localZ < 0 || localZ >= REGION_CHUNK_SIZE) return false;
        
        uint32_t bit = 1u << localX;
        bool wasSet = (chunkMask[localZ] & bit) != 0;
        
        handles[localZ][localX] = handle;
        
        if (handle != INVALID_CHUNK_HANDLE) {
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
    
    // 获取 Chunk handle
    uint32_t getHandle(int localX, int localZ) const {
        if (localX < 0 || localX >= REGION_CHUNK_SIZE) return INVALID_CHUNK_HANDLE;
        if (localZ < 0 || localZ >= REGION_CHUNK_SIZE) return INVALID_CHUNK_HANDLE;
        return handles[localZ][localX];
    }
    
    // 检查 Chunk 是否存在
    bool hasChunk(int localX, int localZ) const {
        if (localX < 0 || localX >= REGION_CHUNK_SIZE) return false;
        if (localZ < 0 || localZ >= REGION_CHUNK_SIZE) return false;
        return (chunkMask[localZ] & (1u << localX)) != 0;
    }
    
    // 检查 Region 是否为空
    bool isEmpty() const { 
        return chunkCount.load(std::memory_order_acquire) == 0; 
    }
    
    // 标记为待清理
    void markPendingFree() {
        flags.store(FLAG_PENDING_FREE, std::memory_order_release);
    }
    
    bool isPendingFree() const {
        return flags.load(std::memory_order_acquire) == FLAG_PENDING_FREE;
    }
    
    bool isInUse() const {
        return flags.load(std::memory_order_acquire) == FLAG_IN_USE;
    }
    
    bool isFree() const {
        return flags.load(std::memory_order_acquire) == FLAG_FREE;
    }
};

static_assert(sizeof(RegionPage) <= 4352, "RegionPage should be ~4KB");

// ============================================================================
// 位迭代器 - 高效遍历存在的 Chunk
// ============================================================================

/**
 * ChunkBitIterator - 使用 CTZ 快速遍历 Region 中存在的 Chunk
 * 
 * 用法:
 *   ChunkBitIterator it(page);
 *   while (it.next(localX, localZ)) {
 *       uint32_t handle = page.getHandle(localX, localZ);
 *       // ...
 *   }
 */
class ChunkBitIterator {
public:
    explicit ChunkBitIterator(const RegionPage& page) 
        : page_(page), row_(0), mask_(page.chunkMask[0]) {}
    
    /**
     * 获取下一个存在的 Chunk
     * @param localX, localZ 输出本地坐标
     * @return 还有更多 Chunk 返回 true
     */
    bool next(int& localX, int& localZ) {
        while (true) {
            if (mask_ != 0) {
                // 找到当前行的第一个设置位
                unsigned long idx;
#ifdef _MSC_VER
                _BitScanForward(&idx, mask_);
#else
                idx = __builtin_ctz(mask_);
#endif
                localX = static_cast<int>(idx);
                localZ = row_;
                // 清除该位
                mask_ &= mask_ - 1;
                return true;
            }
            
            // 移动到下一行
            row_++;
            if (row_ >= REGION_CHUNK_SIZE) {
                return false;  // 遍历完成
            }
            mask_ = page_.chunkMask[row_];
        }
    }
    
    void reset() {
        row_ = 0;
        mask_ = page_.chunkMask[0];
    }
    
private:
    const RegionPage& page_;
    int row_;
    uint32_t mask_;
};

// ============================================================================
// SharedRegionTableHeader - 共享内存头部
// ============================================================================

struct SharedRegionTableHeader {
    uint32_t magic;                         // 魔数 (REGION_TABLE_MAGIC)
    uint32_t version;                       // 版本
    std::atomic<uint32_t> allocatedPages;   // 已分配页数 (高水位)
    uint32_t maxPages;                      // 最大页数
    std::atomic<uint32_t> totalChunks;      // 总 Chunk 数量
    std::atomic<uint32_t> activeRegions;    // 活跃 Region 数量
    
    // FreeStack: 空闲页栈顶 (INVALID_PAGE_INDEX = 空)
    std::atomic<uint32_t> freeStackTop;
    std::atomic<uint32_t> freeStackCount;   // 空闲页数量
    
    // 哈希桶 (每个桶存储第一个 RegionPage 的索引，0 = 空)
    // 注意: 索引 0 表示空，实际页索引从 1 开始
    std::atomic<uint32_t> buckets[REGION_HASH_BUCKET_COUNT];
    
    // RegionPage 池紧随其后
    // RegionPage pages[maxPages];
};

// ============================================================================
// SharedRegionTable - 共享内存 Region 页表操作类
// ============================================================================

/**
 * SharedRegionTable - 共享内存 Region 页表
 * 
 * 使用方式:
 *   // 初始化 (主进程)
 *   SharedRegionTable table;
 *   table.initialize(sharedMemoryBase);
 *   
 *   // 注册 Chunk
 *   table.registerChunk(worldId, cx, cz, handle);
 *   
 *   // 查询 (GUI 进程)
 *   uint32_t handle = table.getChunkHandle(worldId, cx, cz);
 *   
 *   // 注销 Chunk
 *   table.unregisterChunk(worldId, cx, cz);
 */
class SharedRegionTable {
public:
    SharedRegionTable() = default;
    ~SharedRegionTable() = default;
    
    // 禁止拷贝
    SharedRegionTable(const SharedRegionTable&) = delete;
    SharedRegionTable& operator=(const SharedRegionTable&) = delete;
    
    // ========================================================================
    // 静态方法
    // ========================================================================
    
    /**
     * 计算所需的共享内存大小
     */
    static size_t getRequiredSize(size_t maxPages = MAX_REGION_PAGES);
    
    /**
     * Chunk 坐标转 Region 坐标和本地坐标
     */
    static void chunkToRegion(int cx, int cz, 
                               int& rx, int& rz, 
                               int& localX, int& localZ);
    
    /**
     * 计算 Region 哈希值 (包含 worldId)
     */
    static size_t regionHash(int worldId, int rx, int rz);
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    /**
     * 初始化共享内存 (主进程调用)
     * @param baseAddress 共享内存基地址
     * @param maxPages 最大 Region 页数
     * @return 成功返回 true
     */
    bool initialize(void* baseAddress, size_t maxPages = MAX_REGION_PAGES);
    
    /**
     * 附加到已存在的共享内存 (GUI 进程调用)
     * @param baseAddress 共享内存基地址
     * @param readOnly 是否只读
     * @return 成功返回 true
     */
    bool attach(void* baseAddress, bool readOnly = true);
    
    /**
     * 断开连接
     */
    void detach();
    
    /**
     * 检查是否已附加
     */
    bool isAttached() const { return header_ != nullptr; }
    
    // ========================================================================
    // Chunk 操作 (带 worldId)
    // ========================================================================
    
    /**
     * 注册 Chunk (设置 handle)
     * @param worldId 世界 ID
     * @param cx, cz Chunk 坐标
     * @param handle ChunkColumn 句柄
     * @return 成功返回 true
     */
    bool registerChunk(int worldId, int cx, int cz, uint32_t handle);
    
    /**
     * 注销 Chunk (清除 handle)
     * @param worldId 世界 ID
     * @param cx, cz Chunk 坐标
     * @return 返回 true 表示该 Region 变空需要回收
     */
    bool unregisterChunk(int worldId, int cx, int cz);
    
    /**
     * 获取 Chunk handle (只读查询)
     * @param worldId 世界 ID
     * @param cx, cz Chunk 坐标
     * @return handle，不存在返回 INVALID_CHUNK_HANDLE
     */
    uint32_t getChunkHandle(int worldId, int cx, int cz) const;
    
    /**
     * 检查 Chunk 是否存在
     */
    bool isChunkLoaded(int worldId, int cx, int cz) const;
    
    // ========================================================================
    // Region 遍历 (供 GUI 使用)
    // ========================================================================
    
    /**
     * 获取 Region 页 (只读)
     * @param worldId 世界 ID
     * @param rx, rz Region 坐标
     * @return Region 页指针，不存在返回 nullptr
     */
    const RegionPage* getRegionPage(int worldId, int rx, int rz) const;
    
    /**
     * 遍历所有活跃的 Region (供 GUI 渲染)
     * @param callback 回调函数 (RegionPage*, pageIndex) -> bool, 返回 false 停止遍历
     */
    template<typename Callback>
    void forEachActiveRegion(Callback callback) const {
        if (!header_) return;
        
        uint32_t allocated = header_->allocatedPages.load(std::memory_order_acquire);
        for (uint32_t i = 1; i <= allocated && i <= header_->maxPages; ++i) {
            const RegionPage* page = &pages_[i - 1];
            if (page->isInUse()) {
                if (!callback(page, i)) {
                    break;
                }
            }
        }
    }
    
    /**
     * 遍历可见范围内的 Region (视锥剔除优化)
     * 只查询指定范围内的 Region，复杂度 O(可见区域)
     * 
     * @param worldId 世界 ID
     * @param minRx, minRz 最小 Region 坐标
     * @param maxRx, maxRz 最大 Region 坐标
     * @param callback 回调函数 (RegionPage*, rx, rz) -> bool
     */
    template<typename Callback>
    void forEachRegionInRange(int worldId, 
                               int minRx, int minRz, 
                               int maxRx, int maxRz,
                               Callback callback) const {
        if (!header_) return;
        
        for (int rz = minRz; rz <= maxRz; ++rz) {
            for (int rx = minRx; rx <= maxRx; ++rx) {
                const RegionPage* page = findRegion(worldId, rx, rz);
                if (page && page->isInUse()) {
                    if (!callback(page, rx, rz)) {
                        return;
                    }
                }
            }
        }
    }
    
    // ========================================================================
    // 空闲页回收
    // ========================================================================
    
    /**
     * 回收空的 Region 页
     * 当 unregisterChunk 使 Region 变空时调用
     * 
     * @param page 空的 Region 页
     */
    void recycleEmptyRegion(RegionPage* page);
    
    /**
     * 清理待回收的页 (周期性调用)
     * 从哈希链表中解绑空页并放入 FreeStack
     * @return 回收的页数
     */
    uint32_t pruneEmptyRegions();
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    uint32_t getTotalChunks() const;
    uint32_t getActiveRegionCount() const;
    uint32_t getMaxRegions() const;
    uint32_t getAllocatedPages() const;
    uint32_t getFreeStackCount() const;
    
private:
    SharedRegionTableHeader* header_ = nullptr;
    RegionPage* pages_ = nullptr;
    bool readOnly_ = false;
    
    /**
     * 查找 Region (不创建)
     */
    const RegionPage* findRegion(int worldId, int rx, int rz) const;
    RegionPage* findRegion(int worldId, int rx, int rz);
    
    /**
     * 查找或创建 Region
     */
    RegionPage* findOrCreateRegion(int worldId, int rx, int rz);
    
    /**
     * 从 FreeStack 分配页，或分配新页
     */
    RegionPage* allocatePage(int worldId, int rx, int rz, size_t bucketIdx);
    
    /**
     * 将页放回 FreeStack
     */
    void freePage(RegionPage* page);
    
    /**
     * 从哈希链表中解绑页
     */
    bool unlinkFromBucket(RegionPage* page, size_t bucketIdx);
};

} // namespace world
} // namespace crust

#endif // CRUST_SHARED_REGION_TABLE_H

