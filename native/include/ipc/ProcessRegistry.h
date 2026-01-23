/**
 * ProcessRegistry - 进程注册表
 *
 * 设计目的：
 * - 在固定的共享内存区域中维护所有运行中的 Crust 游戏进程信息
 * - GUI 进程可以通过这个注册表发现所有活跃的游戏进程
 * - 每个游戏进程注册其 PID、IPC 通道名、世界列表等信息
 *
 * 共享内存名称: Local\crust_process_registry (固定)
 *
 * 内存布局:
 * ┌─────────────────────────────────────────────────────┐
 * │ RegistryHeader (128 bytes)                          │
 * │   - magic, version                                  │
 * │   - processCount, maxProcesses                      │
 * │   - lastUpdateTimestamp                             │
 * ├─────────────────────────────────────────────────────┤
 * │ ProcessEntry[0] (256 bytes)                         │
 * │   - pid, status, heartbeat                          │
 * │   - ipcChannelName                                  │
 * │   - worldCount, worlds[]                            │
 * ├─────────────────────────────────────────────────────┤
 * │ ProcessEntry[1] (256 bytes)                         │
 * │   ...                                               │
 * └─────────────────────────────────────────────────────┘
 *
 * 使用方式:
 *   // 游戏进程启动时
 *   ProcessRegistry::registerProcess(pid, ipcChannelName);
 *
 *   // 加载世界时
 *   ProcessRegistry::registerWorld(worldId, worldName, sharedMemoryName);
 *
 *   // 游戏进程关闭时
 *   ProcessRegistry::unregisterProcess();
 *
 *   // GUI 进程查询
 *   auto processes = ProcessRegistry::getActiveProcesses();
 */

