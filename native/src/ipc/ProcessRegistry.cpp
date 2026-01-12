/**
 * ProcessRegistry.cpp - 进程注册表实现
 */

#include "ipc/ProcessRegistry.h"
#include <cstring>
#include <chrono>
#include <algorithm>

namespace crust {
namespace ipc {

// ============================================================================
// 析构
// ============================================================================

ProcessRegistry::~ProcessRegistry() {
    if (isOwner_) {
        unregisterProcess();
    }
    close();
}

// ============================================================================
// 服务端 API
// ============================================================================

bool ProcessRegistry::registerProcess(const char* ipcChannelName,
                                       const char* blockRegistryName) {
    if (data_) return false;  // 已初始化
    
    if (!createOrOpen(false)) {
        return false;
    }
    
    // 获取当前 PID
#ifdef _WIN32
    uint32_t myPid = GetCurrentProcessId();
#else
    uint32_t myPid = static_cast<uint32_t>(getpid());
#endif
    
    // 查找空槽或已存在的槽
    mySlotIndex_ = findSlot(myPid);
    if (mySlotIndex_ < 0) {
        mySlotIndex_ = findEmptySlot();
        if (mySlotIndex_ < 0) {
            // 没有空槽，尝试清理死进程
            cleanupDeadProcesses(5000);
            mySlotIndex_ = findEmptySlot();
            if (mySlotIndex_ < 0) {
                close();
                return false;
            }
        }
    }
    
    // 填充条目
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    entry.pid = myPid;
    entry.status = ProcessStatus::RUNNING;
    entry.worldCount = 0;
    entry.startTime = getCurrentTimestamp();
    entry.heartbeat.store(entry.startTime, std::memory_order_release);
    
    if (ipcChannelName) {
        std::strncpy(entry.ipcChannelName, ipcChannelName, 
                     IPC_CHANNEL_NAME_MAX_LEN - 1);
        entry.ipcChannelName[IPC_CHANNEL_NAME_MAX_LEN - 1] = '\0';
    } else {
        entry.ipcChannelName[0] = '\0';
    }
    
    // 记录 BlockRegistry 共享内存名称
    if (blockRegistryName) {
        std::strncpy(entry.blockRegistryName, blockRegistryName,
                     SHM_NAME_MAX_LEN - 1);
        entry.blockRegistryName[SHM_NAME_MAX_LEN - 1] = '\0';
    } else {
        entry.blockRegistryName[0] = '\0';
    }
    
    // 清空世界列表
    for (size_t i = 0; i < MAX_WORLDS_PER_PROCESS; ++i) {
        entry.worlds[i].isActive = 0;
    }
    
    // 更新计数
    data_->header.processCount.fetch_add(1, std::memory_order_release);
    data_->header.lastUpdateTime.store(getCurrentTimestamp(), std::memory_order_release);
    
    isOwner_ = true;
    return true;
}

void ProcessRegistry::unregisterProcess() {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return;
    
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    entry.status = ProcessStatus::INACTIVE;
    entry.pid = 0;
    entry.worldCount = 0;
    
    data_->header.processCount.fetch_sub(1, std::memory_order_release);
    data_->header.lastUpdateTime.store(getCurrentTimestamp(), std::memory_order_release);
    
    mySlotIndex_ = -1;
    isOwner_ = false;
}

bool ProcessRegistry::registerWorld(int32_t worldId, const char* worldName,
                                    const char* sharedMemoryName) {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return false;
    
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    
    // 查找现有世界或空槽
    int32_t worldSlot = -1;
    for (size_t i = 0; i < MAX_WORLDS_PER_PROCESS; ++i) {
        if (entry.worlds[i].isActive && entry.worlds[i].worldId == worldId) {
            worldSlot = static_cast<int32_t>(i);
            break;
        }
        if (worldSlot < 0 && !entry.worlds[i].isActive) {
            worldSlot = static_cast<int32_t>(i);
        }
    }
    
    if (worldSlot < 0) return false;  // 没有空槽
    
    WorldEntry& world = entry.worlds[worldSlot];
    world.worldId = worldId;
    world.isActive = 1;
    world.memoryUsage = 0;
    world.sectionCount = 0;
    world.columnCount = 0;
    
    if (worldName) {
        std::strncpy(world.worldName, worldName, WORLD_NAME_MAX_LEN - 1);
        world.worldName[WORLD_NAME_MAX_LEN - 1] = '\0';
    }
    
    if (sharedMemoryName) {
        std::strncpy(world.sharedMemoryName, sharedMemoryName, SHM_NAME_MAX_LEN - 1);
        world.sharedMemoryName[SHM_NAME_MAX_LEN - 1] = '\0';
    }
    
    // 更新世界计数
    uint8_t count = 0;
    for (size_t i = 0; i < MAX_WORLDS_PER_PROCESS; ++i) {
        if (entry.worlds[i].isActive) ++count;
    }
    entry.worldCount = count;
    
    data_->header.lastUpdateTime.store(getCurrentTimestamp(), std::memory_order_release);
    return true;
}

void ProcessRegistry::unregisterWorld(int32_t worldId) {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return;
    
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    
    for (size_t i = 0; i < MAX_WORLDS_PER_PROCESS; ++i) {
        if (entry.worlds[i].isActive && entry.worlds[i].worldId == worldId) {
            entry.worlds[i].isActive = 0;
            
            // 更新世界计数
            uint8_t count = 0;
            for (size_t j = 0; j < MAX_WORLDS_PER_PROCESS; ++j) {
                if (entry.worlds[j].isActive) ++count;
            }
            entry.worldCount = count;
            
            data_->header.lastUpdateTime.store(getCurrentTimestamp(), 
                                               std::memory_order_release);
            break;
        }
    }
}

void ProcessRegistry::updateWorldStats(int32_t worldId, uint64_t memoryUsage,
                                       uint32_t sectionCount, uint32_t columnCount) {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return;
    
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    
    for (size_t i = 0; i < MAX_WORLDS_PER_PROCESS; ++i) {
        if (entry.worlds[i].isActive && entry.worlds[i].worldId == worldId) {
            entry.worlds[i].memoryUsage = memoryUsage;
            entry.worlds[i].sectionCount = sectionCount;
            entry.worlds[i].columnCount = columnCount;
            break;
        }
    }
}

void ProcessRegistry::updateHeartbeat() {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return;
    
    data_->processes[mySlotIndex_].heartbeat.store(
        getCurrentTimestamp(), std::memory_order_release);
}

void ProcessRegistry::setBlockRegistryName(const char* blockRegistryName) {
    if (!data_ || !isOwner_ || mySlotIndex_ < 0) return;
    
    ProcessEntry& entry = data_->processes[mySlotIndex_];
    if (blockRegistryName) {
        std::strncpy(entry.blockRegistryName, blockRegistryName,
                     SHM_NAME_MAX_LEN - 1);
        entry.blockRegistryName[SHM_NAME_MAX_LEN - 1] = '\0';
    } else {
        entry.blockRegistryName[0] = '\0';
    }
    
    data_->header.lastUpdateTime.store(getCurrentTimestamp(), std::memory_order_release);
}

// ============================================================================
// 客户端 API
// ============================================================================

bool ProcessRegistry::openReadOnly() {
    if (data_) return false;
    return createOrOpen(true);
}

void ProcessRegistry::close() {
    if (!data_) return;
    
#ifdef _WIN32
    UnmapViewOfFile(data_);
    if (hMapping_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
    }
#else
    munmap(data_, REGISTRY_TOTAL_SIZE);
    if (shmFd_ >= 0) {
        ::close(shmFd_);
        shmFd_ = -1;
    }
#endif
    
    data_ = nullptr;
}

std::vector<ProcessSnapshot> ProcessRegistry::getActiveProcesses() const {
    std::vector<ProcessSnapshot> result;
    if (!data_) return result;
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        const ProcessEntry& entry = data_->processes[i];
        if (entry.status == ProcessStatus::RUNNING && entry.pid != 0) {
            result.push_back(ProcessSnapshot::fromEntry(entry));
        }
    }
    
