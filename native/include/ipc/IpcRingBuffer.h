/**
 * IpcRingBuffer - 基于 RingBuffer 的跨进程通信协议
 * 
 * 设计目标：
 * - 低延迟：共享内存 + 无锁 RingBuffer
 * - 批量查询：单指令可查询多个 chunk
 * - 双向通信：请求队列 + 响应队列
 * 
 * 内存布局：
 * ┌─────────────────────────────────────────────────────┐
 * │ IpcHeader (64 bytes)                                 │
 * │   - magic, version                                   │
 * │   - request/response head/tail                       │
 * ├─────────────────────────────────────────────────────┤
 * │ Request Ring Buffer (32KB)                           │
 * │   - GUI 写入查询请求                                  │
 * │   - 主程序读取并处理                                  │
 * ├─────────────────────────────────────────────────────┤
 * │ Response Ring Buffer (64KB)                          │
 * │   - 主程序写入响应数据                                │
 * │   - GUI 读取结果                                      │
 * └─────────────────────────────────────────────────────┘
 * 
 * 协议设计：
 * - 请求格式: [opcode:4][requestId:4][payload...]
 * - 响应格式: [requestId:4][status:4][payload...]
 * - 支持批量: 单个请求可包含多个查询目标
 */

#ifndef CRUST_IPC_RING_BUFFER_H
#define CRUST_IPC_RING_BUFFER_H

#include <cstdint>
#include <cstddef>
#include <atomic>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust {
namespace ipc {

// ============================================================================
// 常量
// ============================================================================

constexpr uint32_t IPC_MAGIC = 0x49504352;       // "IPCR"
constexpr uint32_t IPC_VERSION = 1;
constexpr size_t IPC_REQUEST_RING_SIZE = 65536;   // 64KB 请求缓冲 (支持64x64区块查询)
constexpr size_t IPC_RESPONSE_RING_SIZE = 65536;  // 64KB 响应缓冲
constexpr size_t IPC_TOTAL_SIZE = 64 + IPC_REQUEST_RING_SIZE + IPC_RESPONSE_RING_SIZE;  // ~128KB

// ============================================================================
// 操作码定义
// ============================================================================

enum class IpcOpcode : uint32_t {
    // 基础操作
    NOP = 0,
    PING = 1,               // 心跳检测
    SET_ACTIVE_WORLD = 2,   // 设置活动世界 (GUI切换世界时使用)
    
    // 查询操作 (批量支持)
    QUERY_CHUNKS = 10,      // 查询多个 chunk 是否加载 (返回 0/1)
    QUERY_CHUNK_HANDLES = 14, // 批量查询 chunk 句柄 (返回 uint32_t 句柄)
    QUERY_SECTIONS = 11,    // 查询多个 section 是否加载
    GET_CHUNK_DATA = 12,    // 获取 chunk 数据偏移
    GET_SECTION_DATA = 13,  // 获取 section 数据偏移
    
    // 统计信息
    GET_WORLD_STATS = 20,   // 获取世界统计信息
    GET_POOL_STATS = 21,    // 获取内存池统计
    
