/**
 * SharedRegistry 实现
 * 
 * 关键设计：
 * - 使用 CAS (compare_exchange_strong) 实现无锁槽位抢占
 * - 支持 Windows 和 Unix/Linux 平台
 */

#include "ipc/SharedRegistry.h"
#include <cstring>
#include <chrono>

#ifdef _WIN32
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#else
#include <signal.h>  // for kill()
#include <errno.h>
#endif

namespace crust {
namespace ipc {

// ============================================================================
// 平台相关辅助函数
// ============================================================================

static uint32_t getCurrentPid() {
#ifdef _WIN32
    return static_cast<uint32_t>(GetCurrentProcessId());
#else
    return static_cast<uint32_t>(getpid());
#endif
}

static bool isProcessAlive(uint32_t pid) {
#ifdef _WIN32
    HANDLE hProcess = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProcess) {
        return false;
    }
    DWORD exitCode;
    bool alive = GetExitCodeProcess(hProcess, &exitCode) && exitCode == STILL_ACTIVE;
    CloseHandle(hProcess);
    return alive;
#else
    // kill(pid, 0) 检查进程是否存在，不发送任何信号
    return kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
#endif
}

// ============================================================================
// 单例
// ============================================================================

SharedRegistryManager& SharedRegistryManager::getInstance() {
    static SharedRegistryManager instance;
    return instance;
}

SharedRegistryManager::~SharedRegistryManager() {
    shutdown();
}

// ============================================================================
// 初始化
// ============================================================================

bool SharedRegistryManager::initialize() {
    if (registry_) {
        return true;  // 已初始化
    }
    
    // 先尝试打开已存在的
    if (tryOpen()) {
        return true;
    }
    
    // 不存在则创建
    return create();
}

bool SharedRegistryManager::tryOpen() {
#ifdef _WIN32
    hMapping_ = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, REGISTRY_NAME);
    if (!hMapping_) {
        return false;
    }
    
    registry_ = static_cast<SharedRegistry*>(
        MapViewOfFile(hMapping_, FILE_MAP_ALL_ACCESS, 0, 0, REGISTRY_SIZE)
    );
    
    if (!registry_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
    
    // 验证 magic
    if (registry_->header.magic != REGISTRY_MAGIC) {
        UnmapViewOfFile(registry_);
        CloseHandle(hMapping_);
        registry_ = nullptr;
        hMapping_ = nullptr;
        return false;
    }
    
    isOwner_ = false;
    return true;
#else
    // Unix/Linux: 使用 POSIX 共享内存
    shmFd_ = shm_open(REGISTRY_NAME, O_RDWR, 0666);
    if (shmFd_ < 0) {
        return false;
    }
    
    registry_ = static_cast<SharedRegistry*>(
        mmap(nullptr, REGISTRY_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd_, 0)
    );
    
    if (registry_ == MAP_FAILED) {
        close(shmFd_);
        shmFd_ = -1;
        registry_ = nullptr;
        return false;
    }
    
    // 验证 magic
    if (registry_->header.magic != REGISTRY_MAGIC) {
        munmap(registry_, REGISTRY_SIZE);
        close(shmFd_);
        registry_ = nullptr;
        shmFd_ = -1;
        return false;
    }
    
    isOwner_ = false;
    return true;
#endif
}

bool SharedRegistryManager::create() {
#ifdef _WIN32
    hMapping_ = CreateFileMappingA(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        REGISTRY_SIZE,
        REGISTRY_NAME
    );
    
    if (!hMapping_) {
        return false;
    }
    
    registry_ = static_cast<SharedRegistry*>(
        MapViewOfFile(hMapping_, FILE_MAP_ALL_ACCESS, 0, 0, REGISTRY_SIZE)
    );
    
    if (!registry_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
    
    // 初始化 header
    std::memset(registry_, 0, REGISTRY_SIZE);
    registry_->header.magic = REGISTRY_MAGIC;
    registry_->header.version = REGISTRY_VERSION;
    registry_->header.worldCount.store(0, std::memory_order_release);
    registry_->header.ownerPid = getCurrentPid();
    
    auto now = std::chrono::system_clock::now();
    registry_->header.creationTime = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()
    ).count();
    
    isOwner_ = true;
    return true;
#else
    // Unix/Linux: 使用 POSIX 共享内存
    shmFd_ = shm_open(REGISTRY_NAME, O_CREAT | O_RDWR, 0666);
    if (shmFd_ < 0) {
        return false;
    }
    
    // 设置大小
    if (ftruncate(shmFd_, REGISTRY_SIZE) < 0) {
        close(shmFd_);
        shm_unlink(REGISTRY_NAME);
        shmFd_ = -1;
        return false;
    }
    
    registry_ = static_cast<SharedRegistry*>(
        mmap(nullptr, REGISTRY_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd_, 0)
    );
    
    if (registry_ == MAP_FAILED) {
        close(shmFd_);
        shm_unlink(REGISTRY_NAME);
        shmFd_ = -1;
        registry_ = nullptr;
        return false;
    }
    
    // 初始化 header
    std::memset(registry_, 0, REGISTRY_SIZE);
    registry_->header.magic = REGISTRY_MAGIC;
    registry_->header.version = REGISTRY_VERSION;
    registry_->header.worldCount.store(0, std::memory_order_release);
    registry_->header.ownerPid = getCurrentPid();
    
    auto now = std::chrono::system_clock::now();
    registry_->header.creationTime = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()
    ).count();
    
    isOwner_ = true;
    return true;
#endif
}

