/**
 * AsyncIpcService.h - 通用异步IPC服务
 * 
 * 架构设计:
 * - 所有IPC调用都包装为异步操作
 * - 后台线程处理请求，主线程读取缓存
 * - 双缓冲保证无锁读取
 * - 插件通过此服务访问所有IPC数据
 * 
 * 支持的异步操作:
 * 1. 区块列表查询 (getLoadedChunks)
 * 2. 世界统计信息 (getWorldStats)
 * 3. 内存池统计 (getPoolStats)
 * 
 * 使用流程:
 * 1. 初始化时调用 start() 启动后台线程
 * 2. 主线程调用 requestXxx() 提交请求 (非阻塞)
 * 3. 主线程调用 getXxxCache() 获取缓存数据 (非阻塞)
 * 4. 后台线程自动处理请求并更新缓存
 */

#ifndef CRUST_GUI_ASYNC_IPC_SERVICE_H
#define CRUST_GUI_ASYNC_IPC_SERVICE_H

#include <crust/gui/Types.h>
#include <crust/gui/IVoxelSource.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <vector>
#include <queue>
#include <chrono>
#include <functional>

namespace crust {
namespace gui {

// ============================================================================
// 缓存数据结构
// ============================================================================

/** 区块缓存条目 */
struct CachedChunk {
    int32_t cx = 0;
    int32_t cz = 0;
    uint32_t handle = INVALID_HANDLE;
    uint32_t sectionMask = 0;
    bool isLoaded = false;
};

/** 区块列表缓存 */
struct ChunkListCache {
    std::vector<CachedChunk> chunks;
    int32_t minCx = 0, minCz = 0;
    int32_t maxCx = 0, maxCz = 0;
    uint64_t updateTime = 0;
    uint64_t updateId = 0;
    bool valid = false;
};

/** 世界统计缓存 */
struct WorldStatsCache {
    WorldStats stats;
    uint64_t updateTime = 0;
    uint64_t updateId = 0;
    bool valid = false;
};

/** 内存池统计缓存 */
struct PoolStatsCache {
    std::vector<PoolStats> stats;
    uint64_t updateTime = 0;
    uint64_t updateId = 0;
    bool valid = false;
};

// ============================================================================
// 请求类型
// ============================================================================

enum class IpcRequestType {
    NONE,
    CHUNK_LIST,      // 查询区块列表
    WORLD_STATS,     // 查询世界统计
    POOL_STATS,      // 查询内存池统计
};

/** IPC请求 */
struct IpcRequest {
    IpcRequestType type = IpcRequestType::NONE;
    uint64_t requestId = 0;
    
    // CHUNK_LIST 参数
    int32_t minCx = 0, minCz = 0;
    int32_t maxCx = 0, maxCz = 0;
};

// ============================================================================
// AsyncIpcService
// ============================================================================

/**
 * AsyncIpcService - 通用异步IPC服务
 * 
 * 线程安全:
 * - 请求队列: mutex 保护
 * - 缓存: 双缓冲 + 原子交换
 * - 配置: atomic 变量
 */
class AsyncIpcService {
public:
    explicit AsyncIpcService(IVoxelSource* source = nullptr);
    ~AsyncIpcService();
    
    // 禁止拷贝
    AsyncIpcService(const AsyncIpcService&) = delete;
    AsyncIpcService& operator=(const AsyncIpcService&) = delete;
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    void setSource(IVoxelSource* source);
    void start();
    void stop();
    bool isRunning() const { return running_.load(); }
    
    // ========================================================================
    // 区块列表查询
    // ========================================================================
    
    /** 提交区块列表查询请求 (非阻塞) */
    uint64_t requestChunkList(int32_t minCx, int32_t minCz,
                               int32_t maxCx, int32_t maxCz);
    
    /** 获取区块列表缓存 (非阻塞) */
    const ChunkListCache& getChunkListCache() const;
    
    /** 检查区块列表是否有更新 */
    bool hasChunkListUpdate(uint64_t lastSeenId) const {
        return chunkListUpdateId_.load() > lastSeenId;
    }
    
