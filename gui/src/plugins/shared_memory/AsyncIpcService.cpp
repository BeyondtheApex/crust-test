/**
 * AsyncIpcService.cpp - 通用异步IPC服务实现
 */

#include "AsyncIpcService.h"

namespace crust {
namespace gui {

// ============================================================================
// 构造/析构
// ============================================================================

AsyncIpcService::AsyncIpcService(IVoxelSource* source)
    : source_(source) {
}

AsyncIpcService::~AsyncIpcService() {
    stop();
}

// ============================================================================
// 生命周期
// ============================================================================

void AsyncIpcService::setSource(IVoxelSource* source) {
    bool wasRunning = running_.load();
    if (wasRunning) {
        stop();
    }
    source_ = source;
    if (wasRunning && source_) {
        start();
    }
}

void AsyncIpcService::start() {
    if (running_.load()) return;
    
    stopRequested_.store(false);
    running_.store(true);
    workerThread_ = std::thread(&AsyncIpcService::workerLoop, this);
}

void AsyncIpcService::stop() {
    if (!running_.load()) return;
    
    stopRequested_.store(true);
    requestCv_.notify_one();
    
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
    
    running_.store(false);
}

// ============================================================================
// 区块列表查询
// ============================================================================

uint64_t AsyncIpcService::requestChunkList(int32_t minCx, int32_t minCz,
                                            int32_t maxCx, int32_t maxCz) {
    uint64_t now = getCurrentTimeMs();
    uint64_t reqId = nextRequestId_.fetch_add(1);
    
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        
        // 检查是否可以合并 (相同参数 + 间隔内)
        if (now - lastChunkListRequestTime_ < coalesceIntervalMs_ &&
            lastChunkListRequest_.minCx == minCx &&
            lastChunkListRequest_.minCz == minCz &&
            lastChunkListRequest_.maxCx == maxCx &&
            lastChunkListRequest_.maxCz == maxCz) {
            std::lock_guard<std::mutex> slock(statsMutex_);
            stats_.coalescedRequests++;
            stats_.totalRequests++;
            return reqId;  // 合并请求，不入队
        }
        
        IpcRequest req;
        req.type = IpcRequestType::CHUNK_LIST;
        req.requestId = reqId;
        req.minCx = minCx;
        req.minCz = minCz;
        req.maxCx = maxCx;
        req.maxCz = maxCz;
        
        requestQueue_.push(req);
        lastChunkListRequest_ = req;
        lastChunkListRequestTime_ = now;
    }
    
    requestCv_.notify_one();
    
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.totalRequests++;
    }
    
    return reqId;
}

const ChunkListCache& AsyncIpcService::getChunkListCache() const {
    std::lock_guard<std::mutex> lock(chunkListMutex_);
    return chunkListFront_;
}

// ============================================================================
// 世界统计查询
// ============================================================================

uint64_t AsyncIpcService::requestWorldStats() {
    uint64_t now = getCurrentTimeMs();
    uint64_t reqId = nextRequestId_.fetch_add(1);
    
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        
        // 检查是否可以合并
        if (now - lastWorldStatsRequestTime_ < coalesceIntervalMs_) {
            std::lock_guard<std::mutex> slock(statsMutex_);
            stats_.coalescedRequests++;
            stats_.totalRequests++;
            return reqId;
        }
        
        IpcRequest req;
        req.type = IpcRequestType::WORLD_STATS;
        req.requestId = reqId;
        
        requestQueue_.push(req);
        lastWorldStatsRequestTime_ = now;
    }
    
    requestCv_.notify_one();
    
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.totalRequests++;
    }
    
    return reqId;
}

const WorldStatsCache& AsyncIpcService::getWorldStatsCache() const {
    std::lock_guard<std::mutex> lock(worldStatsMutex_);
    return worldStatsFront_;
}

// ============================================================================
// 内存池统计查询
// ============================================================================

uint64_t AsyncIpcService::requestPoolStats() {
    uint64_t now = getCurrentTimeMs();
    uint64_t reqId = nextRequestId_.fetch_add(1);
    
    {
        std::lock_guard<std::mutex> lock(requestMutex_);
        
        // 检查是否可以合并
        if (now - lastPoolStatsRequestTime_ < coalesceIntervalMs_) {
            std::lock_guard<std::mutex> slock(statsMutex_);
            stats_.coalescedRequests++;
            stats_.totalRequests++;
            return reqId;
        }
        
        IpcRequest req;
        req.type = IpcRequestType::POOL_STATS;
        req.requestId = reqId;
        
        requestQueue_.push(req);
        lastPoolStatsRequestTime_ = now;
    }
    
    requestCv_.notify_one();
    
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.totalRequests++;
    }
    
    return reqId;
}

const PoolStatsCache& AsyncIpcService::getPoolStatsCache() const {
    std::lock_guard<std::mutex> lock(poolStatsMutex_);
    return poolStatsFront_;
}

// ============================================================================
// 统计
// ============================================================================

AsyncIpcService::Stats AsyncIpcService::getStats() const {
    std::lock_guard<std::mutex> lock(statsMutex_);
    return stats_;
}

// ============================================================================
// 工作线程
// ============================================================================

