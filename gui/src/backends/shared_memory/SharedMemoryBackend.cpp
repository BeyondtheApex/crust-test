/**
 * SharedMemoryBackend 实现
 * 
 * 直接访问主进程共享内存 (只读) + IPC 查询
 * 支持多段共享内存 (动态扩容)
 */

#include "SharedMemoryBackend.h"
#include <memory/SharedMemoryArena.h>  // MasterHeader, PoolArenaInfo, ShmHandle
#include <world/SharedRegionTable.h>   // SharedRegionTable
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

// SharedRegionTable 实例 (用于直接查询 chunk 状态)
static world::SharedRegionTable g_regionTable;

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
    baseName_ = "Local\\crust_world_memory";
    
    // 1. 打开 Master 段 (段0)
    HANDLE hMapping = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\crust_world_memory");
    if (!hMapping) {
        return false;  // 主进程未启动
    }
    
    // 先映射 header 获取大小
    void* headerView = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 
                                      memory::MASTER_HEADER_SIZE);
    if (!headerView) {
        CloseHandle(hMapping);
        return false;
    }
    
    auto* header = static_cast<const memory::MasterHeader*>(headerView);
    
    // 验证 magic 和 version
    if (header->base.magic != memory::SHARED_ARENA_MAGIC) {
        UnmapViewOfFile(headerView);
        CloseHandle(hMapping);
        return false;
    }
    
    // 检查版本兼容性 (版本2支持多段)
    if (header->base.version < 2) {
        UnmapViewOfFile(headerView);
        CloseHandle(hMapping);
        return false;  // 需要新版本
    }
    
    size_t segmentSize = static_cast<size_t>(header->base.segmentSize);
    UnmapViewOfFile(headerView);
    
    // 重新映射完整区域
    void* base = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, segmentSize);
    if (!base) {
        CloseHandle(hMapping);
        return false;
    }
    
    // 添加到段列表
    MemorySegment seg;
    seg.baseAddress = base;
    seg.size = segmentSize;
    seg.name = baseName_;
    seg.hMapping = hMapping;
    segments_.push_back(std::move(seg));
    
    // 2. 检查并打开其他已存在的段
    checkAndOpenNewSegments();
    
    // 3. 打开 Block Registry (可选 - 可能还不存在)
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
    
    // 4. 连接 IPC 通道 (用于查询)
    if (!g_ipcClient.isInitialized()) {
        g_ipcClient.connect(IPC_NAME);
    }
    
    // 5. 初始化 Watchdog 并开始监控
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
    
    // 6. 附加 DirtyTracker (只读)
    if (!segments_.empty()) {
        auto* masterHeader = static_cast<const memory::MasterHeader*>(segments_[0].baseAddress);
        if (masterHeader->dirtyTrackerOffset > 0 && masterHeader->dirtyTrackerSize > 0) {
            void* dirtyTrackerBase = static_cast<char*>(segments_[0].baseAddress) + masterHeader->dirtyTrackerOffset;
            dirtyTracker_.attach(dirtyTrackerBase, true);  // readOnly = true
        }
        
        // 7. 附加 RegionTable (只读)
        if (masterHeader->regionTableOffset > 0 && masterHeader->regionTableSize > 0) {
            void* regionTableBase = static_cast<char*>(segments_[0].baseAddress) + masterHeader->regionTableOffset;
            g_regionTable.attach(regionTableBase, true);  // readOnly = true
        }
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
    
    // 断开 RegionTable (在 unmap 内存之前)
    g_regionTable.detach();
    
    // 断开 DirtyTracker (在 unmap 内存之前)
    dirtyTracker_.detach();
    
#ifdef _WIN32
    // 关闭所有共享内存段
    for (auto& seg : segments_) {
        if (seg.baseAddress) {
            UnmapViewOfFile(seg.baseAddress);
            seg.baseAddress = nullptr;
        }
        if (seg.hMapping) {
            CloseHandle(seg.hMapping);
            seg.hMapping = nullptr;
        }
    }
    segments_.clear();
    
    if (blockRegistryBase_) {
        UnmapViewOfFile(blockRegistryBase_);
        blockRegistryBase_ = nullptr;
    }
    if (hBlockRegistry_) {
        CloseHandle(hBlockRegistry_);
        hBlockRegistry_ = nullptr;
    }
#endif
    
    connected_ = false;
    connectedInstanceName_.clear();
    baseName_.clear();
}

