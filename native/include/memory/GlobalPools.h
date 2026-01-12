/**
 * GlobalPools - 全局共享内存池
 * 
 * 管理共享的只读数据,减少内存占用:
 * 1. 全空气 Section - 高空大量使用
 * 2. 全石头 Section - 地底大量使用
 * 3. Uniform Section 缓存 - 单一方块类型
 * 
 * SVDAG 指针别名技术的基础设施
 */

#ifndef CRUST_GLOBAL_POOLS_H
#define CRUST_GLOBAL_POOLS_H

#include "crust_core.h"
#include "ipc/IpcService.h"
#include "ipc/ProcessRegistry.h"
#include <unordered_map>
#include <cstdint>
#include <mutex>
#include <string>

namespace crust {

/**
 * 全局共享池管理器
 * 
 * 线程安全的单例模式
 */
class GlobalPools {
public:
    // ========================================================================
    // 单例访问
    // ========================================================================
    
    static GlobalPools& getInstance() {
        static GlobalPools instance;
        return instance;
    }
    
    // 禁止拷贝和赋值
    GlobalPools(const GlobalPools&) = delete;
    GlobalPools& operator=(const GlobalPools&) = delete;
    
    // ========================================================================
    // 共享数据访问
    // ========================================================================
    
    /**
     * 获取全空气 Section 数据
     * @return 指向 4096 个 0 (空气) 的只读数组
     */
    const uint16_t* getEmptyAir() const { return empty_air_; }
    
    /**
     * 获取或创建单一方块类型的共享数据
     * @param blockId 方块 ID
     * @return 指向 4096 个该方块的数组 (如果首次调用会创建)
     */
    const uint16_t* getUniformBlock(uint16_t blockId);
    
    // ========================================================================
    // 初始化与清理
    // ========================================================================
    
    /**
     * 初始化全局池 (在游戏启动时调用)
     */
    void initialize();
    
    /**
     * 清理全局池 (在游戏关闭时调用)
     */
    void cleanup();
    
    // ========================================================================
    // 统计信息
    // ========================================================================
    
    /**
     * 获取 uniform cache 大小
     */
    size_t getUniformCacheSize() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return uniform_cache_.size();
    }
    
    /**
     * 清理未使用的 uniform 缓存
     */
    void pruneUnusedCache();
    
    // ========================================================================
    // IPC 服务
    // ========================================================================
    
    /**
     * 启动 IPC 服务线程
     * 线程在后台运行，不阻塞游戏主循环
     * 
     * @return 是否成功启动
     */
    bool startIpcService();
    
    /**
     * 停止 IPC 服务线程
     */
    void stopIpcService();
    
    /**
     * 设置 IPC 服务的活动世界
     * 线程安全，可在游戏运行时调用
     * 
     * @param world 当前世界对象 (可为空)
     */
    void setIpcActiveWorld(class World* world);
    
    /**
     * 检查 IPC 服务是否运行中
     */
    bool isIpcServiceRunning() const { return ipcService_.isRunning(); }
    
    /**
     * 检查 IPC 是否已初始化
     */
    bool isIpcInitialized() const { return ipcService_.isInitialized(); }
    
    /**
     * 获取当前进程的 IPC 通道名称
     * 格式: "Local\\crust_ipc_{pid}"
     */
    const std::string& getIpcChannelName() const { return ipcChannelName_; }

    // ========================================================================
    // 进程注册表
    // ========================================================================
    
    /**
     * 获取进程注册表
     */
    ipc::ProcessRegistry& getProcessRegistry() { return processRegistry_; }
    const ipc::ProcessRegistry& getProcessRegistry() const { return processRegistry_; }
    
    /**
     * 注册世界到进程注册表
     * 
     * @param worldId 世界 ID
     * @param worldName 世界名称
     * @param sharedMemoryName 共享内存名称
     * @return 是否成功
     */
    bool registerWorld(int32_t worldId, const char* worldName, 
                       const char* sharedMemoryName);
    
    /**
     * 注销世界
     */
    void unregisterWorld(int32_t worldId);
    
    /**
     * 更新世界统计信息
     */
    void updateWorldStats(int32_t worldId, uint64_t memoryUsage,
                          uint32_t sectionCount, uint32_t columnCount);

private:
    GlobalPools() 
        : empty_air_(nullptr)
        , initialized_(false)
    {}
    
    ~GlobalPools() {
        cleanup();
    }
    
    // ========================================================================
    // 内部数据
    // ========================================================================
    
    /** 空气 Section (4096 × 2 bytes = 8KB) */
    uint16_t* empty_air_;
    
    /** Uniform 方块缓存 (blockId -> 数据指针) */
    std::unordered_map<uint16_t, uint16_t*> uniform_cache_;
    
    /** 线程安全锁 */
    mutable std::mutex mutex_;
    
    /** 初始化标志 */
    bool initialized_;
    
    /** IPC 服务 */
    ipc::IpcService ipcService_;
    
    /** 进程注册表 */
    ipc::ProcessRegistry processRegistry_;
    
    /** IPC 通道名称（格式: "Local\\crust_ipc_{pid}"） */
    std::string ipcChannelName_;
    
    // ========================================================================
    // 内部辅助方法
    // ========================================================================
    
    /**
     * 分配一个单一方块类型的数组
     */
    uint16_t* allocateUniform(uint16_t blockId);
};

} // namespace crust

#endif // CRUST_GLOBAL_POOLS_H