    uint64_t getChunkListUpdateId() const {
        return chunkListUpdateId_.load();
    }
    
    // ========================================================================
    // 世界统计查询
    // ========================================================================
    
    /** 提交世界统计查询请求 (非阻塞) */
    uint64_t requestWorldStats();
    
    /** 获取世界统计缓存 (非阻塞) */
    const WorldStatsCache& getWorldStatsCache() const;
    
    /** 检查世界统计是否有更新 */
    bool hasWorldStatsUpdate(uint64_t lastSeenId) const {
        return worldStatsUpdateId_.load() > lastSeenId;
    }
    
    uint64_t getWorldStatsUpdateId() const {
        return worldStatsUpdateId_.load();
    }
    
    // ========================================================================
    // 内存池统计查询
    // ========================================================================
    
    /** 提交内存池统计查询请求 (非阻塞) */
    uint64_t requestPoolStats();
    
    /** 获取内存池统计缓存 (非阻塞) */
    const PoolStatsCache& getPoolStatsCache() const;
    
    /** 检查内存池统计是否有更新 */
    bool hasPoolStatsUpdate(uint64_t lastSeenId) const {
        return poolStatsUpdateId_.load() > lastSeenId;
    }
    
    uint64_t getPoolStatsUpdateId() const {
        return poolStatsUpdateId_.load();
    }
    
    // ========================================================================
    // 配置
    // ========================================================================
    
    /** 设置请求合并间隔 (毫秒) - 短时间内多次相同请求只执行一次 */
    void setCoalesceInterval(uint32_t ms) { coalesceIntervalMs_ = ms; }
    uint32_t getCoalesceInterval() const { return coalesceIntervalMs_; }
    
    /** 设置最小刷新间隔 (毫秒) */
    void setMinRefreshInterval(uint32_t ms) { minRefreshIntervalMs_ = ms; }
    uint32_t getMinRefreshInterval() const { return minRefreshIntervalMs_; }
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    struct Stats {
        uint64_t totalRequests = 0;
        uint64_t processedRequests = 0;
        uint64_t coalescedRequests = 0;  // 被合并的请求
        uint64_t lastProcessTimeUs = 0;
        uint64_t avgProcessTimeUs = 0;
    };
    
    Stats getStats() const;

private:
    void workerLoop();
    void processRequest(const IpcRequest& request);
    void processChunkList(const IpcRequest& request);
    void processWorldStats();
    void processPoolStats();
    
    static uint64_t getCurrentTimeMs();
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    IVoxelSource* source_ = nullptr;
    
    // 线程控制
    std::thread workerThread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    
    // 请求队列
    mutable std::mutex requestMutex_;
    std::condition_variable requestCv_;
    std::queue<IpcRequest> requestQueue_;
    std::atomic<uint64_t> nextRequestId_{1};
    
    // 请求合并 (存储上次请求时间和参数)
    IpcRequest lastChunkListRequest_;
    uint64_t lastChunkListRequestTime_ = 0;
    uint64_t lastWorldStatsRequestTime_ = 0;
    uint64_t lastPoolStatsRequestTime_ = 0;
    
    // 区块列表双缓冲
    mutable std::mutex chunkListMutex_;
    ChunkListCache chunkListFront_;
    ChunkListCache chunkListBack_;
    std::atomic<uint64_t> chunkListUpdateId_{0};
    
    // 世界统计双缓冲
    mutable std::mutex worldStatsMutex_;
    WorldStatsCache worldStatsFront_;
    WorldStatsCache worldStatsBack_;
    std::atomic<uint64_t> worldStatsUpdateId_{0};
    
    // 内存池统计双缓冲
    mutable std::mutex poolStatsMutex_;
    PoolStatsCache poolStatsFront_;
    PoolStatsCache poolStatsBack_;
    std::atomic<uint64_t> poolStatsUpdateId_{0};
    
    // 配置
    uint32_t coalesceIntervalMs_ = 50;    // 请求合并间隔
    uint32_t minRefreshIntervalMs_ = 100; // 最小刷新间隔
    
    // 统计
    mutable std::mutex statsMutex_;
    Stats stats_;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_ASYNC_IPC_SERVICE_H