bool SharedMemoryBackend::connectToInstance(const char* instanceName) {
    // 先断开现有连接
    disconnect();
    
    if (!instanceName || instanceName[0] == '\0') {
        return false;
    }
    
#ifdef _WIN32
    // 使用固定的共享内存基础名称
    baseName_ = "Local\\crust_world_memory";
    static constexpr wchar_t WORLD_MEMORY_NAME_W[] = L"Local\\crust_world_memory";
    static constexpr wchar_t BLOCK_REGISTRY_NAME_W[] = L"Local\\crust_block_registry";
    
    // 1. 打开 Master 段 (段0)
    HANDLE hMapping = OpenFileMappingW(FILE_MAP_READ, FALSE, WORLD_MEMORY_NAME_W);
    if (!hMapping) {
        return false;  // 共享内存不存在
    }
    
    // 先映射 header 获取大小
    void* headerView = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, 
                                      memory::MASTER_HEADER_SIZE);
    if (!headerView) {
        CloseHandle(hMapping);
        return false;
    }
    
    auto* header = static_cast<const memory::MasterHeader*>(headerView);
    
    // 验证 magic 和 version (需要版本2支持多段)
    if (header->base.magic != memory::SHARED_ARENA_MAGIC ||
        header->base.version < 2) {
        UnmapViewOfFile(headerView);
        CloseHandle(hMapping);
        return false;
    }
    
    size_t segmentSize = static_cast<size_t>(header->base.segmentSize);
    UnmapViewOfFile(headerView);
    
    // 重新映射完整区域
    void* base = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, segmentSize);
    if (!base) {
        CloseHandle(hMapping);
        return false;
    }
    
    // 添加到段列表
    MemorySegment seg;
    seg.baseAddress = base;
    seg.size = segmentSize;
    seg.name = baseName_;
    seg.hMapping = hMapping;
    segments_.push_back(std::move(seg));
    
    // 检查并打开其他已存在的段
    checkAndOpenNewSegments();
    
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

// ============================================================================
// 多段懒加载
// ============================================================================

size_t SharedMemoryBackend::checkAndOpenNewSegments() {
    if (segments_.empty()) return 0;
    
#ifdef _WIN32
    auto* master = static_cast<const memory::MasterHeader*>(segments_[0].baseAddress);
    uint32_t remoteCount = master->segmentCount.load(std::memory_order_acquire);
    size_t localCount = segments_.size();
    size_t opened = 0;
    
    for (size_t i = localCount; i < remoteCount && i < memory::MAX_SEGMENTS; ++i) {
        const char* segName = master->segments[i].name;
        if (segName[0] != '\0' && master->segments[i].status == 1) {
            // 转换为宽字符
            int len = MultiByteToWideChar(CP_UTF8, 0, segName, -1, nullptr, 0);
            std::wstring wname(len, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, segName, -1, &wname[0], len);
            
            HANDLE hMapping = OpenFileMappingW(FILE_MAP_READ, FALSE, wname.c_str());
            if (!hMapping) continue;
            
            // 先映射 header 获取大小
            void* headerView = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, memory::SEGMENT_HEADER_SIZE);
            if (!headerView) {
                CloseHandle(hMapping);
                continue;
            }
            
            auto* segHeader = static_cast<const memory::SegmentHeader*>(headerView);
            if (segHeader->magic != memory::SHARED_ARENA_MAGIC) {
                UnmapViewOfFile(headerView);
                CloseHandle(hMapping);
                continue;
            }
            
            size_t fullSize = static_cast<size_t>(segHeader->segmentSize);
            UnmapViewOfFile(headerView);
            
            // 重新映射完整区域
            void* base = MapViewOfFile(hMapping, FILE_MAP_READ, 0, 0, fullSize);
            if (!base) {
                CloseHandle(hMapping);
                continue;
            }
            
            MemorySegment seg;
            seg.baseAddress = base;
            seg.size = fullSize;
            seg.name = segName;
            seg.hMapping = hMapping;
            
            // 确保索引正确
            if (i >= segments_.size()) {
                segments_.resize(i + 1);
            }
            segments_[i] = std::move(seg);
            ++opened;
        }
    }
    
    return opened;
#else
    return 0;
#endif
}

int32_t SharedMemoryBackend::setActiveWorld(int32_t worldId) {
    if (!connected_ || !g_ipcClient.isInitialized()) {
        return -1;
    }
    int32_t result = g_ipcClient.setActiveWorld(worldId);
    if (result >= 0) {
        activeWorldId_ = worldId;
    }
    return result;
}

int32_t SharedMemoryBackend::getActiveWorld() const {
    return activeWorldId_;
}

