/**
 * IpcService 实现
 * 
 * 处理来自 GUI 的 IPC 请求（独立线程模式）
 */

#include "ipc/IpcService.h"
#include "ipc/ProcessRegistry.h"
#include "world/World.h"  // includes WorldManager
#include "world/WorldContext.h"
#include "memory/SectionPool.h"
#include "memory/SectionDataPool.h"
#include "memory/ChunkColumnPool.h"
#include "memory/SharedMemoryArena.h"
#include "memory/GlobalPools.h"
#include <cstring>
#include <vector>
#include <chrono>

namespace crust {
namespace ipc {

// ============================================================================
// 析构函数
// ============================================================================

IpcService::~IpcService() {
    stopService();
    shutdown();
}

// ============================================================================
// 生命周期
// ============================================================================

bool IpcService::initialize(const char* name) {
    bool success = ringBuffer_.createServer(name);
    if (success) {
        // 初始化 Watchdog
        watchdog_.attachServer(&ringBuffer_);
        
        // 设置 flags 标记服务端存活
        IpcHeader* hdr = ringBuffer_.getHeader();
        if (hdr) {
            hdr->flags = IPC_FLAG_SERVER_ALIVE;
            hdr->serverHeartbeat.store(0, std::memory_order_release);
        }
    }
    return success;
}

void IpcService::shutdown() {
    // 设置关闭标志
    IpcHeader* hdr = ringBuffer_.getHeader();
    if (hdr) {
        hdr->flags = IPC_FLAG_SHUTDOWN;
    }
    
    watchdog_.stopMonitoring();
    stopService();
    ringBuffer_.close();
}

// ============================================================================
// 线程服务控制
// ============================================================================

bool IpcService::startService() {
    if (serviceRunning_.load(std::memory_order_acquire)) {
        return true;  // 已在运行
    }
    
    if (!ringBuffer_.isInitialized()) {
        return false;  // IPC 未初始化
    }
    
    shouldStop_.store(false, std::memory_order_release);
    serviceRunning_.store(true, std::memory_order_release);
    
    // 启动 Watchdog 监控
    watchdog_.startMonitoring();
    
    serviceThread_ = std::thread(&IpcService::serviceLoop, this);
    return true;
}

void IpcService::stopService() {
    if (!serviceRunning_.load(std::memory_order_acquire)) {
        return;  // 未运行
    }
    
    // 停止 Watchdog
    watchdog_.stopMonitoring();
    
    shouldStop_.store(true, std::memory_order_release);
    
    if (serviceThread_.joinable()) {
        serviceThread_.join();
    }
    
    serviceRunning_.store(false, std::memory_order_release);
}

void IpcService::setActiveWorld(World* world) {
    std::lock_guard<std::mutex> lock(worldMutex_);
    activeWorld_ = world;
}

World* IpcService::getActiveWorld() const {
    std::lock_guard<std::mutex> lock(worldMutex_);
    return activeWorld_;
}

// ============================================================================
// 心跳更新
// ============================================================================

void IpcService::updateHeartbeat() {
    IpcHeader* hdr = ringBuffer_.getHeader();
    if (hdr) {
        hdr->serverHeartbeat.fetch_add(1, std::memory_order_release);
    }
    
    // 同时更新进程注册表的心跳
    GlobalPools::getInstance().getProcessRegistry().updateHeartbeat();
}

// ============================================================================
// 服务线程主循环
// ============================================================================

void IpcService::serviceLoop() {
    constexpr auto POLL_INTERVAL = std::chrono::milliseconds(5);  // 5ms 轮询间隔
    uint32_t loopCounter = 0;
    
    while (!shouldStop_.load(std::memory_order_acquire)) {
        // 处理一批请求
        uint32_t processed = processRequests(32);
        
        // 每 100 次循环更新一次心跳 (约 500ms)
        if (++loopCounter >= 100) {
            updateHeartbeat();
            loopCounter = 0;
        }
        
        // 如果没有请求，短暂休眠避免空转
        if (processed == 0) {
            std::this_thread::sleep_for(POLL_INTERVAL);
        }
    }
}

// ============================================================================
// 请求处理主循环
// ============================================================================

uint32_t IpcService::processRequests(uint32_t maxRequests) {
    if (!ringBuffer_.isInitialized()) return 0;
    
    uint32_t processed = 0;
    
    while (processed < maxRequests) {
        bool hadRequest = ringBuffer_.processRequest(
            [this](IpcOpcode opcode, uint32_t requestId, 
                          const uint8_t* payload, uint32_t payloadSize) {
                
                // 获取当前活动世界的快照
                World* world = getActiveWorld();
                
                switch (opcode) {
                    case IpcOpcode::PING:
                        handlePing(requestId);
                        break;
                    
                    case IpcOpcode::SET_ACTIVE_WORLD:
                        handleSetActiveWorld(requestId, payload, payloadSize);
                        break;
                        
                    case IpcOpcode::GET_WORLD_STATS:
                        handleGetWorldStats(world, requestId);
                        break;
                        
                    case IpcOpcode::GET_POOL_STATS:
                        handleGetPoolStats(requestId);
                        break;
                        
                    default:
                        // 未知操作码，返回错误
                        ringBuffer_.writeResponse(requestId, IpcStatus::INVALID_REQUEST, 
                                                   nullptr, 0);
                        break;
                }
            }
        );
        
        if (!hadRequest) break;
        ++processed;
    }
    
    return processed;
}

// ============================================================================
// PING 处理
// ============================================================================

void IpcService::handlePing(uint32_t requestId) {
    uint32_t pong = 0x504F4E47;  // "PONG"
    ringBuffer_.writeResponse(requestId, IpcStatus::OK, &pong, sizeof(pong));
}

// ============================================================================
// 设置活动世界
// ============================================================================

void IpcService::handleSetActiveWorld(uint32_t requestId,
                                       const uint8_t* payload, uint32_t payloadSize) {
    SetActiveWorldResponse resp{};
    
    if (payloadSize >= sizeof(SetActiveWorldRequest)) {
        SetActiveWorldRequest req;
        std::memcpy(&req, payload, sizeof(req));
        
        World* world = nullptr;
        if (req.worldId >= 0) {
            world = WorldManager::getInstance().getWorld(req.worldId);
        }
        
        setActiveWorld(world);
        resp.result = 1;
        resp.worldId = world ? world->getWorldId() : -1;
    } else {
        resp.result = 0;
        resp.worldId = -1;
    }
    
    ringBuffer_.writeResponse(requestId, IpcStatus::OK, &resp, sizeof(resp));
}

// ============================================================================
// 获取世界统计
// ============================================================================

void IpcService::handleGetWorldStats(World* world, uint32_t requestId) {
    // 简化的统计数据
    struct WorldStatsResponse {
        uint64_t loadedChunks;
        uint64_t loadedSections;
        uint64_t usedMemory;
        uint64_t totalPoolMemory;
        int32_t worldId;
        uint8_t isConnected;
        uint8_t padding[3];
    };
    
    WorldStatsResponse stats{};
    
    if (world) {
        stats.loadedSections = world->getSectionCount();
        stats.loadedChunks = stats.loadedSections / 24;  // 估算
        stats.worldId = world->getWorldId();
        stats.isConnected = 1;
        
        // 从 Per-World 共享内存获取内存使用情况
        auto& sharedArena = world->getContext().getSharedMemory();
        if (sharedArena.isInitialized()) {
            stats.usedMemory = sharedArena.getAllocatedSize();
            stats.totalPoolMemory = sharedArena.getTotalSize();
        }
    }
    
    ringBuffer_.writeResponse(requestId, IpcStatus::OK, &stats, sizeof(stats));
}

// ============================================================================
// 获取池统计
// ============================================================================

void IpcService::handleGetPoolStats(uint32_t requestId) {
    struct PoolStatsEntry {
        char name[32];
        uint64_t allocatedBytes;
        uint64_t usedBytes;
        uint32_t allocatedSlots;
        uint32_t usedSlots;
        uint32_t slotSize;
        uint32_t padding;
    };
    
    std::vector<PoolStatsEntry> entries;
    
    // 从 activeWorld_ 获取 per-world 池统计
    if (activeWorld_) {
        auto& ctx = activeWorld_->getContext();
        
        // Section Pool
        {
            auto stats = ctx.getSectionPool().getStats();
            PoolStatsEntry entry{};
            std::strncpy(entry.name, "SectionPool", sizeof(entry.name) - 1);
            entry.allocatedBytes = stats.memoryUsed;
            entry.usedBytes = stats.activeSlots * SectionPool::SLOT_SIZE;
            entry.allocatedSlots = static_cast<uint32_t>(stats.totalCapacity);
            entry.usedSlots = static_cast<uint32_t>(stats.activeSlots);
            entry.slotSize = SectionPool::SLOT_SIZE;
            entries.push_back(entry);
        }
        
        // SectionData Pool
        {
            auto stats = ctx.getSectionDataPool().getStats();
            PoolStatsEntry entry{};
            std::strncpy(entry.name, "SectionDataPool", sizeof(entry.name) - 1);
            entry.allocatedBytes = stats.memoryUsed;
            entry.usedBytes = stats.activeSlots * SectionDataPool::SLOT_SIZE;
            entry.allocatedSlots = static_cast<uint32_t>(stats.totalCapacity);
            entry.usedSlots = static_cast<uint32_t>(stats.activeSlots);
            entry.slotSize = SectionDataPool::SLOT_SIZE;
            entries.push_back(entry);
        }
        
        // ChunkColumn Pool
        {
            auto stats = ctx.getChunkColumnPool().getStats();
            PoolStatsEntry entry{};
            std::strncpy(entry.name, "ChunkColumnPool", sizeof(entry.name) - 1);
            entry.allocatedBytes = stats.memoryUsed;
            entry.usedBytes = stats.activeSlots * ChunkColumnLayout::SLOT_SIZE;
            entry.allocatedSlots = static_cast<uint32_t>(stats.totalCapacity);
            entry.usedSlots = static_cast<uint32_t>(stats.activeSlots);
            entry.slotSize = static_cast<uint32_t>(ChunkColumnLayout::SLOT_SIZE);
            entries.push_back(entry);
        }
    }
    
    // 构造响应: [count:4][PoolStatsEntry × count]
    std::vector<uint8_t> response(4 + entries.size() * sizeof(PoolStatsEntry));
    uint32_t count = static_cast<uint32_t>(entries.size());
    std::memcpy(response.data(), &count, 4);
    std::memcpy(response.data() + 4, entries.data(), entries.size() * sizeof(PoolStatsEntry));
    
    ringBuffer_.writeResponse(requestId, IpcStatus::OK,
                               response.data(), static_cast<uint32_t>(response.size()));
}

} // namespace ipc
} // namespace crust
