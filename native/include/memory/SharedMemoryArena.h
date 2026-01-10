/**
 * SharedMemoryArena - 分段共享内存 Arena 管理器
 * 
 * 设计目的：
 * - 为 FixedObjectPool 提供跨进程可访问的内存区域
 * - 主进程创建共享内存，调试工具进程可只读访问
 * - 支持动态扩容：当内存不足时自动创建新段
 * 
 * 架构分离：
 * - 池数据 (Section, ChunkColumn 等) → 使用 SharedMemoryArena (跨进程)
 * - 逻辑代码中的 STL 容器 → 继续使用 mimalloc (进程内)
 * 
 * 多段内存模型：
 * - 段0 (Master Segment): 包含 MasterHeader，记录所有段信息
 * - 段1~N: 扩展段，动态创建
 * 
 * 地址表示：
 * - ShmHandle = {segmentIndex, offset} 替代纯 offset
 * - 支持跨段寻址
 * 
 * Windows API:
 * - CreateFileMappingW / OpenFileMappingW
 * - MapViewOfFile / UnmapViewOfFile
 * 
 * 内存布局 (每个段):
 * ┌─────────────────────────────────────────────────────┐
 * │ SegmentHeader (64KB for Master, 4KB for others)     │
 * │   - magic, version, segmentIndex, size              │
 * │   - allocatedOffset (bump allocator)                │
 * │   - (Master only) MasterHeader with segment table   │
 * ├─────────────────────────────────────────────────────┤
 * │ Arena 数据区                                          │
 * │   - 按需分配的连续内存块                               │
 * └─────────────────────────────────────────────────────┘
 */

#ifndef CRUST_SHARED_MEMORY_ARENA_H
#define CRUST_SHARED_MEMORY_ARENA_H

