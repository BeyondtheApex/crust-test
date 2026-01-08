/**
 * IpcRingBuffer 实现
 */

#include "ipc/IpcRingBuffer.h"
#include <algorithm>
#include <thread>
#include <chrono>
#include <vector>

#ifdef _WIN32
// Windows 已在头文件包含
#else
#include <errno.h>
#endif

namespace crust {
namespace ipc {

// ============================================================================
// 析构
// ============================================================================

IpcRingBuffer::~IpcRingBuffer() {
    close();
}

// ============================================================================
// 服务端: 创建 IPC 通道
// ============================================================================

bool IpcRingBuffer::createServer(const char* name) {
    if (base_) return false;
    
#ifdef _WIN32
    hMapping_ = CreateFileMappingA(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(IPC_TOTAL_SIZE),
        name
    );
    
    if (!hMapping_) return false;
    
    base_ = MapViewOfFile(hMapping_, FILE_MAP_ALL_ACCESS, 0, 0, IPC_TOTAL_SIZE);
    if (!base_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
#else
    shmFd_ = shm_open(name, O_CREAT | O_RDWR, 0666);
    if (shmFd_ < 0) return false;
    
    if (ftruncate(shmFd_, static_cast<off_t>(IPC_TOTAL_SIZE)) < 0) {
        ::close(shmFd_);
        shm_unlink(name);
        shmFd_ = -1;
        return false;
    }
    
    base_ = mmap(nullptr, IPC_TOTAL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd_, 0);
    if (base_ == MAP_FAILED) {
        ::close(shmFd_);
        shm_unlink(name);
        shmFd_ = -1;
        base_ = nullptr;
        return false;
    }
#endif

    // 初始化 header
    IpcHeader* hdr = getHeader();
    std::memset(hdr, 0, sizeof(IpcHeader));
    
    hdr->magic = IPC_MAGIC;
    hdr->version = IPC_VERSION;
#ifdef _WIN32
    hdr->serverPid = GetCurrentProcessId();
#else
    hdr->serverPid = static_cast<uint32_t>(getpid());
#endif
    
    hdr->requestHead.store(0, std::memory_order_release);
    hdr->requestTail.store(0, std::memory_order_release);
    hdr->requestSize = IPC_REQUEST_RING_SIZE;
    
    hdr->responseHead.store(0, std::memory_order_release);
    hdr->responseTail.store(0, std::memory_order_release);
    hdr->responseSize = IPC_RESPONSE_RING_SIZE;
    
    hdr->totalRequests.store(0, std::memory_order_release);
    hdr->totalResponses.store(0, std::memory_order_release);
    
    totalSize_ = IPC_TOTAL_SIZE;
    isServer_ = true;
    
    return true;
}

// ============================================================================
// 客户端: 连接到 IPC 通道
// ============================================================================

bool IpcRingBuffer::connect(const char* name) {
    if (base_) return false;
    
#ifdef _WIN32
    hMapping_ = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!hMapping_) return false;
    
    base_ = MapViewOfFile(hMapping_, FILE_MAP_ALL_ACCESS, 0, 0, IPC_TOTAL_SIZE);
    if (!base_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
#else
    shmFd_ = shm_open(name, O_RDWR, 0666);
    if (shmFd_ < 0) return false;
    
    base_ = mmap(nullptr, IPC_TOTAL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd_, 0);
    if (base_ == MAP_FAILED) {
        ::close(shmFd_);
        shmFd_ = -1;
        base_ = nullptr;
        return false;
    }
#endif

    // 验证 magic
    IpcHeader* hdr = getHeader();
    if (hdr->magic != IPC_MAGIC) {
        close();
        return false;
    }
    
    totalSize_ = IPC_TOTAL_SIZE;
    isServer_ = false;
    
    return true;
}

// ============================================================================
// 关闭
// ============================================================================

void IpcRingBuffer::close() {
#ifdef _WIN32
    if (base_) {
        UnmapViewOfFile(base_);
        base_ = nullptr;
    }
    if (hMapping_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
    }
#else
    if (base_ && base_ != MAP_FAILED) {
        munmap(base_, totalSize_);
        base_ = nullptr;
    }
    if (shmFd_ >= 0) {
        ::close(shmFd_);
        shmFd_ = -1;
    }
#endif
    totalSize_ = 0;
    isServer_ = false;
}

// ============================================================================
// RingBuffer 辅助函数
// ============================================================================

uint32_t IpcRingBuffer::ringAvailable(std::atomic<uint32_t>& head, 
                                       std::atomic<uint32_t>& tail,
                                       uint32_t ringSize) const {
    uint32_t h = head.load(std::memory_order_acquire);
    uint32_t t = tail.load(std::memory_order_acquire);
    
    if (h >= t) {
        return ringSize - (h - t) - 1;  // 保留一个空位区分满/空
    } else {
        return t - h - 1;
    }
}

bool IpcRingBuffer::ringWrite(std::atomic<uint32_t>& head, 
                               std::atomic<uint32_t>& tail,
                               uint8_t* ring, uint32_t ringSize,
                               const void* data, uint32_t size) {
    if (ringAvailable(head, tail, ringSize) < size) {
        return false;  // 空间不足
    }
    
    uint32_t h = head.load(std::memory_order_acquire);
    const uint8_t* src = static_cast<const uint8_t*>(data);
    
    // 写入数据 (处理环绕)
    for (uint32_t i = 0; i < size; ++i) {
        ring[(h + i) % ringSize] = src[i];
    }
    
    // 更新 head
    head.store((h + size) % ringSize, std::memory_order_release);
    return true;
}

uint32_t IpcRingBuffer::ringRead(std::atomic<uint32_t>& head,
                                  std::atomic<uint32_t>& tail,
                                  uint8_t* ring, uint32_t ringSize,
                                  void* outData, uint32_t maxSize) {
    uint32_t h = head.load(std::memory_order_acquire);
    uint32_t t = tail.load(std::memory_order_acquire);
    
    if (t == h) return 0;  // 无数据
    
    // 计算可读大小
    uint32_t available;
    if (h >= t) {
        available = h - t;
    } else {
        available = ringSize - t + h;
    }
    
    uint32_t readSize = (std::min)(available, maxSize);
    uint8_t* dst = static_cast<uint8_t*>(outData);
    
    // 读取数据
    for (uint32_t i = 0; i < readSize; ++i) {
        dst[i] = ring[(t + i) % ringSize];
    }
    
    // 更新 tail
    tail.store((t + readSize) % ringSize, std::memory_order_release);
    return readSize;
}

// ============================================================================
// 客户端: 发送请求
// ============================================================================

uint32_t IpcRingBuffer::sendRequest(IpcOpcode opcode, const void* payload, uint32_t payloadSize) {
    if (isServer_ || !base_) return 0;
    
    IpcHeader* hdr = getHeader();
    
    // 构造请求
    IpcRequestHeader reqHdr;
    reqHdr.opcode = static_cast<uint32_t>(opcode);
    reqHdr.requestId = nextRequestId_.fetch_add(1, std::memory_order_relaxed);
    reqHdr.payloadSize = payloadSize;
    reqHdr.reserved = 0;
    
    // 计算总大小
    uint32_t totalSize = sizeof(reqHdr) + payloadSize;
    
    // 检查空间
    if (ringAvailable(hdr->requestHead, hdr->requestTail, IPC_REQUEST_RING_SIZE) < totalSize) {
        return 0;  // 空间不足
    }
    
    // 写入请求头
    uint8_t* ring = getRequestRing();
    uint32_t h = hdr->requestHead.load(std::memory_order_acquire);
    
    const uint8_t* hdrBytes = reinterpret_cast<const uint8_t*>(&reqHdr);
    for (size_t i = 0; i < sizeof(reqHdr); ++i) {
        ring[(h + i) % IPC_REQUEST_RING_SIZE] = hdrBytes[i];
    }
    h = (h + sizeof(reqHdr)) % IPC_REQUEST_RING_SIZE;
    
    // 写入负载
    const uint8_t* payloadBytes = static_cast<const uint8_t*>(payload);
    for (uint32_t i = 0; i < payloadSize; ++i) {
        ring[(h + i) % IPC_REQUEST_RING_SIZE] = payloadBytes[i];
    }
    h = (h + payloadSize) % IPC_REQUEST_RING_SIZE;
    
    // 更新 head
    hdr->requestHead.store(h, std::memory_order_release);
    
    return reqHdr.requestId;
}

// ============================================================================
// 客户端: 等待响应
// ============================================================================

uint32_t IpcRingBuffer::waitResponse(uint32_t requestId, IpcStatus* outStatus,
                                      void* outPayload, uint32_t maxPayloadSize,
                                      uint32_t timeoutMs) {
    if (isServer_ || !base_) return 0;
    
    IpcHeader* hdr = getHeader();
    uint8_t* ring = getResponseRing();
    
    auto startTime = std::chrono::steady_clock::now();
    
    while (true) {
        uint32_t t = hdr->responseTail.load(std::memory_order_acquire);
        uint32_t h = hdr->responseHead.load(std::memory_order_acquire);
        
        if (t != h) {
            // 读取响应头
            IpcResponseHeader respHdr;
            uint32_t readPos = t;
            
            for (size_t i = 0; i < sizeof(respHdr); ++i) {
                reinterpret_cast<uint8_t*>(&respHdr)[i] = ring[readPos % IPC_RESPONSE_RING_SIZE];
                ++readPos;
            }
            
            // 检查是否是我们的响应
            if (respHdr.requestId == requestId) {
                if (outStatus) {
                    *outStatus = static_cast<IpcStatus>(respHdr.status);
                }
                
                // 读取负载
                uint32_t copySize = (std::min)(respHdr.payloadSize, maxPayloadSize);
                uint8_t* dst = static_cast<uint8_t*>(outPayload);
                
                for (uint32_t i = 0; i < copySize; ++i) {
                    dst[i] = ring[readPos % IPC_RESPONSE_RING_SIZE];
                    ++readPos;
                }
                
                // 跳过剩余负载
                readPos += (respHdr.payloadSize - copySize);
                
                // 更新 tail
                hdr->responseTail.store(readPos % IPC_RESPONSE_RING_SIZE, std::memory_order_release);
                
                return copySize;
            }
            
            // 不是我们的响应，跳过
            readPos += respHdr.payloadSize;
            hdr->responseTail.store(readPos % IPC_RESPONSE_RING_SIZE, std::memory_order_release);
        }
        
        // 检查超时
        auto elapsed = std::chrono::steady_clock::now() - startTime;
        if (std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() >= timeoutMs) {
            if (outStatus) *outStatus = IpcStatus::TIMEOUT;
            return 0;
        }
        
        // 短暂自旋
        std::this_thread::yield();
    }
}

// ============================================================================
// 服务端: 写入响应
// ============================================================================

bool IpcRingBuffer::writeResponse(uint32_t requestId, IpcStatus status,
                                   const void* payload, uint32_t payloadSize) {
    if (!isServer_ || !base_) return false;
    
    IpcHeader* hdr = getHeader();
    
    // 构造响应头
    IpcResponseHeader respHdr;
    respHdr.requestId = requestId;
    respHdr.status = static_cast<uint32_t>(status);
    respHdr.payloadSize = payloadSize;
    respHdr.reserved = 0;
    
    uint32_t totalSize = sizeof(respHdr) + payloadSize;
    
    // 检查空间
    if (ringAvailable(hdr->responseHead, hdr->responseTail, IPC_RESPONSE_RING_SIZE) < totalSize) {
        return false;
    }
    
    // 写入
    uint8_t* ring = getResponseRing();
    uint32_t h = hdr->responseHead.load(std::memory_order_acquire);
    
    const uint8_t* hdrBytes = reinterpret_cast<const uint8_t*>(&respHdr);
    for (size_t i = 0; i < sizeof(respHdr); ++i) {
        ring[(h + i) % IPC_RESPONSE_RING_SIZE] = hdrBytes[i];
    }
    h = (h + sizeof(respHdr)) % IPC_RESPONSE_RING_SIZE;
    
    const uint8_t* payloadBytes = static_cast<const uint8_t*>(payload);
    for (uint32_t i = 0; i < payloadSize; ++i) {
        ring[(h + i) % IPC_RESPONSE_RING_SIZE] = payloadBytes[i];
    }
    h = (h + payloadSize) % IPC_RESPONSE_RING_SIZE;
    
    hdr->responseHead.store(h, std::memory_order_release);
    hdr->totalResponses.fetch_add(1, std::memory_order_relaxed);
    
    return true;
}

// ============================================================================
// 客户端: 批量查询 Chunk
// ============================================================================

bool IpcRingBuffer::queryChunks(const int32_t* positions, uint32_t count, uint8_t* outResults) {
    if (!base_ || isServer_ || count == 0) return false;
    
    // 构造请求负载: [count:4][cx0:4][cz0:4]...
    std::vector<uint8_t> payload(4 + count * 8);
    std::memcpy(payload.data(), &count, 4);
    std::memcpy(payload.data() + 4, positions, count * 8);
    
    // 发送请求
    uint32_t reqId = sendRequest(IpcOpcode::QUERY_CHUNKS, payload.data(), 
                                  static_cast<uint32_t>(payload.size()));
    if (reqId == 0) return false;
    
    // 等待响应
    std::vector<uint8_t> respPayload(4 + count);
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, respPayload.data(), 
                                      static_cast<uint32_t>(respPayload.size()));
    
    if (status != IpcStatus::OK || respSize < 4) {
        return false;
    }
    
    // 解析响应
    uint32_t respCount;
    std::memcpy(&respCount, respPayload.data(), 4);
    
    uint32_t copyCount = (std::min)(respCount, count);
    std::memcpy(outResults, respPayload.data() + 4, copyCount);
    
    return true;
}

// ============================================================================
// 客户端: 批量查询 Chunk 句柄
// ============================================================================

bool IpcRingBuffer::queryChunkHandles(const int32_t* positions, uint32_t count, uint32_t* outHandles) {
    if (!base_ || isServer_ || count == 0) return false;
    
    // 限制单次查询数量，避免内存溢出
    constexpr uint32_t MAX_QUERY = 4096;  // 64x64
    if (count > MAX_QUERY) {
        count = MAX_QUERY;
    }
    
    // 构造请求负载: [count:4][cx0:4][cz0:4]...
    std::vector<uint8_t> payload(4 + count * 8);
    std::memcpy(payload.data(), &count, 4);
    std::memcpy(payload.data() + 4, positions, count * 8);
    
    // 发送请求
    uint32_t reqId = sendRequest(IpcOpcode::QUERY_CHUNK_HANDLES, payload.data(), 
                                  static_cast<uint32_t>(payload.size()));
    if (reqId == 0) {
        // 填充无效句柄
        for (uint32_t i = 0; i < count; ++i) {
            outHandles[i] = 0xFFFFFFFF;
        }
        return false;
    }
    
    // 等待响应: [count:4][handle0:4][handle1:4]...
    std::vector<uint8_t> respPayload(4 + count * 4);
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, respPayload.data(), 
                                      static_cast<uint32_t>(respPayload.size()));
    