#ifndef CRUST_PROCESS_REGISTRY_H
#define CRUST_PROCESS_REGISTRY_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <atomic>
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
#else
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust
{
  namespace ipc
  {

    // ============================================================================
    // 常量定义
    // ============================================================================

    constexpr uint32_t REGISTRY_MAGIC = 0x43525052; // "CRPR"
    constexpr uint32_t REGISTRY_VERSION = 1;
    constexpr size_t MAX_REGISTERED_PROCESSES = 16; // 最多16个进程
    constexpr size_t MAX_WORLDS_PER_PROCESS = 8;    // 每个进程最多8个世界
    constexpr size_t PROCESS_NAME_MAX_LEN = 64;
    constexpr size_t IPC_CHANNEL_NAME_MAX_LEN = 128;
    constexpr size_t WORLD_NAME_MAX_LEN = 64;
    constexpr size_t SHM_NAME_MAX_LEN = 128;

// 固定的注册表共享内存名称
#ifdef _WIN32
    constexpr const char *REGISTRY_SHM_NAME = "Local\\crust_process_registry";
#else
    constexpr const char *REGISTRY_SHM_NAME = "/crust_process_registry";
#endif

    // ============================================================================
    // 数据结构
    // ============================================================================

    /**
     * 世界信息 (Per-World)
     */
    struct WorldEntry
    {
      int32_t worldId;                         // 世界 ID
      char worldName[WORLD_NAME_MAX_LEN];      // 世界名称 (64 bytes)
      char sharedMemoryName[SHM_NAME_MAX_LEN]; // 共享内存名称 (128 bytes)
      uint64_t memoryUsage;                    // 内存使用量
      uint32_t sectionCount;                   // Section 数量
      uint32_t columnCount;                    // Column 数量
      uint8_t isActive;                        // 是否活跃
      uint8_t padding[7];
    }; // 224 bytes (with padding for 8-byte alignment)

    static_assert(sizeof(WorldEntry) == 224, "WorldEntry size mismatch");

    /**
     * 进程状态
     */
    enum class ProcessStatus : uint8_t
    {
      INACTIVE = 0, // 无效条目
      STARTING = 1, // 正在启动
      RUNNING = 2,  // 正常运行
      STOPPING = 3, // 正在关闭
    };

    /**
     * 进程条目 (Per-Process)
     */
    struct ProcessEntry
    {
      // 基本信息 (32 bytes)
      uint32_t pid;         // 进程 ID
      ProcessStatus status; // 进程状态
      uint8_t worldCount;   // 世界数量
      uint8_t reserved1[2];
      uint64_t startTime;              // 启动时间 (Unix timestamp)
      std::atomic<uint64_t> heartbeat; // 心跳时间戳
      uint32_t reserved2;
      uint32_t reserved3;

      // IPC 信息 (128 bytes)
      char ipcChannelName[IPC_CHANNEL_NAME_MAX_LEN]; // IPC 通道名称

      // BlockRegistry 共享内存名称 (128 bytes)
      char blockRegistryName[SHM_NAME_MAX_LEN]; // Block Registry 共享内存名称

      // 世界列表 (224 * 8 = 1792 bytes)
      WorldEntry worlds[MAX_WORLDS_PER_PROCESS];
    }; // 2080 bytes

    static_assert(sizeof(ProcessEntry) == 2080, "ProcessEntry size mismatch");

    /**
     * 进程快照 (可复制版本，用于返回查询结果)
     *
     * 与 ProcessEntry 相同布局，但 heartbeat 是普通 uint64_t
     */
    struct ProcessSnapshot
    {
      uint32_t pid;
      ProcessStatus status;
      uint8_t worldCount;
      uint8_t reserved1[2];
      uint64_t startTime;
      uint64_t heartbeat; // 非原子版本
      uint32_t reserved2;
      uint32_t reserved3;

      char ipcChannelName[IPC_CHANNEL_NAME_MAX_LEN];
      char blockRegistryName[SHM_NAME_MAX_LEN];

      WorldEntry worlds[MAX_WORLDS_PER_PROCESS];

      // 从 ProcessEntry 构造
      static ProcessSnapshot fromEntry(const ProcessEntry &entry)
      {
        ProcessSnapshot snap;
        snap.pid = entry.pid;
        snap.status = entry.status;
        snap.worldCount = entry.worldCount;
        snap.reserved1[0] = entry.reserved1[0];
        snap.reserved1[1] = entry.reserved1[1];
        snap.startTime = entry.startTime;
        snap.heartbeat = entry.heartbeat.load(std::memory_order_acquire);
        snap.reserved2 = entry.reserved2;
        snap.reserved3 = entry.reserved3;
        std::memcpy(snap.ipcChannelName, entry.ipcChannelName, sizeof(snap.ipcChannelName));
        std::memcpy(snap.blockRegistryName, entry.blockRegistryName, sizeof(snap.blockRegistryName));
        std::memcpy(snap.worlds, entry.worlds, sizeof(snap.worlds));
        return snap;
      }
    };

    /**
     * 注册表头部
     */
    struct RegistryHeader
    {
      uint32_t magic;                       // REGISTRY_MAGIC
      uint32_t version;                     // REGISTRY_VERSION
      std::atomic<uint32_t> processCount;   // 当前注册的进程数
      uint32_t maxProcesses;                // 最大进程数
      uint64_t createTime;                  // 创建时间
      std::atomic<uint64_t> lastUpdateTime; // 最后更新时间
      uint8_t reserved[96];                 // 保留字段
    }; // 128 bytes

    static_assert(sizeof(RegistryHeader) == 128, "RegistryHeader size mismatch");

    /**
     * 完整的注册表结构
     */
    struct ProcessRegistryData
    {
      RegistryHeader header;
      ProcessEntry processes[MAX_REGISTERED_PROCESSES];
    };

    constexpr size_t REGISTRY_TOTAL_SIZE = sizeof(ProcessRegistryData);

    // ============================================================================
    // ProcessRegistry - 进程注册表管理器
    // ============================================================================

    class ProcessRegistry
    {
    public:
      ProcessRegistry() = default;
      ~ProcessRegistry();

      // 禁止拷贝
      ProcessRegistry(const ProcessRegistry &) = delete;
      ProcessRegistry &operator=(const ProcessRegistry &) = delete;

      // ========================================================================
      // 服务端 API (游戏进程使用)
      // ========================================================================

      /**
       * 初始化并注册当前进程
       * 如果注册表不存在则创建，否则打开并添加条目
       *
       * @param ipcChannelName IPC 通道名称
       * @param blockRegistryName BlockRegistry 共享内存名称 (可选)
       * @return 是否成功
       */
      bool registerProcess(const char *ipcChannelName,
                           const char *blockRegistryName = nullptr);

      /**
       * 注销当前进程
       */
      void unregisterProcess();

      /**
       * 注册一个世界
       *
       * @param worldId 世界 ID
       * @param worldName 世界名称
       * @param sharedMemoryName 共享内存名称
       * @return 是否成功
       */
      bool registerWorld(int32_t worldId, const char *worldName,
                         const char *sharedMemoryName);

      /**
       * 注销一个世界
       *
       * @param worldId 世界 ID
       */
      void unregisterWorld(int32_t worldId);

      /**
       * 更新世界统计信息
       */
      void updateWorldStats(int32_t worldId, uint64_t memoryUsage,
                            uint32_t sectionCount, uint32_t columnCount);

      /**
       * 更新心跳 (应定期调用)
       */
      void updateHeartbeat();

      /**
       * 设置 BlockRegistry 共享内存名称
       * (在 BlockStateRegistry 初始化后调用)
       */
      void setBlockRegistryName(const char *blockRegistryName);

      // ========================================================================
      // 客户端 API (GUI 进程使用)
      // ========================================================================

      /**
       * 以只读模式打开注册表
       *
       * @return 是否成功
       */
      bool openReadOnly();

      /**
       * 关闭注册表
       */
      void close();

      /**
       * 获取所有活跃进程
       *
       * @return 进程快照列表
       */
      std::vector<ProcessSnapshot> getActiveProcesses() const;

      /**
       * 检查进程是否存活 (通过心跳)
       *
       * @param pid 进程 ID
       * @param timeoutMs 心跳超时毫秒数
       * @return 是否存活
       */
      bool isProcessAlive(uint32_t pid, uint32_t timeoutMs = 5000) const;

      /**
       * 清理死进程条目
       *
       * @param timeoutMs 心跳超时毫秒数
       * @return 清理的条目数
       */
      uint32_t cleanupDeadProcesses(uint32_t timeoutMs = 5000);

      // ========================================================================
      // 通用 API
      // ========================================================================

      bool isInitialized() const { return data_ != nullptr; }
      bool isOwner() const { return isOwner_; }

      const RegistryHeader *getHeader() const
      {
        return data_ ? &data_->header : nullptr;
      }

    private:
      ProcessRegistryData *data_ = nullptr;
      bool isOwner_ = false;
      int32_t mySlotIndex_ = -1;

#ifdef _WIN32
      HANDLE hMapping_ = nullptr;
#else
      int shmFd_ = -1;
#endif

      // 内部辅助
      bool createOrOpen(bool readOnly);
      int32_t findSlot(uint32_t pid) const;
      int32_t findEmptySlot() const;
      uint64_t getCurrentTimestamp() const;
    };

  } // namespace ipc
} // namespace crust

#endif // CRUST_PROCESS_REGISTRY_H
