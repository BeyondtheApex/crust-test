/**
 * SharedMemoryBackend - 共享内存数据源
 * 
 * 直接访问主进程的共享内存区域 (只读)
 * 
 * 共享内存布局 (支持多段, 使用动态 PID 隔离名称):
 * 1. "Local\\crust_world_{id}_{pid}_memory" - Master段 (Per-World 共享内存)
 *    - MasterHeader: 包含段表和 arenas 表
 *    - Data: Section, ChunkColumn, SectionData 对象池
 * 2. "Local\\crust_world_{id}_{pid}_memory_N" - 扩展段
 *    - SegmentHeader: 段信息
 *    - Data: 更多对象池数据
 * 
 * 3. "Local\\crust_block_registry_{pid}" - Per-Process Block Registry
 *    - Header + states[65536] + colorPalette[64]
 * 
 * 4. "Local\\crust_ipc_{pid}" - Per-Process IPC 通道
 * 
 * 5. "Local\\crust_process_registry" - 全局进程注册表 (用于发现进程)
 * 
 * 使用流程:
 * 1. 使用 ProcessRegistryClient 获取可用进程列表
 * 2. 用户选择进程和世界
 * 3. 调用 connectToInstance(worldShmName)
 * 4. 调用 connectToIpcChannel(ipcChannelName)
 * 5. 调用 connectToBlockRegistry(blockRegistryName)
 */

#ifndef CRUST_GUI_SHARED_MEMORY_BACKEND_H
#define CRUST_GUI_SHARED_MEMORY_BACKEND_H