    if (status != IpcStatus::OK || respSize < 4) {
        // 填充无效句柄
        for (uint32_t i = 0; i < count; ++i) {
            outHandles[i] = 0xFFFFFFFF;
        }
        return false;
    }
    
    // 解析响应
    uint32_t respCount;
    std::memcpy(&respCount, respPayload.data(), 4);
    
    uint32_t copyCount = (std::min)(respCount, count);
    std::memcpy(outHandles, respPayload.data() + 4, copyCount * sizeof(uint32_t));
    
    // 填充剩余为无效句柄
    for (uint32_t i = copyCount; i < count; ++i) {
        outHandles[i] = 0xFFFFFFFF;
    }
    
    return true;
}

// ============================================================================
// 客户端: 设置活动世界
// ============================================================================

int32_t IpcRingBuffer::setActiveWorld(int32_t worldId) {
    if (!base_ || isServer_) return -1;
    
    // 构造请求
    SetActiveWorldRequest req;
    req.worldId = worldId;
    
    uint32_t reqId = sendRequest(IpcOpcode::SET_ACTIVE_WORLD, &req, sizeof(req));
    if (reqId == 0) return -1;
    
    // 等待响应
    SetActiveWorldResponse resp{};
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, &resp, sizeof(resp), 1000);
    
