/**
 * SharedRegistry - 跨进程实例发现与注册
 * 
 * 功能：
 * - 主进程注册世界实例，外部工具自动发现
 * - 使用 Windows 命名共享内存作为全局注册表
 * 
 * 发现机制：
 * 1. 全局注册表: "Local\\crust_registry"
 *    - 固定大小 (4KB)，所有 crust 实例共享
 *    - 存储活跃世界列表
 * 
 * 2. 每个世界的共享内存: "Local\\crust_world_<worldId>"
 *    - 包含池数据 (Section, ChunkColumn 等)
 * 
 * 内存布局 (Registry):
 * ┌─────────────────────────────────────────────────────┐
 * │ RegistryHeader (256 bytes)                          │
 * │   - magic, version                                  │
 * │   - worldCount                                      │
 * │   - processId (创建者)                               │
 * ├─────────────────────────────────────────────────────┤
 * │ WorldEntry[MAX_WORLDS] (64 × 64 = 4KB)              │
 * │   每个 WorldEntry:                                   │
 * │     - worldId                                        │
 * │     - processId                                      │
 * │     - sharedMemoryName                              │
 * │     - isActive                                       │
 * └─────────────────────────────────────────────────────┘
 */

#ifndef CRUST_SHARED_REGISTRY_H
#define CRUST_SHARED_REGISTRY_H

#include <cstdint>
#include <cstring>  // for std::memcpy
#include <atomic>
#include <string>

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
namespace ipc {

// ============================================================================
// 常量
// ============================================================================

constexpr uint32_t REGISTRY_MAGIC = 0x43525247;     // "CRSG" (CRust reGistry)
constexpr uint32_t REGISTRY_VERSION = 1;
constexpr size_t REGISTRY_SIZE = 4096 + 256;        // 4.25KB (header + worlds)
constexpr size_t MAX_REGISTERED_WORLDS = 64;
constexpr size_t MAX_SHARED_NAME_LEN = 48;

// 全局注册表名称
#ifdef _WIN32
constexpr const char* REGISTRY_NAME = "Local\\crust_registry";
#else
constexpr const char* REGISTRY_NAME = "/crust_registry";  // POSIX shm_open 格式
#endif

// ============================================================================
// 数据结构
// ============================================================================

/**
 * 单个世界注册条目 (支持无锁并发)
 * 
 * 使用 CAS 操作抢占槽位：
 * 1. 检查 processId == 0 (空槽位)
 * 2. CAS(processId, 0 → currentPid) 抢占
 * 3. 抢占成功后填充其他字段
 */
struct alignas(64) WorldEntry {
    std::atomic<uint32_t> processId;             // 原子操作，0=空槽位
    int32_t worldId;                             // 世界 ID
    char sharedMemoryName[MAX_SHARED_NAME_LEN];  // 对应的共享内存名称
    uint32_t flags;                              // 标志位 (isClient, etc)
    uint32_t reserved;
};  // 64 bytes (cache line aligned)

static_assert(sizeof(WorldEntry) == 64, "WorldEntry must be 64 bytes");

/**
 * 注册表头部
 */
struct RegistryHeader {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> worldCount;
    uint32_t ownerPid;                           // 创建注册表的进程
    uint64_t creationTime;                       // 创建时间戳
    char padding[256 - 24];                      // 填充到 256 字节
};  // 256 bytes

static_assert(sizeof(RegistryHeader) == 256, "RegistryHeader must be 256 bytes");

/**
 * 完整的注册表结构
 */
struct SharedRegistry {
    RegistryHeader header;
    WorldEntry worlds[MAX_REGISTERED_WORLDS];    // 64 × 64 = 4096 bytes
};

// 减去 header 后还有 3840 bytes 给 worlds，刚好能放 60 个
static_assert(sizeof(SharedRegistry) <= REGISTRY_SIZE + 256, "Registry too large");

/**
 * 用于读取的世界条目快照 (非原子版本)
 * 用于 getActiveWorlds() 返回给调用者
 */
struct WorldEntrySnapshot {
    uint32_t processId;
    int32_t worldId;
    char sharedMemoryName[MAX_SHARED_NAME_LEN];
    uint32_t flags;
    
    WorldEntrySnapshot() = default;
    
    // 从原子版本复制
    WorldEntrySnapshot(const WorldEntry& entry)
        : processId(entry.processId.load(std::memory_order_acquire))
        , worldId(entry.worldId)
        , flags(entry.flags)
    {
        std::memcpy(sharedMemoryName, entry.sharedMemoryName, MAX_SHARED_NAME_LEN);
    }
};

// ============================================================================
// SharedRegistryManager - 注册表管理器
// ============================================================================

class SharedRegistryManager {
public:
    static SharedRegistryManager& getInstance();
    
    /**
     * 初始化注册表 (尝试打开，不存在则创建)
     */
    bool initialize();
    
    /**
     * 关闭注册表
     */
    void shutdown();
    
    /**
     * 注册一个世界
     * 
     * @param worldId 世界 ID
     * @param sharedMemoryName 关联的共享内存名称
     * @param isClient 是否为客户端
     * @return 是否成功
     */
    bool registerWorld(int32_t worldId, const char* sharedMemoryName, bool isClient);
    
    /**
     * 注销一个世界
     */
    bool unregisterWorld(int32_t worldId);
    
    /**
     * 获取所有活跃的世界
     * 
     * @param outEntries 输出数组 (使用快照类型)
     * @param maxEntries 数组最大容量
     * @return 实际填充的数量
     */
    size_t getActiveWorlds(WorldEntrySnapshot* outEntries, size_t maxEntries);
    
    /**
     * 查找指定 worldId 的世界
     * 
     * @param worldId 世界 ID
     * @param outEntry 输出条目 (使用快照类型)
     * @return 是否找到
     */
    bool findWorld(int32_t worldId, WorldEntrySnapshot* outEntry);
    
    /**
     * 清理死进程遗留的条目
     * 检查每个条目的 processId 是否还活着
     */
    void cleanupStaleEntries();
    
    /**
     * 检查是否已初始化
     */
    bool isInitialized() const { return registry_ != nullptr; }

private:
    SharedRegistryManager() = default;
    ~SharedRegistryManager();
    
    SharedRegistry* registry_ = nullptr;
    bool isOwner_ = false;
    
#ifdef _WIN32
    HANDLE hMapping_ = nullptr;
#else
    int shmFd_ = -1;  // POSIX 共享内存文件描述符
#endif

    bool tryOpen();
    bool create();
};

// ============================================================================
// 便捷函数
// ============================================================================

/**
 * 获取注册表管理器单例
 */
inline SharedRegistryManager& getRegistry() {
    return SharedRegistryManager::getInstance();
}

} // namespace ipc
} // namespace crust

#endif // CRUST_SHARED_REGISTRY_H