bool SharedMemoryBackend::isConnected() const {
    if (!connected_) {
        return false;
    }
    
    // 只在 watchdog 已经进行过检查后才使用其状态
    // 如果 watchdog 还未开始监控，或者还未执行首次检查，则只依赖 connected_ 变量
    auto diag = g_ipcWatchdog.getDiagnostics();
    if (diag.totalChecks > 0) {
        // watchdog 已经检查过，使用其状态
        if (diag.status == ipc::IpcHealthStatus::DISCONNECTED) {
            return false;
        }
    }
    
    return true;
}

// ============================================================================
// IPC 查询方法 (需要额外 IPC 通道实现)
// ============================================================================

WorldStats SharedMemoryBackend::getWorldStats() {
    WorldStats stats{};
    
    if (!connected_ || segments_.empty()) {
        stats.isConnected = false;
        return stats;
    }
    
    // 每帧检查是否有新段需要打开
    checkAndOpenNewSegments();
    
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
    
    // IPC 失败时，回退到从 MasterHeader 读取基本统计
    auto* header = static_cast<const memory::MasterHeader*>(segments_[0].baseAddress);
    
    // 计算所有段的已分配内存总量
    uint64_t totalAllocated = 0;
    uint64_t totalSize = 0;
    for (const auto& seg : segments_) {
        auto* segHeader = static_cast<const memory::SegmentHeader*>(seg.baseAddress);
        totalAllocated += segHeader->allocatedOffset.load(std::memory_order_relaxed);
        totalSize += seg.size;
    }
    
    stats.usedMemory = totalAllocated;
    stats.totalPoolMemory = totalSize;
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
            // 保存池名称的静态缓冲区（IPC 返回的 name 可能在下次调用时被覆盖）
            static char poolNameBuffers[MAX_POOLS][32];
            for (uint32_t i = 0; i < count; ++i) {
                PoolStats stats{};
                // 复制池名称到静态缓冲区
                std::strncpy(poolNameBuffers[i], ipcEntries[i].name, 31);
                poolNameBuffers[i][31] = '\0';
                stats.name = poolNameBuffers[i];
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
    if (segments_.empty()) return result;
    
    auto* header = static_cast<const memory::MasterHeader*>(segments_[0].baseAddress);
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
    if (!connected_ || segments_.empty()) return 0;
    
    // 只读取段0 (Master 段) 的数据
    const auto& seg = segments_[0];
    
    // 边界检查
    if (offset + size > seg.size) {
        if (offset >= seg.size) return 0;
        size = static_cast<uint32_t>(seg.size - offset);
    }
    
    std::memcpy(outBuffer, static_cast<const char*>(seg.baseAddress) + offset, size);
    return size;
}

// ============================================================================
// 句柄解析辅助
// ============================================================================

void* SharedMemoryBackend::shmHandleToPtr(uint16_t segmentIndex, uint32_t offset) const {
    if (segmentIndex >= segments_.size()) return nullptr;
    
    const auto& seg = segments_[segmentIndex];
    if (offset >= seg.size) return nullptr;
    
    return static_cast<char*>(seg.baseAddress) + offset;
}

void* SharedMemoryBackend::handleToPtr(uint32_t handle, uint32_t poolId) const {
    if (handle == INVALID_HANDLE || !connected_ || segments_.empty()) {
        return nullptr;
    }
    
    auto* header = static_cast<const memory::MasterHeader*>(segments_[0].baseAddress);
    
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
                uint16_t segmentIndex = info.segmentIndex;
                uint32_t offset = info.offset;
                
                // 验证 slotIdx 有效
                uint32_t maxSlots = info.size / slotSize;
                if (slotIdx >= maxSlots) {
                    return nullptr;
                }
                
                // 计算最终指针 (使用多段支持)
                uint32_t finalOffset = offset + (slotIdx * slotSize);
                return shmHandleToPtr(segmentIndex, finalOffset);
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

// ============================================================================
// RegionTable 接口实现
// ============================================================================

const world::SharedRegionTable& SharedMemoryBackend::getRegionTable() {
    return g_regionTable;
}

uint32_t SharedMemoryBackend::getChunkHandle(int worldId, int cx, int cz) const {
    return g_regionTable.getChunkHandle(worldId, cx, cz);
}

uint32_t SharedMemoryBackend::getChunkHandle(int cx, int cz) const {
    return g_regionTable.getChunkHandle(activeWorldId_, cx, cz);
}

} // namespace gui
} // namespace crust
