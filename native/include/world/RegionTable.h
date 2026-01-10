/**
 * RegionTable - Per-World Region 页表
 * 
 * SharedRegionTable 的 Per-World 版本，移除 worldId 参数。
 * 每个 World 拥有独立的 RegionTable 实例。
 * 
 * 设计目标:
 * 1. 支持无限世界范围
 * 2. O(1) 查询和更新
 * 3. GUI 可直接读取共享内存
 * 4. 动态 Region 分配/回收 (FreeStack)
 * 5. 高效位操作迭代器 (CTZ)
 */

#ifndef CRUST_REGION_TABLE_H
#define CRUST_REGION_TABLE_H

#include <cstdint>
#include <atomic>

namespace crust {
namespace world {

// ============================================================================
// 常量定义
// ============================================================================

/** 每个 Region 包含的 Chunk 数量 (每轴) */
constexpr int RT_REGION_CHUNK_BITS = 5;
constexpr int RT_REGION_CHUNK_SIZE = 1 << RT_REGION_CHUNK_BITS;  // 32
constexpr int RT_REGION_CHUNK_MASK = RT_REGION_CHUNK_SIZE - 1;   // 31

/** 无效句柄 */
constexpr uint32_t RT_INVALID_CHUNK_HANDLE = 0xFFFFFFFF;

/** Region 哈希表大小 (必须是 2 的幂) */
constexpr size_t RT_HASH_BUCKET_COUNT = 4096;
constexpr size_t RT_HASH_BUCKET_MASK = RT_HASH_BUCKET_COUNT - 1;

/** 最大 Region 页数 */
constexpr size_t RT_MAX_REGION_PAGES = 16384;

/** Region 表魔数和版本 */
constexpr uint32_t RT_MAGIC = 0x52544257;  // "RTBW" (RegionTable By World)
constexpr uint32_t RTABLE_VERSION = 1;     // 注意：不能用 RT_VERSION，与 Windows 宏冲突

// ============================================================================
// RegionPage - 一个 Region 的 Chunk 句柄存储
// ============================================================================

struct alignas(64) RTRegionPage {
    int32_t rx;                             // Region X 坐标
    int32_t rz;                             // Region Z 坐标
    std::atomic<uint32_t> nextPage;         // 哈希链表下一个页索引 (0 = 无)
    std::atomic<uint32_t> chunkCount;       // 已加载的 Chunk 数量
    std::atomic<uint32_t> flags;            // 标志位 (0=空闲, 1=使用中)
    uint32_t freeNext;                      // 空闲链表下一个
    uint32_t pageIndex;                     // 自身页索引
    uint32_t reserved;                      // 保留对齐
    uint32_t chunkMask[RT_REGION_CHUNK_SIZE];  // 存在位图
    uint32_t handles[RT_REGION_CHUNK_SIZE][RT_REGION_CHUNK_SIZE];  // 句柄表
    
    static constexpr uint32_t FLAG_FREE = 0;
    static constexpr uint32_t FLAG_IN_USE = 1;
    
    void clear();
    void init(int32_t regionX, int32_t regionZ, uint32_t idx);
    bool setHandle(int localX, int localZ, uint32_t handle);
    uint32_t getHandle(int localX, int localZ) const;
    bool hasChunk(int localX, int localZ) const;
    bool isEmpty() const { return chunkCount.load(std::memory_order_acquire) == 0; }
};

// ============================================================================
// RegionTableHeader - 共享内存头部
// ============================================================================

struct alignas(64) RegionTableHeader {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> pageCount;        // 已分配页数
    std::atomic<uint32_t> freeStackTop;     // 空闲栈顶
    std::atomic<uint32_t> hashBuckets[RT_HASH_BUCKET_COUNT];  // 哈希桶头
    uint8_t reserved[64 - 16];              // 填充到 64 字节边界
};

// ============================================================================
// RegionTable - Per-World Region 页表
// ============================================================================

class RegionTable {
public:
    RegionTable() = default;
    ~RegionTable() = default;
    
    // 禁止拷贝
    RegionTable(const RegionTable&) = delete;
    RegionTable& operator=(const RegionTable&) = delete;
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    /**
     * 获取所需的共享内存大小
     */
    static size_t getRequiredSize();
    
    /**
     * 初始化 (主进程调用)
     * @param baseAddress 共享内存基地址
     * @return 是否成功
     */
    bool initialize(void* baseAddress);
    
    /**
     * 附加到已存在的共享内存 (GUI 进程调用)
     */
    bool attach(void* baseAddress, bool readOnly = true);
    
    /**
     * 分离共享内存
     */
    void detach();
    
    /**
     * 检查是否已初始化
     */
    bool isInitialized() const { return header_ != nullptr; }
    
    // ========================================================================
    // Chunk 操作 (不再需要 worldId 参数)
    // ========================================================================
    
    /**
     * 注册 Chunk (加载时调用)
     */
    bool registerChunk(int cx, int cz, uint32_t handle);
    
    /**
     * 注销 Chunk (卸载时调用)
     */
    bool unregisterChunk(int cx, int cz);
    
    /**
     * 获取 Chunk 句柄
     */
    uint32_t getChunkHandle(int cx, int cz) const;
    
    /**
     * 检查 Chunk 是否已加载
     */
    bool isChunkLoaded(int cx, int cz) const;
    
    // ========================================================================
    // Region 操作
    // ========================================================================
    
    /**
     * 获取 Region 页
     */
    const RTRegionPage* getRegionPage(int rx, int rz) const;
    
    /**
     * 获取已使用的 Region 数量
     */
    uint32_t getRegionCount() const;
    
    // ========================================================================
    // 坐标转换
    // ========================================================================
    
    static void chunkToRegion(int cx, int cz, int& rx, int& rz, int& localX, int& localZ);

private:
    RegionTableHeader* header_ = nullptr;
    RTRegionPage* pages_ = nullptr;
    bool readOnly_ = false;
    
    // 内部方法
    RTRegionPage* findRegion(int rx, int rz);
    const RTRegionPage* findRegion(int rx, int rz) const;
    RTRegionPage* allocateRegion(int rx, int rz);
    static size_t regionHash(int rx, int rz);
};

} // namespace world
} // namespace crust

#endif // CRUST_REGION_TABLE_H