    // 遍历
    LIST_LOADED_CHUNKS = 30, // 列出所有已加载的 chunk
    LIST_LOADED_CHUNKS_RANGE = 31, // 列出指定范围内已加载的 chunk
};

enum class IpcStatus : uint32_t {
    OK = 0,
    INVALID_REQUEST = 1,
    NOT_FOUND = 2,
    BUFFER_FULL = 3,
    TIMEOUT = 4,
};

// ============================================================================
// 请求/响应头
// ============================================================================

struct IpcRequestHeader {
    uint32_t opcode;        // IpcOpcode
    uint32_t requestId;     // 请求 ID (用于匹配响应)
    uint32_t payloadSize;   // 负载大小
    uint32_t reserved;
};  // 16 bytes

struct IpcResponseHeader {
    uint32_t requestId;     // 对应的请求 ID
    uint32_t status;        // IpcStatus
    uint32_t payloadSize;   // 负载大小
    uint32_t reserved;
};  // 16 bytes

// ============================================================================
// 批量查询负载格式
// ============================================================================

/**
 * SET_ACTIVE_WORLD 请求负载
 * GUI切换要查询的世界时使用
 */
struct SetActiveWorldRequest {
    int32_t worldId;  // 世界ID，-1表示无活动世界
};

/**
 * SET_ACTIVE_WORLD 响应负载
 */
struct SetActiveWorldResponse {
    int32_t result;   // 1=成功, 0=失败
    int32_t worldId;  // 实际设置的世界ID
};

/**
 * QUERY_CHUNKS 请求负载
 * 格式: [count:4][cx0:4][cz0:4][cx1:4][cz1:4]...
 */
struct QueryChunksRequest {
    uint32_t count;
    // 后跟 count 个 (cx, cz) 对
};

/**
 * QUERY_CHUNKS 响应负载
 * 格式: [count:4][result0:1][result1:1]... (1=已加载, 0=未加载)
 */
struct QueryChunksResponse {
    uint32_t count;
    // 后跟 count 个 uint8_t 结果
};

/**
 * QUERY_CHUNK_HANDLES 请求负载
 * 格式: [count:4][cx0:4][cz0:4][cx1:4][cz1:4]...
 * 
 * 请求批量查询多个区块的 ChunkColumn 句柄
 */
struct QueryChunkHandlesRequest {
    uint32_t count;
    // 后跟 count 个 (cx:int32, cz:int32) 对
};

/**
 * QUERY_CHUNK_HANDLES 响应负载  
 * 格式: [count:4][handle0:4][handle1:4]...
 * 
 * 返回每个坐标对应的 ChunkColumn 句柄
 * 句柄 = 0xFFFFFFFF 表示区块未加载
 */
struct QueryChunkHandlesResponse {
    uint32_t count;
    // 后跟 count 个 uint32_t 句柄
};

/**
 * LIST_LOADED_CHUNKS_RANGE 请求负载
 * 请求获取指定区域内所有已加载区块的信息
 */
struct ListChunksRangeRequest {
    int32_t minCx;
    int32_t minCz;
    int32_t maxCx;
    int32_t maxCz;
};

/**
 * LIST_LOADED_CHUNKS(_RANGE) 响应中的单个区块信息
 */
struct IpcChunkInfo {
    int32_t cx;
    int32_t cz;
    uint32_t handle;         // ChunkColumn 句柄
    uint32_t sectionMask;    // 哪些 section 有数据 (低24位)
};

/**
 * GET_CHUNK_DATA 请求/响应
 */
struct GetChunkDataRequest {
    int32_t cx;
    int32_t cz;
};

struct GetChunkDataResponse {
    uint64_t columnOffset;   // ChunkColumn 在共享内存中的偏移 (0=不存在)
    int32_t minSectionY;     // 最低 section Y
    int32_t maxSectionY;     // 最高 section Y
};

/**
 * GET_WORLD_STATS 响应结构
 */
struct IpcWorldStats {
    uint64_t loadedChunks;
    uint64_t loadedSections;
    uint64_t usedMemory;
    uint64_t totalPoolMemory;
    int32_t worldId;
    uint8_t isConnected;
    uint8_t padding[3];
};

/**
 * GET_POOL_STATS 响应中的单个池统计
 */
struct IpcPoolStatsEntry {
    char name[32];
    uint64_t allocatedBytes;
    uint64_t usedBytes;
    uint32_t allocatedSlots;
    uint32_t usedSlots;
    uint32_t slotSize;
    uint32_t padding;
};

// ============================================================================
// IPC 共享内存头部
// ============================================================================

struct alignas(64) IpcHeader {
    // 基本信息 (16 bytes)
    uint32_t magic;
    uint32_t version;
    uint32_t serverPid;                  // 主程序 PID
    uint32_t flags;                      // 状态标志 (原 reserved1)
    
    // 请求 RingBuffer 状态 (16 bytes)
    std::atomic<uint32_t> requestHead;   // 写入位置 (GUI 写)
    std::atomic<uint32_t> requestTail;   // 读取位置 (主程序读)
    uint32_t requestSize;                // 缓冲区大小
    uint32_t reserved2;
    