#include <crust/gui/IVoxelSource.h>
#include <ipc/IpcWatchdog.h>
#include <sync/SharedDirtyTracker.h>
// Note: SharedRegionTable 已废弃，RegionTable 现在是 Per-World 的
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace crust {

// 前向声明主项目类型
namespace memory {
    struct MasterHeader;
    struct SegmentHeader;
    struct PoolArenaInfo;
    struct ShmHandle;
    enum class SharedPoolId : uint32_t;
}

namespace gui {

/**
 * SharedMemoryBackend - 只读共享内存访问后端
 * 
 * 连接步骤:
 * 1. 打开 "Local\\crust_world_memory" 共享内存
 * 2. 打开 "Local\\crust_block_registry" 共享内存
 * 3. 验证 magic/version
 * 4. 缓存 arena 表用于句柄解析
 */
class SharedMemoryBackend : public IVoxelSource {
public:
    SharedMemoryBackend();
    ~SharedMemoryBackend() override;
    
    // 禁止拷贝
    SharedMemoryBackend(const SharedMemoryBackend&) = delete;
    SharedMemoryBackend& operator=(const SharedMemoryBackend&) = delete;
    
    // ========================================================================
    // 连接管理
    // ========================================================================
    
    bool connect() override;
    void disconnect() override;
    bool isConnected() const override;
    const char* getBackendName() const override { return "SharedMemory (Read-Only)"; }
    
    /**
     * 连接到指定实例
     * 
     * @param instanceName 实例的共享内存名称 (例如 "Local\\crust_world_1_12345_memory")
     * @return true = 成功连接
     */
    bool connectToInstance(const char* instanceName) override;
    
    /**
     * 连接到指定的 IPC 通道
     * 
     * @param ipcChannelName IPC 通道名称 (例如 "Local\\crust_ipc_12345")
     * @return true = 成功连接
     */
    bool connectToIpcChannel(const char* ipcChannelName);
    
    /**
     * 连接到指定的 Block Registry
     * 
     * @param blockRegistryName Block Registry 共享内存名称 (例如 "Local\\crust_block_registry_12345")
     * @return true = 成功连接
     */
    bool connectToBlockRegistry(const char* blockRegistryName);
    
    /**
     * 获取当前连接的实例名称
     */
    const char* getConnectedInstanceName() const override {
        return connectedInstanceName_.empty() ? nullptr : connectedInstanceName_.c_str();
    }
    
    /**
     * 设置活动世界 (切换要查询的世界)
     */
    int32_t setActiveWorld(int32_t worldId) override;
    
    /**
     * 获取当前活动世界 ID
     */
    int32_t getActiveWorld() const override;
    
    // ========================================================================
    // IPC 查询方法 (尚未实现 - 返回空)
    // ========================================================================
    
    WorldStats getWorldStats() override;
    std::vector<PoolStats> getPoolStats() override;
    void queryChunkHandles(const int32_t* positions, uint32_t count,
                            uint32_t* outHandles) override;
    std::vector<ChunkInfo> getLoadedChunks(int32_t minCx, int32_t minCz,
                                            int32_t maxCx, int32_t maxCz) override;
    
    // ========================================================================
    // 共享内存直接访问 (核心功能)
    // ========================================================================
    
    const SharedBlockRegistry* getBlockRegistry() override;
    const ChunkColumn* getChunkColumn(uint32_t handle) override;
    const Section* getSection(uint32_t handle) override;
    const SectionData* getSectionData(uint32_t handle) override;
    
    // ========================================================================
    // 原始数据访问
    // ========================================================================
    
    uint32_t readRawMemory(uint64_t offset, uint32_t size, void* outBuffer) override;

private:
    // ========================================================================
    // 句柄解析辅助
    // ========================================================================
    
    /**
     * 通用句柄到指针转换
     * 
     * @param handle 32位句柄 [shard:4 | arenaIndex:12 | slotIndex:16]
     * @param poolId 池类型 (SECTION_POOL, CHUNK_COLUMN_POOL, SECTION_DATA_POOL)
     * @return 指向共享内存中对象的指针, 失败返回 nullptr
     */
    void* handleToPtr(uint32_t handle, uint32_t poolId) const;
    
    /**
     * ShmHandle 到指针转换 (多段支持)
     */
    void* shmHandleToPtr(uint16_t segmentIndex, uint32_t offset) const;
    
    /**
     * 检查并打开新的共享内存段 (懒加载)
     * @return 新打开的段数量
     */
    size_t checkAndOpenNewSegments();
    
    // ========================================================================
    // 共享内存映射 (多段支持)
    // ========================================================================
    
    struct MemorySegment {
        void* baseAddress = nullptr;
        size_t size = 0;
        std::string name;
#ifdef _WIN32
        HANDLE hMapping = nullptr;
#endif
    };
    
    bool connected_ = false;
    std::string baseName_;                    // 基础名称 (无 _N 后缀)
    std::vector<MemorySegment> segments_;     // 所有已打开的段
    
    // Block Registry
    void* blockRegistryBase_ = nullptr;
    size_t blockRegistrySize_ = 0;
#ifdef _WIN32
    HANDLE hBlockRegistry_ = nullptr;
#endif
    
    // IPC RingBuffer (用于查询)
    void* ipcBase_ = nullptr;
#ifdef _WIN32
    HANDLE hIpc_ = nullptr;
#endif
    
    // 共享内存名称
    static constexpr const char* WORLD_MEMORY_NAME = "Local\\crust_world_memory";
    static constexpr const char* BLOCK_REGISTRY_NAME = "Local\\crust_block_registry";
    static constexpr const char* IPC_NAME = "Local\\crust_ipc";
    
    // 当前连接的实例名称
    std::string connectedInstanceName_;
    
    // 当前活动的世界 ID
    int32_t activeWorldId_ = -1;
    
    // DirtyTracker (只读附加)
    sync::SharedDirtyTracker dirtyTracker_;
    
    // RegionTable 只读访问 (指向共享内存中的 RegionTable)
    void* regionTableBase_ = nullptr;
    size_t regionTableSize_ = 0;
    
public:
    // ========================================================================
    // DirtyTracker 访问
    // ========================================================================
    
    /**
     * 获取 DirtyTracker 引用
     * 用于读取 Section 脏状态
     */
    sync::SharedDirtyTracker& getDirtyTracker() { return dirtyTracker_; }
    const sync::SharedDirtyTracker& getDirtyTracker() const { return dirtyTracker_; }
    
    // ========================================================================
    // RegionTable 访问 (Per-World 共享内存)
    // ========================================================================
    
    /**
     * 获取 RegionTable 基地址
     * 
     * RegionTable 在 Per-World 共享内存中，通过 MasterHeader.regionTableOffset 定位
     * 返回 nullptr 如果未连接或 RegionTable 不可用
     */
    const void* getRegionTableBase() const { return regionTableBase_; }
    
    /**
     * 检查 RegionTable 是否可用
     */
    bool hasRegionTable() const { return regionTableBase_ != nullptr && regionTableSize_ > 0; }
    
    /**
     * 获取 RegionTable 大小
     */
    size_t getRegionTableSize() const { return regionTableSize_; }
    
    /**
     * 查询 Chunk 句柄
     * 
     * @param cx Chunk X 坐标
     * @param cz Chunk Z 坐标
     * @return Chunk 句柄，如果未加载返回 0xFFFFFFFF
     */
    uint32_t getChunkHandle(int cx, int cz) const override;
    
    // ========================================================================
    // Watchdog 接口
    // ========================================================================
    
    /**
     * 获取 IPC Watchdog 引用
     * 用于监控 IPC 健康状态和自动恢复
     */
    ipc::IpcWatchdog& getWatchdog();
    
    /**
     * 检查 IPC 是否健康可用
     */
    bool isIpcHealthy() const;
    
    /**
     * 获取 IPC 健康状态
     */
    ipc::IpcHealthStatus getIpcHealthStatus() const;
    
    /**
     * 尝试恢复 IPC 连接
     * @return true = 恢复成功
     */
    bool tryRecoverIpc();
    
    /**
     * 获取 IPC 诊断信息
     */
    ipc::IpcDiagnostics getIpcDiagnostics() const;
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_SHARED_MEMORY_BACKEND_H
