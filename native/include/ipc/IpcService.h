/**
 * IpcService - IPC 服务端请求处理器
 * 
 * 在主进程中运行独立线程，处理来自 GUI 的查询请求
 * 完全与游戏 tick 脱离，不会阻塞游戏主循环
 * 
 * 使用方式:
 *   IpcService service;
 *   service.initialize();
 *   service.setActiveWorld(world);
 *   service.startService();  // 启动后台线程
 *   
 *   // ... 游戏运行中 ...
 *   
 *   service.stopService();   // 停止后台线程
 *   service.shutdown();
 */

#ifndef CRUST_IPC_SERVICE_H
#define CRUST_IPC_SERVICE_H

#include "ipc/IpcRingBuffer.h"
#include "ipc/IpcWatchdog.h"
#include <cstdint>
#include <atomic>
#include <thread>
#include <mutex>

namespace crust {

// 前向声明
class World;

namespace ipc {

/**
 * IpcService - 主进程端的 IPC 服务（独立线程模式）
 */
class IpcService {
public:
    IpcService() = default;
    ~IpcService();
    
    // 禁止拷贝
    IpcService(const IpcService&) = delete;
    IpcService& operator=(const IpcService&) = delete;
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    /**
     * 初始化 IPC 服务
     * 创建 IPC 共享内存通道
     * 
     * @param name IPC 通道名称 (默认 "Local\\crust_ipc")
     * @return 是否成功
     */
    bool initialize(const char* name = "Local\\crust_ipc");
    
    /**
     * 关闭 IPC 服务
     */
    void shutdown();
    
    /**
     * 检查服务是否运行中
     */
    bool isRunning() const { return serviceRunning_.load(std::memory_order_acquire); }
    
    /**
     * 检查 IPC 通道是否已初始化
     */
    bool isInitialized() const { return ringBuffer_.isInitialized(); }
    
    // ========================================================================
    // 线程服务控制
    // ========================================================================
    
    /**
     * 启动 IPC 服务线程
     * 线程会在后台持续处理请求，不阻塞游戏主循环
     * 
     * @return 是否成功启动
     */
    bool startService();
    
    /**
     * 停止 IPC 服务线程
     * 等待线程安全退出
     */
    void stopService();
    
    /**
     * 设置当前活动世界
     * 线程安全，可在游戏运行时调用
     * 
     * @param world 当前世界对象指针 (nullptr 表示无活动世界)
     */
    void setActiveWorld(World* world);
    
    /**
     * 获取当前活动世界
     */
    World* getActiveWorld() const;
    
    // ========================================================================
    // 手动处理（可选，兼容旧接口）
    // ========================================================================
    
    /**
     * 手动处理待处理的请求
     * 
     * 注意：如果已启动服务线程，通常不需要手动调用
     * 
     * @param maxRequests 单次最多处理的请求数
     * @return 处理的请求数量
     */
    uint32_t processRequests(uint32_t maxRequests = 16);
    
    // ========================================================================
    // Watchdog 接口
    // ========================================================================
    
    /**
     * 获取 Watchdog 引用
     */
    IpcWatchdog& getWatchdog() { return watchdog_; }
    const IpcWatchdog& getWatchdog() const { return watchdog_; }
    
    /**
     * 获取 IPC 健康状态
     */
    IpcHealthStatus getHealthStatus() const { return watchdog_.getStatus(); }
    
    /**
     * 检查 IPC 是否健康可用
     */
    bool isHealthy() const { return watchdog_.isHealthy(); }
    
    /**
     * 手动触发软重启
     */
    bool triggerSoftReset() { return watchdog_.triggerSoftReset(); }

private:
    IpcRingBuffer ringBuffer_;
    
    // 线程控制
    std::atomic<bool> serviceRunning_{false};
    std::atomic<bool> shouldStop_{false};
    std::thread serviceThread_;
    
    // 活动世界指针 (线程安全访问)
    mutable std::mutex worldMutex_;
    World* activeWorld_ = nullptr;
    
    /**
     * 服务线程主循环
     */
    void serviceLoop();
    
    // ========================================================================
    // 请求处理器
    // ========================================================================
    
    void handleSetActiveWorld(uint32_t requestId,
                              const uint8_t* payload, uint32_t payloadSize);
    
    void handleQueryChunkHandles(World* world, uint32_t requestId,
                                  const uint8_t* payload, uint32_t payloadSize);
    
    void handleListLoadedChunksRange(World* world, uint32_t requestId,
                                      const uint8_t* payload, uint32_t payloadSize);
    
    void handleGetWorldStats(World* world, uint32_t requestId);
    
    void handleGetPoolStats(uint32_t requestId);
    
    void handlePing(uint32_t requestId);
    
    /**
     * 更新服务端心跳
     */
    void updateHeartbeat();
    
    // Watchdog 实例
    IpcWatchdog watchdog_;
};

} // namespace ipc
} // namespace crust

#endif // CRUST_IPC_SERVICE_H