    if (status != IpcStatus::OK || respSize < sizeof(resp)) {
        return -1;
    }
    
    return resp.worldId;
}

// ============================================================================
// 客户端: 获取范围内已加载区块
// ============================================================================

uint32_t IpcRingBuffer::listLoadedChunksInRange(int32_t minCx, int32_t minCz,
                                                  int32_t maxCx, int32_t maxCz,
                                                  IpcChunkInfo* outChunks, uint32_t maxCount) {
    if (!base_ || isServer_) return 0;
    
    // 构造请求
    ListChunksRangeRequest req;
    req.minCx = minCx;
    req.minCz = minCz;
    req.maxCx = maxCx;
    req.maxCz = maxCz;
    
    uint32_t reqId = sendRequest(IpcOpcode::LIST_LOADED_CHUNKS_RANGE, 
                                  &req, sizeof(req));
    if (reqId == 0) return 0;
    
    // 等待响应: [count:4][IpcChunkInfo × count]
    // 限制最大返回 4096 个区块
    constexpr uint32_t MAX_CHUNKS = 4096;
    uint32_t actualMax = (std::min)(maxCount, MAX_CHUNKS);
    std::vector<uint8_t> respPayload(4 + actualMax * sizeof(IpcChunkInfo));
    
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, respPayload.data(),
                                      static_cast<uint32_t>(respPayload.size()), 2000);
    
    if (status != IpcStatus::OK || respSize < 4) {
        return 0;
    }
    
    // 解析响应
    uint32_t respCount;
    std::memcpy(&respCount, respPayload.data(), 4);
    
    uint32_t copyCount = (std::min)({respCount, maxCount, 
                                     (respSize - 4) / static_cast<uint32_t>(sizeof(IpcChunkInfo))});
    std::memcpy(outChunks, respPayload.data() + 4, copyCount * sizeof(IpcChunkInfo));
    
    return copyCount;
}

