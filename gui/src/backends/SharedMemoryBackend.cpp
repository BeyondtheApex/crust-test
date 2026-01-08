/**
 * SharedMemoryBackend 实现
 * 
 * 直接访问主进程共享内存 (只读) + IPC 查询
 */

#include "SharedMemoryBackend.h"
#include <memory/SharedMemoryArena.h>  // SharedArenaHeader, PoolArenaInfo
#include <BlockStateRegistry.h>  // SharedBlockRegistry
#include <ipc/IpcRingBuffer.h>   // IPC 通信
#include <ipc/IpcWatchdog.h>     // IPC 健康监控
#include <cstring>
#include <vector>

namespace crust {
namespace gui {

// IPC RingBuffer 实例 (用于查询)
static ipc::IpcRingBuffer g_ipcClient;

// IPC Watchdog 实例 (用于健康监控)
static ipc::IpcWatchdog g_ipcWatchdog;

// ============================================================================
// 句柄常量 (与 FixedObjectPool 保持一致)
// ============================================================================

namespace {

// 句柄编码: [shard:4 | arenaIndex:12 | slotIndex:16]
constexpr uint32_t SLOT_BITS = 16;
constexpr uint32_t ARENA_BITS = 12;
constexpr uint32_t SHARD_BITS = 4;

constexpr uint32_t SLOT_MASK = (1u << SLOT_BITS) - 1;     // 0xFFFF
constexpr uint32_t ARENA_MASK = (1u << ARENA_BITS) - 1;   // 0xFFF
constexpr uint32_t SHARD_MASK = (1u << SHARD_BITS) - 1;   // 0xF

inline void decodeHandle(uint32_t handle, uint32_t& shard, uint32_t& arenaIdx, uint32_t& slotIdx) {
    shard = (handle >> 28) & SHARD_MASK;
    arenaIdx = (handle >> SLOT_BITS) & ARENA_MASK;
    slotIdx = handle & SLOT_MASK;
}

} // anonymous namespace

// ============================================================================
// 构造/析构
// ============================================================================

SharedMemoryBackend::SharedMemoryBackend() = default;

SharedMemoryBackend::~SharedMemoryBackend() {
    disconnect();
}

// ============================================================================
// 连接管理
// ============================================================================

bool SharedMemoryBackend::connect() {
    if (connected_) return true;
    
#ifdef _WIN32
    // 1. 打开 World Memory Arena
    hWorldMemory_ = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\crust_world_memory");
    if (!hWorldMemory_) {
        return false;  // 主进程未启动
    }
    
    // 先映射 header 获取总大小
    void* headerView = MapViewOfFile(hWorldMemory_, FILE_MAP_READ, 0, 0, 
                                      memory::SHARED_ARENA_HEADER_SIZE);
    if (!headerView) {
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    auto* header = static_cast<const memory::SharedArenaHeader*>(headerView);
    
    // 验证 magic 和 version
    if (header->magic != memory::SHARED_ARENA_MAGIC || 
        header->version != memory::SHARED_ARENA_VERSION) {
        UnmapViewOfFile(headerView);
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    worldMemorySize_ = header->totalSize;
    UnmapViewOfFile(headerView);
    
    // 重新映射完整区域
    worldMemoryBase_ = MapViewOfFile(hWorldMemory_, FILE_MAP_READ, 0, 0, worldMemorySize_);
    if (!worldMemoryBase_) {
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    // 2. 打开 Block Registry (可选 - 可能还不存在)
    hBlockRegistry_ = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\crust_block_registry");
    if (hBlockRegistry_) {
        // BlockRegistry 大小是固定的
        blockRegistrySize_ = sizeof(SharedBlockRegistry);
        blockRegistryBase_ = MapViewOfFile(hBlockRegistry_, FILE_MAP_READ, 0, 0, blockRegistrySize_);
        if (!blockRegistryBase_) {
            CloseHandle(hBlockRegistry_);
            hBlockRegistry_ = nullptr;
        }
    }
    
    // 3. 连接 IPC 通道 (用于查询)
    if (!g_ipcClient.isInitialized()) {
        g_ipcClient.connect(IPC_NAME);
    }
    
    // 4. 初始化 Watchdog 并开始监控
    if (g_ipcClient.isInitialized()) {
        g_ipcWatchdog.attachClient(&g_ipcClient, IPC_NAME);
        
        // 配置 Watchdog
        ipc::IpcWatchdogConfig config;
        config.heartbeatIntervalMs = 1000;       // 1秒检测一次
        config.heartbeatTimeoutMs = 5000;        // 5秒无响应视为超时
        config.maxConsecutiveFailures = 3;       // 连续3次失败触发恢复
        config.autoSoftReset = true;             // 自动软重启
        config.autoReconnect = true;             // 自动重连
        config.reconnectDelayMs = 1000;          // 重连延迟1秒
        config.maxReconnectAttempts = 10;        // 最多尝试10次
        g_ipcWatchdog.setConfig(config);
        
        g_ipcWatchdog.startMonitoring();
    }
    
    connected_ = true;
    return true;
#else
    // Linux/POSIX 实现暂时不支持
    return false;
#endif
}

void SharedMemoryBackend::disconnect() {
    if (!connected_) return;
    
    // 停止 Watchdog 监控
    g_ipcWatchdog.stopMonitoring();
    
#ifdef _WIN32
    // 注意: 不关闭 IPC 通道 (g_ipcClient)，因为 AsyncIpcService 可能还在使用
    // IPC 通道会在程序退出时自动清理
    // 只关闭共享内存映射
    
    if (blockRegistryBase_) {
        UnmapViewOfFile(blockRegistryBase_);
        blockRegistryBase_ = nullptr;
    }
    if (hBlockRegistry_) {
        CloseHandle(hBlockRegistry_);
        hBlockRegistry_ = nullptr;
    }
    
    if (worldMemoryBase_) {
        UnmapViewOfFile(worldMemoryBase_);
        worldMemoryBase_ = nullptr;
    }
    if (hWorldMemory_) {
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
    }
#endif
    
    connected_ = false;
    connectedInstanceName_.clear();
}

bool SharedMemoryBackend::connectToInstance(const char* instanceName) {
    // 先断开现有连接
    disconnect();
    
    if (!instanceName || instanceName[0] == '\0') {
        return false;
    }
    
#ifdef _WIN32
    // 当前设计：所有世界使用同一个全局共享内存 "Local\\crust_world_memory"
    // SharedRegistry 注册的 instanceName 格式: "Local\\crust_world_<worldId>"
    // 但实际共享内存是固定的 "Local\\crust_world_memory"
    
    // 使用固定的共享内存名称
    static constexpr wchar_t WORLD_MEMORY_NAME_W[] = L"Local\\crust_world_memory";
    static constexpr wchar_t BLOCK_REGISTRY_NAME_W[] = L"Local\\crust_block_registry";
    static constexpr wchar_t IPC_NAME_W[] = L"Local\\crust_ipc";
    
    // 1. 打开 World Memory Arena
    hWorldMemory_ = OpenFileMappingW(FILE_MAP_READ, FALSE, WORLD_MEMORY_NAME_W);
    if (!hWorldMemory_) {
        return false;  // 共享内存不存在
    }
    
    // 先映射 header 获取总大小
    void* headerView = MapViewOfFile(hWorldMemory_, FILE_MAP_READ, 0, 0, 
                                      memory::SHARED_ARENA_HEADER_SIZE);
    if (!headerView) {
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    auto* header = static_cast<const memory::SharedArenaHeader*>(headerView);
    
    // 验证 magic 和 version
    if (header->magic != memory::SHARED_ARENA_MAGIC || 
        header->version != memory::SHARED_ARENA_VERSION) {
        UnmapViewOfFile(headerView);
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    worldMemorySize_ = header->totalSize;
    UnmapViewOfFile(headerView);
    
    // 重新映射完整区域
    worldMemoryBase_ = MapViewOfFile(hWorldMemory_, FILE_MAP_READ, 0, 0, worldMemorySize_);
    if (!worldMemoryBase_) {
        CloseHandle(hWorldMemory_);
        hWorldMemory_ = nullptr;
        return false;
    }
    
    // 2. 打开 Block Registry (可选)
    hBlockRegistry_ = OpenFileMappingW(FILE_MAP_READ, FALSE, BLOCK_REGISTRY_NAME_W);
    if (hBlockRegistry_) {
        blockRegistrySize_ = sizeof(SharedBlockRegistry);
        blockRegistryBase_ = MapViewOfFile(hBlockRegistry_, FILE_MAP_READ, 0, 0, blockRegistrySize_);
        if (!blockRegistryBase_) {
            CloseHandle(hBlockRegistry_);
            hBlockRegistry_ = nullptr;
        }
    }
    
    // 3. 连接 IPC 通道
    if (!g_ipcClient.isInitialized()) {
        g_ipcClient.connect("Local\\crust_ipc");
    }
    
    connected_ = true;
    connectedInstanceName_ = instanceName;
    return true;
#else
    // Linux/POSIX 实现暂时不支持
    return false;
#endif
}

int32_t SharedMemoryBackend::setActiveWorld(int32_t worldId) {
    if (!connected_ || !g_ipcClient.isInitialized()) {
        return -1;
    }
    return g_ipcClient.setActiveWorld(worldId);
}

bool SharedMemoryBackend::isConnected() const {
    return connected_;
}

// ============================================================================
// IPC 查询方法 (需要额外 IPC 通道实现)
// ============================================================================

WorldStats SharedMemoryBackend::getWorldStats() {
    WorldStats stats{};
    
    if (!connected_ || !worldMemoryBase_) {
        stats.isConnected = false;
        return stats;
    }
    
    // 首先尝试通过 IPC 获取完整统计
    if (g_ipcClient.isInitialized()) {
        ipc::IpcWorldStats ipcStats{};
        if (g_ipcClient.getWorldStats(&ipcStats)) {
            stats.loadedChunks = static_cast<uint32_t>(ipcStats.loadedChunks);
            stats.loadedSections = static_cast<uint32_t>(ipcStats.loadedSections);
            stats.usedMemory = ipcStats.usedMemory;
            stats.totalPoolMemory = ipcStats.totalPoolMemory;
            stats.worldId = ipcStats.worldId;
            stats.isConnected = ipcStats.isConnected != 0;
            return stats;
        }
    }
    
    // IPC 失败时，回退到从 SharedArenaHeader 读取基本统计
    auto* header = static_cast<const memory::SharedArenaHeader*>(worldMemoryBase_);
    
    stats.usedMemory = header->allocatedOffset.load(std::memory_order_relaxed);
    stats.totalPoolMemory = header->totalSize;
    stats.isConnected = true;
    
    // loadedChunks 和 loadedSections 无法从共享内存直接获取
    stats.loadedChunks = 0;
    stats.loadedSections = 0;
    stats.worldId = 0;
    
    return stats;
}

void SharedMemoryBackend::queryChunkHandles(const int32_t* positions, uint32_t count,
                                             uint32_t* outHandles) {
    if (!connected_ || !g_ipcClient.isInitialized()) {
        for (uint32_t i = 0; i < count; ++i) {
            outHandles[i] = INVALID_HANDLE;
        }
        return;
    }
    
    // 使用 IPC 批量查询
    g_ipcClient.queryChunkHandles(positions, count, outHandles);
}

std::vector<ChunkInfo> SharedMemoryBackend::getLoadedChunks(int32_t minCx, int32_t minCz,
                                                             int32_t maxCx, int32_t maxCz) {
    std::vector<ChunkInfo> result;
    
    if (!connected_ || !g_ipcClient.isInitialized()) {
        return result;
    }
    
    // 使用 IPC 查询范围内的区块
    constexpr uint32_t MAX_CHUNKS = 4096;
    std::vector<ipc::IpcChunkInfo> ipcChunks(MAX_CHUNKS);
    
    uint32_t count = g_ipcClient.listLoadedChunksInRange(
        minCx, minCz, maxCx, maxCz,
        ipcChunks.data(), MAX_CHUNKS);
    
    // 转换格式
    result.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        ChunkInfo info{};
        info.cx = ipcChunks[i].cx;
        info.cz = ipcChunks[i].cz;
        info.handle = ipcChunks[i].handle;
        info.sectionMask = ipcChunks[i].sectionMask;
        info.isLoaded = (ipcChunks[i].handle != INVALID_HANDLE);
        result.push_back(info);
    }
    
    return result;;
}

std::vector<PoolStats> SharedMemoryBackend::getPoolStats() {
    std::vector<PoolStats> result;
    
    if (!connected_) return result;
    
    // 首先尝试通过 IPC 获取精确统计
    if (g_ipcClient.isInitialized()) {
        constexpr uint32_t MAX_POOLS = 8;
        ipc::IpcPoolStatsEntry ipcEntries[MAX_POOLS];
        
        uint32_t count = g_ipcClient.getPoolStats(ipcEntries, MAX_POOLS);
        if (count > 0) {
            result.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                PoolStats stats{};
                // 使用静态字符串避免悬垂指针
                static const char* poolNames[MAX_POOLS] = {
                    "SectionPool", "ChunkColumnPool", "SectionDataPool",
                    "Pool4", "Pool5", "Pool6", "Pool7", "Pool8"
                };
                stats.name = poolNames[i < MAX_POOLS ? i : 0];
                stats.allocatedBytes = ipcEntries[i].allocatedBytes;
                stats.usedBytes = ipcEntries[i].usedBytes;
                stats.allocatedSlots = ipcEntries[i].allocatedSlots;
                stats.usedSlots = ipcEntries[i].usedSlots;
                stats.slotSize = ipcEntries[i].slotSize;
                result.push_back(stats);
            }
            return result;
        }
    }
    
    // IPC 失败时，回退到从共享内存头读取
    if (!worldMemoryBase_) return result;
    
    auto* header = static_cast<const memory::SharedArenaHeader*>(worldMemoryBase_);
    uint32_t arenaCount = header->arenaCount.load(std::memory_order_relaxed);
    
    // 按池类型汇总统计
    // poolId: 0=Section, 1=ChunkColumn, 2=SectionData
    static const char* poolNames[] = {"SectionPool", "ChunkColumnPool", "SectionDataPool"};
    uint64_t poolUsedBytes[3] = {0, 0, 0};
    uint32_t poolArenaCount[3] = {0, 0, 0};
    
    for (uint32_t i = 0; i < arenaCount && i < memory::MAX_POOL_ARENAS; ++i) {
        const auto& info = header->arenas[i];
        if (info.poolId < 3) {
            poolUsedBytes[info.poolId] += info.size;
            poolArenaCount[info.poolId]++;
        }
    }
    
    for (uint32_t p = 0; p < 3; ++p) {
        if (poolArenaCount[p] > 0) {
            PoolStats stats{};
            stats.name = poolNames[p];
            stats.allocatedBytes = poolUsedBytes[p];
            stats.usedBytes = poolUsedBytes[p];  // 无法精确知道实际使用量
            stats.allocatedSlots = 0;  // 需要更多信息
            stats.usedSlots = 0;
            stats.slotSize = (p < 3 && poolArenaCount[p] > 0) 
                            ? header->arenas[0].slotSize : 0;
            result.push_back(stats);
        }
    }
    
    return result;
}

// ============================================================================
// 共享内存直接访问 (核心功能)
// ============================================================================

const SharedBlockRegistry* SharedMemoryBackend::getBlockRegistry() {
    return static_cast<const SharedBlockRegistry*>(blockRegistryBase_);
}

const ChunkColumn* SharedMemoryBackend::getChunkColumn(uint32_t handle) {
    void* ptr = handleToPtr(handle, static_cast<uint32_t>(memory::SharedPoolId::CHUNK_COLUMN_POOL));
    return static_cast<const ChunkColumn*>(ptr);
}

const Section* SharedMemoryBackend::getSection(uint32_t handle) {
    void* ptr = handleToPtr(handle, static_cast<uint32_t>(memory::SharedPoolId::SECTION_POOL));
    return static_cast<const Section*>(ptr);
}

const SectionData* SharedMemoryBackend::getSectionData(uint32_t handle) {
    void* ptr = handleToPtr(handle, static_cast<uint32_t>(memory::SharedPoolId::SECTION_DATA_POOL));
    return static_cast<const SectionData*>(ptr);
}

// ============================================================================
// 原始数据访问
// ============================================================================

uint32_t SharedMemoryBackend::readRawMemory(uint64_t offset, uint32_t size, void* outBuffer) {
    if (!connected_ || !worldMemoryBase_) return 0;
    
    // 边界检查
    if (offset + size > worldMemorySize_) {
        if (offset >= worldMemorySize_) return 0;
        size = static_cast<uint32_t>(worldMemorySize_ - offset);
    }
    
    std::memcpy(outBuffer, static_cast<const char*>(worldMemoryBase_) + offset, size);
    return size;
}

// ============================================================================
// 句柄解析辅助
// ============================================================================

void* SharedMemoryBackend::handleToPtr(uint32_t handle, uint32_t poolId) const {
    if (handle == INVALID_HANDLE || !connected_ || !worldMemoryBase_) {
        return nullptr;
    }
    
    auto* header = static_cast<const memory::SharedArenaHeader*>(worldMemoryBase_);
    
    // 解码句柄: [shard:4 | arenaIndex:12 | slotIndex:16]
    uint32_t shard, arenaIdx, slotIdx;
    decodeHandle(handle, shard, arenaIdx, slotIdx);
    
    // 在共享内存中，shard 信息被扁平化到全局 arena 索引
    // 需要根据 poolId 找到对应的 arena
    // 
    // 约定: arenaIdx 是该池在 arenas[] 中的相对索引
    // 我们需要遍历找到第 arenaIdx 个匹配 poolId 的 arena
    
    uint32_t arenaCount = header->arenaCount.load(std::memory_order_relaxed);
    uint32_t foundCount = 0;
    
    for (uint32_t i = 0; i < arenaCount && i < memory::MAX_POOL_ARENAS; ++i) {
        if (header->arenas[i].poolId == poolId) {
            // 检查 shard 是否匹配（如果使用 shard）
            // 简单实现：假设 shard 已编码在全局 arenaIdx 中
            if (foundCount == arenaIdx) {
                // 找到了目标 arena
                const auto& info = header->arenas[i];
                uint32_t slotSize = info.slotSize;
                uint64_t offset = info.offset;
                
                // 验证 slotIdx 有效
                uint32_t maxSlots = info.size / slotSize;
                if (slotIdx >= maxSlots) {
                    return nullptr;
                }
                
                // 计算最终指针
                return static_cast<char*>(worldMemoryBase_) + offset + (slotIdx * slotSize);
            }
            foundCount++;
        }
    }
    
    return nullptr;
}

// ============================================================================
// Watchdog 接口实现
// ============================================================================

ipc::IpcWatchdog& SharedMemoryBackend::getWatchdog() {
    return g_ipcWatchdog;
}

bool SharedMemoryBackend::isIpcHealthy() const {
    return g_ipcWatchdog.isHealthy();
}

ipc::IpcHealthStatus SharedMemoryBackend::getIpcHealthStatus() const {
    return g_ipcWatchdog.getStatus();
}

bool SharedMemoryBackend::tryRecoverIpc() {
    auto status = g_ipcWatchdog.getStatus();
    
    if (status == ipc::IpcHealthStatus::CORRUPTED) {
        // 尝试软重启
        return g_ipcWatchdog.triggerSoftReset();
    } else if (status == ipc::IpcHealthStatus::DISCONNECTED) {
        // 尝试重连
        return g_ipcWatchdog.triggerReconnect();
    } else if (status == ipc::IpcHealthStatus::UNRESPONSIVE) {
        // 先尝试软重启
        if (g_ipcWatchdog.triggerSoftReset()) {
            return true;
        }
        // 如果软重启失败，尝试重连
        return g_ipcWatchdog.triggerReconnect();
    }
    
    return status == ipc::IpcHealthStatus::HEALTHY || 
           status == ipc::IpcHealthStatus::DEGRADED;
}

ipc::IpcDiagnostics SharedMemoryBackend::getIpcDiagnostics() const {
    return g_ipcWatchdog.getDiagnostics();
}

} // namespace gui
} // namespace crust