    return result;
}

bool ProcessRegistry::isProcessAlive(uint32_t pid, uint32_t timeoutMs) const {
    if (!data_) return false;
    
    int32_t slot = findSlot(pid);
    if (slot < 0) return false;
    
    const ProcessEntry& entry = data_->processes[slot];
    uint64_t lastHeartbeat = entry.heartbeat.load(std::memory_order_acquire);
    uint64_t now = getCurrentTimestamp();
    
    return (now - lastHeartbeat) < timeoutMs;
}

uint32_t ProcessRegistry::cleanupDeadProcesses(uint32_t timeoutMs) {
    if (!data_) return 0;
    
    uint32_t cleaned = 0;
    uint64_t now = getCurrentTimestamp();
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        ProcessEntry& entry = data_->processes[i];
        if (entry.status == ProcessStatus::RUNNING && entry.pid != 0) {
            uint64_t lastHeartbeat = entry.heartbeat.load(std::memory_order_acquire);
            if ((now - lastHeartbeat) >= timeoutMs) {
                // 进程已死
                entry.status = ProcessStatus::INACTIVE;
                entry.pid = 0;
                entry.worldCount = 0;
                ++cleaned;
                
                data_->header.processCount.fetch_sub(1, std::memory_order_release);
            }
        }
    }
    
