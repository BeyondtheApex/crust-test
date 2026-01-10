/**
 * ProcessRegistryClient - 进程注册表只读客户端
 * 
 * 用于 GUI 进程发现运行中的游戏进程及其世界
 * 
 * 使用方式:
 *   ProcessRegistryClient client;
 *   if (client.open()) {
 *       auto processes = client.getActiveProcesses();
 *       for (auto& proc : processes) {
 *           // proc.ipcChannelName: IPC 通道名
 *           // proc.worlds[i].sharedMemoryName: 世界共享内存名
 *       }
 *   }
 */

#ifndef CRUST_GUI_PROCESS_REGISTRY_CLIENT_H
#define CRUST_GUI_PROCESS_REGISTRY_CLIENT_H

#include <cstdint>
#include <string>
#include <vector>
#include <atomic>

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
namespace gui {

// ============================================================================
// 常量定义 (与 native/ProcessRegistry.h 保持一致)
// ============================================================================

constexpr uint32_t REGISTRY_MAGIC = 0x43525052;           // "CRPR"
constexpr uint32_t REGISTRY_VERSION = 1;
constexpr size_t MAX_REGISTERED_PROCESSES = 16;
constexpr size_t MAX_WORLDS_PER_PROCESS = 8;
constexpr size_t PROCESS_NAME_MAX_LEN = 64;
constexpr size_t IPC_CHANNEL_NAME_MAX_LEN = 128;
constexpr size_t WORLD_NAME_MAX_LEN = 64;
constexpr size_t SHM_NAME_MAX_LEN = 128;

constexpr const char* REGISTRY_SHM_NAME = "Local\\crust_process_registry";

// ============================================================================
// 数据结构 (与 native/ProcessRegistry.h 保持一致)
// ============================================================================

/**
 * 世界信息 (Per-World)
 */
struct WorldEntry {
    int32_t worldId;
    char worldName[WORLD_NAME_MAX_LEN];
    char sharedMemoryName[SHM_NAME_MAX_LEN];
    uint64_t memoryUsage;
    uint32_t sectionCount;
    uint32_t columnCount;
    uint8_t isActive;
    uint8_t padding[7];
};

static_assert(sizeof(WorldEntry) == 224, "WorldEntry size mismatch");

/**
 * 进程状态
 */
enum class ProcessStatus : uint8_t {
    INACTIVE = 0,
    STARTING = 1,
    RUNNING = 2,
    STOPPING = 3,
};

/**
 * 进程条目 (Per-Process)
 */
struct ProcessEntry {
    uint32_t pid;
    ProcessStatus status;
    uint8_t worldCount;
    uint8_t reserved1[2];
    uint64_t startTime;
    std::atomic<uint64_t> heartbeat;
    uint32_t reserved2;
    uint32_t reserved3;
    
    char ipcChannelName[IPC_CHANNEL_NAME_MAX_LEN];
    char blockRegistryName[SHM_NAME_MAX_LEN];  // BlockRegistry 共享内存名称
    
    WorldEntry worlds[MAX_WORLDS_PER_PROCESS];
};

static_assert(sizeof(ProcessEntry) == 2080, "ProcessEntry size mismatch");

/**
 * 注册表头部
 */
struct RegistryHeader {
    uint32_t magic;
    uint32_t version;
    std::atomic<uint32_t> processCount;
    uint32_t maxProcesses;
    uint64_t createTime;
    std::atomic<uint64_t> lastUpdateTime;
    uint8_t reserved[96];
};

static_assert(sizeof(RegistryHeader) == 128, "RegistryHeader size mismatch");

/**
 * 完整的注册表结构
 */
struct ProcessRegistryData {
    RegistryHeader header;
    ProcessEntry processes[MAX_REGISTERED_PROCESSES];
};

// ============================================================================
// GUI 友好的快照类型
// ============================================================================

struct WorldSnapshot {
    int32_t worldId;
    std::string worldName;
    std::string sharedMemoryName;
    uint64_t memoryUsage;
    uint32_t sectionCount;
    uint32_t columnCount;
};

struct ProcessSnapshot {
    uint32_t pid;
    ProcessStatus status;
    uint64_t startTime;
    uint64_t lastHeartbeat;
    std::string ipcChannelName;
    std::string blockRegistryName;  // BlockRegistry 共享内存名称
    std::vector<WorldSnapshot> worlds;
    
    bool isAlive(uint64_t timeoutMs = 5000) const;
};

// ============================================================================
// ProcessRegistryClient - 只读客户端
// ============================================================================

class ProcessRegistryClient {
public:
    ProcessRegistryClient() = default;
    ~ProcessRegistryClient();
    
    // 禁止拷贝
    ProcessRegistryClient(const ProcessRegistryClient&) = delete;
    ProcessRegistryClient& operator=(const ProcessRegistryClient&) = delete;
    
    /**
     * 打开进程注册表 (只读)
     * @return 是否成功
     */
    bool open();
    
    /**
     * 关闭连接
     */
    void close();
    
    /**
     * 检查是否已打开
     */
    bool isOpen() const { return data_ != nullptr; }
    
    /**
     * 获取所有活跃进程的快照
     * @param includeDeadProcesses 是否包含心跳超时的进程
     * @param timeoutMs 心跳超时毫秒 (默认 5000ms)
     */
    std::vector<ProcessSnapshot> getActiveProcesses(bool includeDeadProcesses = false,
                                                    uint64_t timeoutMs = 5000);
    
    /**
     * 查找指定 PID 的进程
     */
    bool findProcess(uint32_t pid, ProcessSnapshot& outSnapshot);
    
    /**
     * 查找指定世界 ID 的世界 (跨所有进程)
     */
    bool findWorld(int32_t worldId, ProcessSnapshot& outProcess, 
                   WorldSnapshot& outWorld);
    
    /**
     * 获取当前时间戳 (毫秒)
     */
    static uint64_t getCurrentTimestamp();

private:
    const ProcessRegistryData* data_ = nullptr;
    
#ifdef _WIN32
    HANDLE hMapping_ = nullptr;
#else
    int fd_ = -1;
#endif
};

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_PROCESS_REGISTRY_CLIENT_H