void SharedRegistryManager::shutdown() {
#ifdef _WIN32
    if (registry_) {
        UnmapViewOfFile(registry_);
        registry_ = nullptr;
    }
    if (hMapping_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
    }
#else
    if (registry_ && registry_ != MAP_FAILED) {
        munmap(registry_, REGISTRY_SIZE);
        registry_ = nullptr;
    }
    if (shmFd_ >= 0) {
        close(shmFd_);
        // 注意: 不要在这里 shm_unlink，其他进程可能还在使用
        shmFd_ = -1;
    }
#endif
    isOwner_ = false;
}

// ============================================================================
// 世界注册 (使用 CAS 无锁抢占)
// ============================================================================

bool SharedRegistryManager::registerWorld(int32_t worldId, const char* sharedMemoryName, bool isClient) {
    // 自动初始化（懒加载）
    if (!registry_ && !initialize()) {
        return false;
    }
    
    uint32_t pid = getCurrentPid();
    
    // 第一遍: 查找已存在的相同 worldId + pid (更新)
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
        WorldEntry& entry = registry_->worlds[i];
        uint32_t existingPid = entry.processId.load(std::memory_order_acquire);
        
        if (existingPid == pid && entry.worldId == worldId) {
            // 更新现有条目
            std::strncpy(entry.sharedMemoryName, sharedMemoryName, MAX_SHARED_NAME_LEN - 1);
            entry.sharedMemoryName[MAX_SHARED_NAME_LEN - 1] = '\0';
            entry.flags = isClient ? 1 : 0;
            return true;
        }
    }
    
    // 第二遍: 使用 CAS 抢占空槽位
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
        WorldEntry& entry = registry_->worlds[i];
        uint32_t expected = 0;  // 空槽位
        
        // CAS: 尝试将 processId 从 0 改为我们的 pid
        if (entry.processId.compare_exchange_strong(
                expected, pid,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            // 抢占成功，填充其他字段
            entry.worldId = worldId;
            std::strncpy(entry.sharedMemoryName, sharedMemoryName, MAX_SHARED_NAME_LEN - 1);
            entry.sharedMemoryName[MAX_SHARED_NAME_LEN - 1] = '\0';
            entry.flags = isClient ? 1 : 0;
            registry_->header.worldCount.fetch_add(1, std::memory_order_release);
            return true;
        }
    }
    
    return false;  // 没有空槽位
}

bool SharedRegistryManager::unregisterWorld(int32_t worldId) {
    if (!registry_) {
        return false;
    }
    
    uint32_t pid = getCurrentPid();
    
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
        WorldEntry& entry = registry_->worlds[i];
        uint32_t existingPid = entry.processId.load(std::memory_order_acquire);
        
        if (existingPid == pid && entry.worldId == worldId) {
            // 使用 CAS 将 processId 设为 0 (释放槽位)
            // 即使失败也无妨（可能被 cleanupStaleEntries 抢先清理了）
            if (entry.processId.compare_exchange_strong(
                    existingPid, 0u,
                    std::memory_order_acq_rel,
                    std::memory_order_acquire)) {
                // 清理其他字段
                entry.worldId = 0;
                std::memset(entry.sharedMemoryName, 0, MAX_SHARED_NAME_LEN);
                entry.flags = 0;
                registry_->header.worldCount.fetch_sub(1, std::memory_order_release);
            }
            return true;
        }
    }
    
    return false;
}

// ============================================================================
// 查询
// ============================================================================

size_t SharedRegistryManager::getActiveWorlds(WorldEntrySnapshot* outEntries, size_t maxEntries) {
    if (!registry_ || !outEntries || maxEntries == 0) {
        return 0;
    }
    
    size_t count = 0;
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS && count < maxEntries; ++i) {
        const WorldEntry& entry = registry_->worlds[i];
        uint32_t pid = entry.processId.load(std::memory_order_acquire);
        
        if (pid != 0) {
            outEntries[count++] = WorldEntrySnapshot(entry);
        }
    }
    
    return count;
}

bool SharedRegistryManager::findWorld(int32_t worldId, WorldEntrySnapshot* outEntry) {
    if (!registry_ || !outEntry) {
        return false;
    }
    
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
        const WorldEntry& entry = registry_->worlds[i];
        uint32_t pid = entry.processId.load(std::memory_order_acquire);
        
        if (pid != 0 && entry.worldId == worldId) {
            *outEntry = WorldEntrySnapshot(entry);
            return true;
        }
    }
    
    return false;
}

// ============================================================================
// 清理
// ============================================================================

void SharedRegistryManager::cleanupStaleEntries() {
    if (!registry_) {
        return;
    }
    
    for (size_t i = 0; i < MAX_REGISTERED_WORLDS; ++i) {
        WorldEntry& entry = registry_->worlds[i];
        uint32_t pid = entry.processId.load(std::memory_order_acquire);
        
        if (pid != 0) {
            // 检查进程是否还活着
            if (!isProcessAlive(pid)) {
                // 进程已结束，使用 CAS 释放槽位
                if (entry.processId.compare_exchange_strong(
                        pid, 0u,
                        std::memory_order_acq_rel,
                        std::memory_order_acquire)) {
                    entry.worldId = 0;
                    std::memset(entry.sharedMemoryName, 0, MAX_SHARED_NAME_LEN);
                    entry.flags = 0;
                    registry_->header.worldCount.fetch_sub(1, std::memory_order_release);
                }
            }
        }
    }
}

} // namespace ipc
} // namespace crust