    if (cleaned > 0) {
        data_->header.lastUpdateTime.store(now, std::memory_order_release);
    }
    
    return cleaned;
}

// ============================================================================
// 内部辅助
// ============================================================================

bool ProcessRegistry::createOrOpen(bool readOnly) {
#ifdef _WIN32
    // 尝试打开已存在的
    hMapping_ = OpenFileMappingA(
        readOnly ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS,
        FALSE,
        REGISTRY_SHM_NAME
    );
    
    bool isCreator = false;
    if (!hMapping_) {
        if (readOnly) {
            return false;  // 只读模式不创建
        }
        
        // 创建新的
        hMapping_ = CreateFileMappingA(
            INVALID_HANDLE_VALUE,
            nullptr,
            PAGE_READWRITE,
            0,
            static_cast<DWORD>(REGISTRY_TOTAL_SIZE),
            REGISTRY_SHM_NAME
        );
        
        if (!hMapping_) return false;
        isCreator = true;
    }
    
    data_ = static_cast<ProcessRegistryData*>(MapViewOfFile(
        hMapping_,
        readOnly ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS,
        0, 0, REGISTRY_TOTAL_SIZE
    ));
    
    if (!data_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
    
    // 初始化 header (如果是新创建的)
    if (isCreator) {
        std::memset(data_, 0, REGISTRY_TOTAL_SIZE);
        data_->header.magic = REGISTRY_MAGIC;
        data_->header.version = REGISTRY_VERSION;
        data_->header.processCount.store(0, std::memory_order_release);
        data_->header.maxProcesses = MAX_REGISTERED_PROCESSES;
        data_->header.createTime = getCurrentTimestamp();
        data_->header.lastUpdateTime.store(data_->header.createTime, 
                                            std::memory_order_release);
    }
    
#else
    int flags = readOnly ? O_RDONLY : (O_CREAT | O_RDWR);
    shmFd_ = shm_open(REGISTRY_SHM_NAME, flags, 0666);
    if (shmFd_ < 0) return false;
    
    if (!readOnly) {
        if (ftruncate(shmFd_, static_cast<off_t>(REGISTRY_TOTAL_SIZE)) < 0) {
            ::close(shmFd_);
            shmFd_ = -1;
            return false;
        }
    }
    
    int prot = readOnly ? PROT_READ : (PROT_READ | PROT_WRITE);
    data_ = static_cast<ProcessRegistryData*>(
        mmap(nullptr, REGISTRY_TOTAL_SIZE, prot, MAP_SHARED, shmFd_, 0)
    );
    
    if (data_ == MAP_FAILED) {
        ::close(shmFd_);
        shmFd_ = -1;
        data_ = nullptr;
        return false;
    }
    
    // 初始化 header (如果需要)
    if (!readOnly && data_->header.magic != REGISTRY_MAGIC) {
        std::memset(data_, 0, REGISTRY_TOTAL_SIZE);
        data_->header.magic = REGISTRY_MAGIC;
        data_->header.version = REGISTRY_VERSION;
        data_->header.processCount.store(0, std::memory_order_release);
        data_->header.maxProcesses = MAX_REGISTERED_PROCESSES;
        data_->header.createTime = getCurrentTimestamp();
        data_->header.lastUpdateTime.store(data_->header.createTime, 
                                            std::memory_order_release);
    }
#endif
    
    // 验证 magic
    if (data_->header.magic != REGISTRY_MAGIC) {
        close();
        return false;
    }
    
    return true;
}

int32_t ProcessRegistry::findSlot(uint32_t pid) const {
    if (!data_) return -1;
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        if (data_->processes[i].pid == pid &&
            data_->processes[i].status != ProcessStatus::INACTIVE) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

int32_t ProcessRegistry::findEmptySlot() const {
    if (!data_) return -1;
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        if (data_->processes[i].status == ProcessStatus::INACTIVE ||
            data_->processes[i].pid == 0) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

uint64_t ProcessRegistry::getCurrentTimestamp() const {
    using namespace std::chrono;
    return duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()
    ).count();
}

} // namespace ipc
} // namespace crust