    // 响应 RingBuffer 状态 (16 bytes)
    std::atomic<uint32_t> responseHead;  // 写入位置 (主程序写)
    std::atomic<uint32_t> responseTail;  // 读取位置 (GUI 读)
    uint32_t responseSize;               // 缓冲区大小
    std::atomic<uint32_t> serverHeartbeat;  // 服务端心跳计数 (原 reserved3)
    
    // 统计 (16 bytes)
    std::atomic<uint64_t> totalRequests;
    std::atomic<uint64_t> totalResponses;
};  // 64 bytes

// IpcHeader flags 位定义
constexpr uint32_t IPC_FLAG_SERVER_ALIVE = 0x0001;   // 服务端存活
constexpr uint32_t IPC_FLAG_SOFT_RESET   = 0x0002;   // 正在软重启
constexpr uint32_t IPC_FLAG_SHUTDOWN     = 0x0004;   // 正在关闭

static_assert(sizeof(IpcHeader) == 64, "IpcHeader must be 64 bytes");

// ============================================================================
// IpcRingBuffer - RingBuffer 操作
// ============================================================================

class IpcRingBuffer {
public:
    IpcRingBuffer() = default;
    ~IpcRingBuffer();
    
    // ========================================================================
    // 服务端 API (主程序使用)
    // ========================================================================
    
    /**
     * 创建 IPC 通道 (主程序调用)
     * @param name 共享内存名称
     * @return 是否成功
     */
    bool createServer(const char* name);
    
    /**
     * 处理一个请求
     * @param handler 请求处理回调
     * @return 是否处理了请求
     */
    template<typename Handler>
    bool processRequest(Handler&& handler);
    
    /**
     * 写入响应
     */
    bool writeResponse(uint32_t requestId, IpcStatus status,
                       const void* payload, uint32_t payloadSize);
    
    // ========================================================================
    // 客户端 API (GUI 使用)
    // ========================================================================
    
    /**
     * 连接到 IPC 通道 (GUI 调用)
     * @param name 共享内存名称
     * @return 是否成功
     */
    bool connect(const char* name);
    
    /**
     * 发送请求
     * @param opcode 操作码
     * @param payload 负载数据
     * @param payloadSize 负载大小
     * @return 请求 ID (0=失败)
     */
    uint32_t sendRequest(IpcOpcode opcode, const void* payload, uint32_t payloadSize);
    
    /**
     * 等待响应
     * @param requestId 请求 ID
     * @param outStatus 输出状态
     * @param outPayload 输出负载缓冲区
     * @param maxPayloadSize 缓冲区最大大小
     * @param timeoutMs 超时毫秒
     * @return 实际负载大小 (0=超时或错误)
     */
    uint32_t waitResponse(uint32_t requestId, IpcStatus* outStatus,
                          void* outPayload, uint32_t maxPayloadSize,
                          uint32_t timeoutMs = 1000);
    
    /**
     * 批量查询多个 chunk 是否加载
     * @param positions 坐标数组 [(cx0,cz0), (cx1,cz1), ...]
     * @param count 数量
     * @param outResults 输出结果数组 (1=已加载)
     * @return 是否成功
     */
    bool queryChunks(const int32_t* positions, uint32_t count, uint8_t* outResults);
    
    /**
     * 批量查询多个 chunk 的句柄
     * @param positions 坐标数组 [(cx0,cz0), (cx1,cz1), ...]
     * @param count 数量
     * @param outHandles 输出句柄数组 (INVALID_HANDLE=未加载)
     * @return 是否成功
     */
    bool queryChunkHandles(const int32_t* positions, uint32_t count, uint32_t* outHandles);
    
    /**
     * 设置活动世界
     * @param worldId 世界ID，-1表示无活动世界
     * @return 设置后的世界ID，-1表示失败
     */
    int32_t setActiveWorld(int32_t worldId);
    
    /**
     * 获取指定范围内所有已加载区块信息
     * @param minCx, minCz 范围最小值 (包含)
     * @param maxCx, maxCz 范围最大值 (包含)
     * @param outChunks 输出区块信息数组
     * @param maxCount 最大返回数量
     * @return 实际返回的区块数量
     */
    uint32_t listLoadedChunksInRange(int32_t minCx, int32_t minCz,
                                      int32_t maxCx, int32_t maxCz,
                                      IpcChunkInfo* outChunks, uint32_t maxCount);
    