// ============================================================================
// 客户端: 获取世界统计信息
// ============================================================================

bool IpcRingBuffer::getWorldStats(IpcWorldStats* outStats) {
    if (!base_ || isServer_ || !outStats) return false;
    
    // 发送空请求
    uint32_t reqId = sendRequest(IpcOpcode::GET_WORLD_STATS, nullptr, 0);
    if (reqId == 0) return false;
    
    // 等待响应
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, outStats, sizeof(IpcWorldStats), 1000);
    
    return (status == IpcStatus::OK && respSize >= sizeof(IpcWorldStats));
}

// ============================================================================
// 客户端: 获取内存池统计信息
// ============================================================================

uint32_t IpcRingBuffer::getPoolStats(IpcPoolStatsEntry* outEntries, uint32_t maxCount) {
    if (!base_ || isServer_ || !outEntries || maxCount == 0) return 0;
    
    // 发送空请求
    uint32_t reqId = sendRequest(IpcOpcode::GET_POOL_STATS, nullptr, 0);
    if (reqId == 0) return 0;
    
    // 等待响应: [count:4][IpcPoolStatsEntry × count]
    std::vector<uint8_t> respPayload(4 + maxCount * sizeof(IpcPoolStatsEntry));
    
    IpcStatus status;
    uint32_t respSize = waitResponse(reqId, &status, respPayload.data(),
                                      static_cast<uint32_t>(respPayload.size()), 1000);
    
    if (status != IpcStatus::OK || respSize < 4) {
        return 0;
    }
    
    // 解析响应
    uint32_t respCount;
    std::memcpy(&respCount, respPayload.data(), 4);
    
    uint32_t copyCount = (std::min)({respCount, maxCount,
                                     (respSize - 4) / static_cast<uint32_t>(sizeof(IpcPoolStatsEntry))});
    std::memcpy(outEntries, respPayload.data() + 4, copyCount * sizeof(IpcPoolStatsEntry));
    
    return copyCount;
}

} // namespace ipc
} // namespace crust