#include <cstdint>
#include <cstddef>
#include <atomic>
#include <string>
#include <vector>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
// Unix/Linux
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust {
namespace memory {

// ============================================================================
// 常量定义
// ============================================================================

constexpr uint32_t SHARED_ARENA_MAGIC = 0x43525354;  // "CRST"
constexpr uint32_t SHARED_ARENA_VERSION = 2;         // 版本2: 支持多段
constexpr size_t MASTER_HEADER_SIZE = 65536;         // 64KB (Master段 header)
constexpr size_t SEGMENT_HEADER_SIZE = 4096;         // 4KB (扩展段 header)
constexpr size_t SHARED_ARENA_ALIGNMENT = 64;        // 64-byte alignment
constexpr size_t MAX_POOL_ARENAS = 4096;             // 最多 4096 个 arena (跨所有段)
constexpr size_t MAX_SEGMENTS = 128;                 // 最多 128 个段 (128 * 512MB = 64GB)
constexpr size_t DEFAULT_SEGMENT_SIZE = 512 * 1024 * 1024;  // 每段 512MB

// ============================================================================
// ShmHandle - 跨段地址句柄
// ============================================================================

struct ShmHandle {
    uint16_t segmentIndex;  // 段索引 (0~65535)
    uint16_t reserved;      // 保留对齐
    uint32_t offset;        // 段内偏移 (0~4GB)
    
    bool isNull() const { return segmentIndex == 0xFFFF || offset == 0; }
    static ShmHandle null() { return {0xFFFF, 0, 0}; }
    
    bool operator==(const ShmHandle& other) const {
        return segmentIndex == other.segmentIndex && offset == other.offset;
    }
    bool operator!=(const ShmHandle& other) const { return !(*this == other); }
};

static_assert(sizeof(ShmHandle) == 8, "ShmHandle must be 8 bytes");

// ============================================================================
// SegmentInfo - 段信息 (存储在 MasterHeader 中)
// ============================================================================

struct SegmentInfo {
    char name[64];          // 段名称 (如 "Local\\crust_world_memory_1")
    uint64_t size;          // 段大小
    uint32_t status;        // 0=空, 1=活跃
    uint32_t reserved;
};  // 80 bytes

static_assert(sizeof(SegmentInfo) == 80, "SegmentInfo must be 80 bytes");

// ============================================================================
// PoolArenaInfo - Pool Arena 信息 (带段索引)
// ============================================================================

struct PoolArenaInfo {
    uint16_t segmentIndex;  // 段索引
    uint16_t reserved;
    uint32_t offset;        // 段内偏移
    uint32_t size;          // Arena 大小
    uint32_t slotSize;      // 每个 slot 的大小
    uint32_t poolId;        // 池标识符 (0=Section, 1=ChunkColumn, ...)
    uint32_t padding;       // 对齐到 24 bytes
};  // 24 bytes

static_assert(sizeof(PoolArenaInfo) == 24, "PoolArenaInfo must be 24 bytes");

// ============================================================================
// SegmentHeader - 每个段的头部 (通用部分)
// ============================================================================

struct SegmentHeader {
    uint32_t magic;                         // SHARED_ARENA_MAGIC
    uint32_t version;                       // SHARED_ARENA_VERSION
    uint32_t segmentIndex;                  // 段索引 (0=Master)
    uint32_t reserved1;
    uint64_t segmentSize;                   // 本段大小
    std::atomic<uint64_t> allocatedOffset;  // Bump allocator 状态
};

// ============================================================================
// MasterHeader - Master段专用头部 (段0)
// ============================================================================

struct MasterHeader {
    // 通用段头部
    SegmentHeader base;
    
    // 段管理
    std::atomic<uint32_t> segmentCount;     // 当前段数量
    uint32_t maxSegments;                   // 最大段数量
    SegmentInfo segments[MAX_SEGMENTS];     // 段信息表 (128 * 80 = 10KB)
    
    // DirtyTracker 偏移
    uint64_t dirtyTrackerOffset;            // SharedDirtyTracker 在本段的偏移
    uint64_t dirtyTrackerSize;              // SharedDirtyTracker 的大小
    
    // RegionTable 偏移 (ChunkColumn 页表)
    uint64_t regionTableOffset;             // SharedRegionTable 在本段的偏移
    uint64_t regionTableSize;               // SharedRegionTable 的大小
    
    // 全局 Arena 表
    std::atomic<uint32_t> arenaCount;       // 全局 Arena 计数
    uint32_t reserved2;
    PoolArenaInfo arenas[MAX_POOL_ARENAS];  // 4096 * 24 = 96KB
    
    // 结构体总大小约 106KB + 一些字节
};

static_assert(sizeof(MasterHeader) <= MASTER_HEADER_SIZE + 64 * 1024, 
              "MasterHeader is too large");

// ============================================================================
// 池 ID 定义
// ============================================================================

enum class SharedPoolId : uint32_t {
    SECTION_POOL = 0,
    CHUNK_COLUMN_POOL = 1,
    SECTION_DATA_POOL = 2,
    // 未来可添加更多池
    MAX_POOLS
};

// ============================================================================
// SharedMemoryArena - 分段共享内存管理器
// ============================================================================

class SharedMemoryArena {
public:
    // ========================================================================
    // 内部结构
    // ========================================================================
    
    struct Segment {
        void* baseAddress = nullptr;
        size_t size = 0;
        std::string name;
#ifdef _WIN32
        HANDLE hFileMapping = nullptr;
#else
        int shmFd = -1;
#endif
    };

    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    SharedMemoryArena();
    ~SharedMemoryArena();
    
    // 禁止拷贝
    SharedMemoryArena(const SharedMemoryArena&) = delete;
    SharedMemoryArena& operator=(const SharedMemoryArena&) = delete;
    
    // ========================================================================
    // 初始化 API
    // ========================================================================
    
    /**
     * 创建共享内存 (主进程调用)
     * 
     * @param name 共享内存基础名称 (如 "Local\\crust_world_memory")
     * @param segmentSize 每段大小 (默认 512MB)
     * @return 是否成功
     */
    bool create(const char* name, size_t segmentSize = DEFAULT_SEGMENT_SIZE);
    
    /**
     * 打开已存在的共享内存 (调试进程调用)
     * 
     * @param name 共享内存基础名称
     * @param readOnly 是否只读 (调试进程应使用 true)
     * @return 是否成功
     */
    bool open(const char* name, bool readOnly = true);
    
    /**
     * 关闭所有共享内存段
     */
    void close();
    
    /**
     * 检查是否已初始化 (至少有一个段)
     */
    bool isInitialized() const { return !segments_.empty(); }
    
    /**
     * 是否为只读模式
     */
    bool isReadOnly() const { return readOnly_; }
    
    // ========================================================================
    // 内存分配 API (仅主进程可用)
    // ========================================================================
    
    /**
     * 从共享内存分配一块 Arena
     * 当当前段空间不足时，自动创建新段
     * 
     * @param size Arena 大小
     * @param alignment 对齐要求
     * @param poolId 池标识符
     * @param slotSize 每个 slot 的大小 (用于调试)
     * @return 分配的内存指针，失败返回 nullptr
     */
    void* allocateArena(size_t size, size_t alignment, SharedPoolId poolId, uint32_t slotSize);
    
    /**
     * 手动触发扩容 (创建新段)
     * @return 是否成功
     */
    bool grow();
    
    // ========================================================================
    // 地址转换 API (ShmHandle)
    // ========================================================================
    
    /**
     * 将指针转换为跨段句柄
     */
    ShmHandle toHandle(const void* ptr) const;
    
    /**
     * 将跨段句柄转换为指针 (O(1))
     */
    void* toPtr(ShmHandle handle) const;
    
    // ========================================================================
    // 旧版兼容 API (仅对段0有效，将被废弃)
    // ========================================================================
    
    [[deprecated("Use toHandle/toPtr instead")]]
    uint64_t ptrToOffset(const void* ptr) const;
    
    [[deprecated("Use toHandle/toPtr instead")]]
    void* offsetToPtr(uint64_t offset) const;
    
    // ========================================================================
    // 访问器
    // ========================================================================
    
    /**
     * 获取 Master 段基地址
     */
    void* getBaseAddress() const { 
        return segments_.empty() ? nullptr : segments_[0].baseAddress; 
    }
    
    /**
     * 获取所有段的总大小
     */
    size_t getTotalSize() const;
    
    /**
     * 获取基础名称
     */
    const char* getName() const { return baseName_.c_str(); }
    
    /**
     * 获取段数量
     */
    size_t getSegmentCount() const { return segments_.size(); }
    
    /**
     * 获取指定段的信息
     */
    const Segment* getSegment(size_t index) const {
        return index < segments_.size() ? &segments_[index] : nullptr;
    }
    
    /**
     * 获取 MasterHeader
     */
    MasterHeader* getMasterHeader() const {
        if (segments_.empty()) return nullptr;
        return static_cast<MasterHeader*>(segments_[0].baseAddress);
    }
    
    /**
     * 获取 DirtyTracker 内存地址
     */
    void* getDirtyTrackerAddress() const;
    
    /**
     * 获取 RegionTable 内存地址
     */
    void* getRegionTableAddress() const;
    
    /**
     * 获取所有段的已分配内存总大小
     */
    size_t getAllocatedSize() const;
    
    /**
     * 获取所有段的剩余可用空间总大小
     */
    size_t getRemainingSize() const;
    
    /**
     * 检查并打开新创建的段 (GUI 端用)
     * @return 新打开的段数量
     */
    size_t checkAndOpenNewSegments();
    
    // ========================================================================
    // 简化 API (Per-World 使用)
    // ========================================================================
    
    /**
     * 简化的分配方法 (用于 WorldContext)
     */
    void* allocate(size_t size, size_t alignment) {
        return allocateArena(size, alignment, SharedPoolId::SECTION_POOL, 0);
    }
    
    // 注意：全局单例 getInstance() 已移除
    // SharedMemoryArena 现在是 Per-World 的，通过 WorldContext.getSharedMemory() 获取

private:
    std::string baseName_;                    // 基础名称 (不含 _N 后缀)
    std::vector<Segment> segments_;           // 所有段
    size_t defaultSegmentSize_ = DEFAULT_SEGMENT_SIZE;
    bool readOnly_ = false;
    bool isOwner_ = false;
    mutable std::mutex growMutex_;            // 扩容锁
    
    // 私有方法
    bool createSegment(size_t index, size_t size);
    bool openSegment(const char* name, size_t index, bool readOnly);
    void closeSegment(Segment& segment);
    void initializeMasterHeader();
    void initializeSegmentHeader(size_t index);
    std::string makeSegmentName(size_t index) const;
    bool growInternal();  // 内部版本，调用者需持有 growMutex_
    
    // 从指定段分配
    void* allocateFromSegment(size_t segmentIndex, size_t size, size_t alignment,
                               SharedPoolId poolId, uint32_t slotSize);
};

// 注意：全局便利函数 getSharedArena() 已移除
// 请使用 WorldContext.getSharedMemory() 获取 Per-World 共享内存

} // namespace memory
} // namespace crust

#endif // CRUST_SHARED_MEMORY_ARENA_H
