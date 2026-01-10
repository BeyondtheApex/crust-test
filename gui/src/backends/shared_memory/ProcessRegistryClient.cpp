/**
 * ProcessRegistryClient 实现
 */

#include "ProcessRegistryClient.h"
#include <cstring>
#include <chrono>

namespace crust {
namespace gui {

// ============================================================================
// 辅助函数
// ============================================================================

uint64_t ProcessRegistryClient::getCurrentTimestamp() {
    // 必须与 native 端使用相同的时钟（system_clock）
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch());
    return static_cast<uint64_t>(ms.count());
}

bool ProcessSnapshot::isAlive(uint64_t timeoutMs) const {
    uint64_t now = ProcessRegistryClient::getCurrentTimestamp();
    return (now - lastHeartbeat) < timeoutMs;
}

// ============================================================================
// ProcessRegistryClient 实现
// ============================================================================

ProcessRegistryClient::~ProcessRegistryClient() {
    close();
}

#ifdef _WIN32

bool ProcessRegistryClient::open() {
    if (data_) return true;  // 已打开
    
    // 打开共享内存 (只读)
    hMapping_ = OpenFileMappingA(FILE_MAP_READ, FALSE, REGISTRY_SHM_NAME);
    if (!hMapping_) {
        return false;  // 注册表不存在 (没有游戏进程运行)
    }
    
    // 映射视图
    void* view = MapViewOfFile(hMapping_, FILE_MAP_READ, 0, 0, 
                               sizeof(ProcessRegistryData));
    if (!view) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
        return false;
    }
    
    data_ = static_cast<const ProcessRegistryData*>(view);
    
    // 验证 magic 和 version
    if (data_->header.magic != REGISTRY_MAGIC || 
        data_->header.version != REGISTRY_VERSION) {
        close();
        return false;
    }
    
    return true;
}

void ProcessRegistryClient::close() {
    if (data_) {
        UnmapViewOfFile(const_cast<ProcessRegistryData*>(data_));
        data_ = nullptr;
    }
    if (hMapping_) {
        CloseHandle(hMapping_);
        hMapping_ = nullptr;
    }
}

#else  // Linux/POSIX

bool ProcessRegistryClient::open() {
    // TODO: 实现 POSIX 共享内存
    return false;
}

void ProcessRegistryClient::close() {
    // TODO: 实现 POSIX 共享内存
}

#endif

std::vector<ProcessSnapshot> ProcessRegistryClient::getActiveProcesses(
    bool includeDeadProcesses, uint64_t timeoutMs) {
    
    std::vector<ProcessSnapshot> result;
    if (!data_) return result;
    
    uint64_t now = getCurrentTimestamp();
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        const ProcessEntry& entry = data_->processes[i];
        
        // 跳过无效条目（status 为 INACTIVE 或 pid 为 0）
        if (entry.status == ProcessStatus::INACTIVE || entry.pid == 0) {
            continue;
        }
        
        // 如果 timeoutMs > 0，检查心跳
        // 如果 timeoutMs == 0，跳过心跳检测（只要进程注册了就显示）
        if (timeoutMs > 0 && !includeDeadProcesses) {
            uint64_t heartbeat = entry.heartbeat.load(std::memory_order_acquire);
            bool isAlive = (now - heartbeat) < timeoutMs;
            if (!isAlive) {
                continue;
            }
        }
        
        ProcessSnapshot snapshot;
        snapshot.pid = entry.pid;
        snapshot.status = entry.status;
        snapshot.startTime = entry.startTime;
        snapshot.lastHeartbeat = entry.heartbeat.load(std::memory_order_acquire);
        snapshot.ipcChannelName = entry.ipcChannelName;
        snapshot.blockRegistryName = entry.blockRegistryName;
        
        // 收集世界信息
        for (size_t w = 0; w < MAX_WORLDS_PER_PROCESS; ++w) {
            const WorldEntry& world = entry.worlds[w];
            if (!world.isActive) continue;
            
            WorldSnapshot ws;
            ws.worldId = world.worldId;
            ws.worldName = world.worldName;
            ws.sharedMemoryName = world.sharedMemoryName;
            ws.memoryUsage = world.memoryUsage;
            ws.sectionCount = world.sectionCount;
            ws.columnCount = world.columnCount;
            
            snapshot.worlds.push_back(std::move(ws));
        }
        
        result.push_back(std::move(snapshot));
    }
    
    return result;
}

bool ProcessRegistryClient::findProcess(uint32_t pid, ProcessSnapshot& outSnapshot) {
    if (!data_) return false;
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        const ProcessEntry& entry = data_->processes[i];
        
        if (entry.pid == pid && entry.status != ProcessStatus::INACTIVE) {
            outSnapshot.pid = entry.pid;
            outSnapshot.status = entry.status;
            outSnapshot.startTime = entry.startTime;
            outSnapshot.lastHeartbeat = entry.heartbeat.load(std::memory_order_acquire);
            outSnapshot.ipcChannelName = entry.ipcChannelName;
            outSnapshot.blockRegistryName = entry.blockRegistryName;
            
            outSnapshot.worlds.clear();
            for (size_t w = 0; w < MAX_WORLDS_PER_PROCESS; ++w) {
                const WorldEntry& world = entry.worlds[w];
                if (!world.isActive) continue;
                
                WorldSnapshot ws;
                ws.worldId = world.worldId;
                ws.worldName = world.worldName;
                ws.sharedMemoryName = world.sharedMemoryName;
                ws.memoryUsage = world.memoryUsage;
                ws.sectionCount = world.sectionCount;
                ws.columnCount = world.columnCount;
                
                outSnapshot.worlds.push_back(std::move(ws));
            }
            
            return true;
        }
    }
    
    return false;
}

bool ProcessRegistryClient::findWorld(int32_t worldId, ProcessSnapshot& outProcess,
                                      WorldSnapshot& outWorld) {
    if (!data_) return false;
    
    for (size_t i = 0; i < MAX_REGISTERED_PROCESSES; ++i) {
        const ProcessEntry& entry = data_->processes[i];
        
        if (entry.status == ProcessStatus::INACTIVE || entry.pid == 0) {
            continue;
        }
        
        for (size_t w = 0; w < MAX_WORLDS_PER_PROCESS; ++w) {
            const WorldEntry& world = entry.worlds[w];
            if (!world.isActive || world.worldId != worldId) continue;
            
            // 找到了
            outProcess.pid = entry.pid;
            outProcess.status = entry.status;
            outProcess.startTime = entry.startTime;
            outProcess.lastHeartbeat = entry.heartbeat.load(std::memory_order_acquire);
            outProcess.ipcChannelName = entry.ipcChannelName;
            
            outWorld.worldId = world.worldId;
            outWorld.worldName = world.worldName;
            outWorld.sharedMemoryName = world.sharedMemoryName;
            outWorld.memoryUsage = world.memoryUsage;
            outWorld.sectionCount = world.sectionCount;
            outWorld.columnCount = world.columnCount;
            
            return true;
        }
    }
    
    return false;
}

} // namespace gui
} // namespace crust