void AsyncIpcService::workerLoop() {
    while (!stopRequested_.load()) {
        IpcRequest request;
        bool hasRequest = false;
        
        {
            std::unique_lock<std::mutex> lock(requestMutex_);
            
            requestCv_.wait_for(lock, std::chrono::milliseconds(minRefreshIntervalMs_),
                [this]() {
                    return !requestQueue_.empty() || stopRequested_.load();
                });
            
            if (stopRequested_.load()) break;
            
            if (!requestQueue_.empty()) {
                request = requestQueue_.front();
                requestQueue_.pop();
                hasRequest = true;
            }
        }
        
        if (hasRequest) {
            processRequest(request);
        }
    }
}

void AsyncIpcService::processRequest(const IpcRequest& request) {
    auto startTime = std::chrono::high_resolution_clock::now();
    
    switch (request.type) {
        case IpcRequestType::CHUNK_LIST:
            processChunkList(request);
            break;
        case IpcRequestType::WORLD_STATS:
            processWorldStats();
            break;
        case IpcRequestType::POOL_STATS:
            processPoolStats();
            break;
        default:
            break;
    }
    
    auto endTime = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::microseconds>(
        endTime - startTime).count();
    
    {
        std::lock_guard<std::mutex> lock(statsMutex_);
        stats_.processedRequests++;
        stats_.lastProcessTimeUs = static_cast<uint64_t>(duration);
        if (stats_.avgProcessTimeUs == 0) {
            stats_.avgProcessTimeUs = stats_.lastProcessTimeUs;
        } else {
            stats_.avgProcessTimeUs = (stats_.avgProcessTimeUs * 7 + stats_.lastProcessTimeUs) / 8;
        }
    }
}

void AsyncIpcService::processChunkList(const IpcRequest& request) {
    if (!source_ || !source_->isConnected()) return;
    
    // 计算视口内所有区块坐标
    int32_t width = request.maxCx - request.minCx + 1;
    int32_t height = request.maxCz - request.minCz + 1;
    uint32_t totalCount = static_cast<uint32_t>(width * height);
    
    // 限制最大查询数量
    constexpr uint32_t MAX_QUERY = 4096;  // 64x64 区块
    if (totalCount > MAX_QUERY) {
        totalCount = MAX_QUERY;
    }
    
    // 构建坐标数组
    std::vector<int32_t> positions(totalCount * 2);
    uint32_t idx = 0;
    for (int32_t cz = request.minCz; cz <= request.maxCz && idx < totalCount; ++cz) {
        for (int32_t cx = request.minCx; cx <= request.maxCx && idx < totalCount; ++cx) {
            positions[idx * 2] = cx;
            positions[idx * 2 + 1] = cz;
            ++idx;
        }
    }
    
    // 批量查询句柄
    std::vector<uint32_t> handles(totalCount);
    source_->queryChunkHandles(positions.data(), totalCount, handles.data());
    
    // 填充 back buffer
    chunkListBack_.chunks.clear();
    chunkListBack_.chunks.reserve(totalCount);
    
    for (uint32_t i = 0; i < totalCount; ++i) {
        CachedChunk cached;
        cached.cx = positions[i * 2];
        cached.cz = positions[i * 2 + 1];
        cached.handle = handles[i];
        cached.sectionMask = 0;  // 简化: 不查询sectionMask
        cached.isLoaded = (handles[i] != INVALID_HANDLE);
        chunkListBack_.chunks.push_back(cached);
    }
    
    chunkListBack_.minCx = request.minCx;
    chunkListBack_.minCz = request.minCz;
    chunkListBack_.maxCx = request.maxCx;
    chunkListBack_.maxCz = request.maxCz;
    chunkListBack_.updateTime = getCurrentTimeMs();
    chunkListBack_.updateId = chunkListUpdateId_.load() + 1;
    chunkListBack_.valid = true;
    
    // 交换缓冲区
    {
        std::lock_guard<std::mutex> lock(chunkListMutex_);
        std::swap(chunkListFront_, chunkListBack_);
    }
    chunkListUpdateId_.fetch_add(1);
}

void AsyncIpcService::processWorldStats() {
    if (!source_ || !source_->isConnected()) return;
    
    // 执行IPC调用
    WorldStats stats = source_->getWorldStats();
    
    // 填充 back buffer
    worldStatsBack_.stats = stats;
    worldStatsBack_.updateTime = getCurrentTimeMs();
    worldStatsBack_.updateId = worldStatsUpdateId_.load() + 1;
    worldStatsBack_.valid = true;
    
    // 交换缓冲区
    {
        std::lock_guard<std::mutex> lock(worldStatsMutex_);
        std::swap(worldStatsFront_, worldStatsBack_);
    }
    worldStatsUpdateId_.fetch_add(1);
}

void AsyncIpcService::processPoolStats() {
    if (!source_ || !source_->isConnected()) return;
    
    // 执行IPC调用
    std::vector<PoolStats> stats = source_->getPoolStats();
    
    // 填充 back buffer
    poolStatsBack_.stats = std::move(stats);
    poolStatsBack_.updateTime = getCurrentTimeMs();
    poolStatsBack_.updateId = poolStatsUpdateId_.load() + 1;
    poolStatsBack_.valid = true;
    
    // 交换缓冲区
    {
        std::lock_guard<std::mutex> lock(poolStatsMutex_);
        std::swap(poolStatsFront_, poolStatsBack_);
    }
    poolStatsUpdateId_.fetch_add(1);
}

uint64_t AsyncIpcService::getCurrentTimeMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}

} // namespace gui
} // namespace crust