    /**
     * 获取世界统计信息
     * @param outStats 输出统计结构
     * @return 是否成功
     */
    bool getWorldStats(struct IpcWorldStats* outStats);
    
    /**
     * 获取内存池统计信息
     * @param outEntries 输出统计数组
     * @param maxCount 最大条目数
     * @return 实际返回的条目数
     */
    uint32_t getPoolStats(struct IpcPoolStatsEntry* outEntries, uint32_t maxCount);
    
    // ========================================================================
    // 通用 API
    // ========================================================================
    
    void close();
    bool isInitialized() const { return base_ != nullptr; }
    bool isServer() const { return isServer_; }
    
    IpcHeader* getHeader() const { 
        return reinterpret_cast<IpcHeader*>(base_); 
    }

private:
    void* base_ = nullptr;
    size_t totalSize_ = 0;
    bool isServer_ = false;
    std::atomic<uint32_t> nextRequestId_{1};
    
#ifdef _WIN32
    HANDLE hMapping_ = nullptr;
#else
    int shmFd_ = -1;
#endif

    // RingBuffer 辅助
    uint8_t* getRequestRing() const {
        return static_cast<uint8_t*>(base_) + sizeof(IpcHeader);
    }
    
    uint8_t* getResponseRing() const {
        return static_cast<uint8_t*>(base_) + sizeof(IpcHeader) + IPC_REQUEST_RING_SIZE;
    }
    
    // 写入 RingBuffer
    bool ringWrite(std::atomic<uint32_t>& head, std::atomic<uint32_t>& tail,
                   uint8_t* ring, uint32_t ringSize,
                   const void* data, uint32_t size);
    
    // 读取 RingBuffer
    uint32_t ringRead(std::atomic<uint32_t>& head, std::atomic<uint32_t>& tail,
                      uint8_t* ring, uint32_t ringSize,
                      void* outData, uint32_t maxSize);
    
    // 查看可用空间
    uint32_t ringAvailable(std::atomic<uint32_t>& head, std::atomic<uint32_t>& tail,
                           uint32_t ringSize) const;
};

// ============================================================================
// processRequest 模板实现
// ============================================================================

template<typename Handler>
bool IpcRingBuffer::processRequest(Handler&& handler) {
    if (!isServer_ || !base_) return false;
    
    IpcHeader* hdr = getHeader();
    uint8_t* ring = getRequestRing();
    
    // 检查是否有数据
    uint32_t tail = hdr->requestTail.load(std::memory_order_acquire);
    uint32_t head = hdr->requestHead.load(std::memory_order_acquire);
    
    if (tail == head) {
        return false;  // 无数据
    }
    
    // 读取请求头
    IpcRequestHeader reqHdr;
    uint32_t readPos = tail;
    
    // 复制请求头 (处理环绕)
    for (size_t i = 0; i < sizeof(reqHdr); ++i) {
        reinterpret_cast<uint8_t*>(&reqHdr)[i] = ring[readPos % IPC_REQUEST_RING_SIZE];
        ++readPos;
    }
    
    // 读取负载 (支持最大 64x64 区块查询 = 4 + 4096*8 ≈ 33KB)
    static thread_local uint8_t payload[65536];  // 64KB 缓冲区
    uint32_t payloadSize = reqHdr.payloadSize;
    if (payloadSize > sizeof(payload)) payloadSize = sizeof(payload);
    
    for (uint32_t i = 0; i < payloadSize; ++i) {
        payload[i] = ring[readPos % IPC_REQUEST_RING_SIZE];
        ++readPos;
    }
    
    // 更新 tail
    hdr->requestTail.store(readPos % IPC_REQUEST_RING_SIZE, std::memory_order_release);
    hdr->totalRequests.fetch_add(1, std::memory_order_relaxed);
    
    // 调用处理器
    handler(static_cast<IpcOpcode>(reqHdr.opcode), reqHdr.requestId, 
            payload, payloadSize);
    
    return true;
}

} // namespace ipc
} // namespace crust

#endif // CRUST_IPC_RING_BUFFER_H
