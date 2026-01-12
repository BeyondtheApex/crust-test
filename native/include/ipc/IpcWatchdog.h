/**
 * IpcWatchdog - IPC 健康监视器与软重启支持
 * 
 * 功能:
 * - 心跳检测: 定期检查 IPC 通道是否存活
 * - 健康检查: 验证 magic/version/指针有效性
 * - 软重启: 检测到故障时重置 RingBuffer 状态
 * - 统计信息: 记录故障次数、恢复次数等
 * 
 * 使用方式 (服务端):
 *   IpcWatchdog watchdog;
 *   watchdog.attachServer(&ringBuffer);
 *   watchdog.startMonitoring();  // 启动监控线程
 *   
 * 使用方式 (客户端):
 *   IpcWatchdog watchdog;
 *   watchdog.attachClient(&ringBuffer, "Local\\crust_ipc");
 *   watchdog.startMonitoring();
 *   
 *   // 在主循环中检查
 *   if (watchdog.needsReconnect()) {
 *       // 触发重连逻辑
 *   }
 */

#ifndef CRUST_IPC_WATCHDOG_H
#define CRUST_IPC_WATCHDOG_H

#include "ipc/IpcRingBuffer.h"
#include <atomic>
#include <thread>
#include <mutex>
#include <chrono>
#include <functional>
#include <string>

namespace crust {
namespace ipc {

// ============================================================================
// 健康状态枚举
// ============================================================================

enum class IpcHealthStatus : uint32_t {
    HEALTHY = 0,           // 正常运行
    DEGRADED = 1,          // 性能下降但可用
    UNRESPONSIVE = 2,      // 无响应 (心跳超时)
    CORRUPTED = 3,         // 数据损坏 (magic/指针异常)
    DISCONNECTED = 4,      // 连接断开
    RECOVERING = 5,        // 正在恢复中
};

const char* getHealthStatusName(IpcHealthStatus status);

// ============================================================================
// 诊断信息
// ============================================================================

struct IpcDiagnostics {
    // 当前状态
    IpcHealthStatus status = IpcHealthStatus::DISCONNECTED;
    uint64_t lastHealthyTime = 0;      // 最后一次健康的时间戳(ms)
    uint64_t lastCheckTime = 0;        // 最后一次检查的时间戳(ms)
    
    // 错误详情
    uint32_t errorCode = 0;            // 最后的错误码
    char errorMessage[128] = {};       // 错误描述
    
    // Header 快照 (用于诊断)
    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t requestHead = 0;
    uint32_t requestTail = 0;
    uint32_t responseHead = 0;
    uint32_t responseTail = 0;
    
    // 统计
    uint64_t totalChecks = 0;          // 总检查次数
    uint64_t failedChecks = 0;         // 失败检查次数
    uint64_t softResets = 0;           // 软重启次数
    uint64_t reconnects = 0;           // 重连次数
};

// ============================================================================
// 配置参数
// ============================================================================

struct IpcWatchdogConfig {
    uint32_t heartbeatIntervalMs = 1000;    // 心跳检测间隔 (毫秒)
    uint32_t heartbeatTimeoutMs = 5000;     // 心跳超时阈值 (毫秒)
    uint32_t maxConsecutiveFailures = 3;    // 连续失败多少次触发恢复
    bool autoSoftReset = true;              // 是否自动执行软重启
    bool autoReconnect = true;              // 是否自动重连 (客户端)
    uint32_t reconnectDelayMs = 1000;       // 重连延迟 (毫秒)
    uint32_t maxReconnectAttempts = 10;     // 最大重连尝试次数
};

// ============================================================================
// 回调类型
// ============================================================================

using OnHealthChangeCallback = std::function<void(IpcHealthStatus oldStatus, 
                                                   IpcHealthStatus newStatus)>;
using OnSoftResetCallback = std::function<void(const IpcDiagnostics& diag)>;
using OnReconnectCallback = std::function<bool()>;  // 返回是否成功

// ============================================================================
// IpcWatchdog 类
// ============================================================================

class IpcWatchdog {
public:
    IpcWatchdog() = default;
    ~IpcWatchdog();
    
    // 禁止拷贝
    IpcWatchdog(const IpcWatchdog&) = delete;
    IpcWatchdog& operator=(const IpcWatchdog&) = delete;
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    /**
     * 附加到服务端 RingBuffer
     * @param ringBuffer 已初始化的服务端 RingBuffer
     */
    void attachServer(IpcRingBuffer* ringBuffer);
    
    /**
     * 附加到客户端 RingBuffer
     * @param ringBuffer 客户端 RingBuffer (可以未连接)
     * @param ipcName IPC 通道名称 (用于重连)
     */
    void attachClient(IpcRingBuffer* ringBuffer, const char* ipcName);
    
    /**
     * 设置配置参数
     */
    void setConfig(const IpcWatchdogConfig& config);
    const IpcWatchdogConfig& getConfig() const { return config_; }
    
    // ========================================================================
    // 回调设置
    // ========================================================================
    
    void setOnHealthChange(OnHealthChangeCallback callback);
    void setOnSoftReset(OnSoftResetCallback callback);
    void setOnReconnect(OnReconnectCallback callback);
    
    // ========================================================================
    // 监控控制
    // ========================================================================
    
    /**
     * 启动监控线程
     */
    bool startMonitoring();
    
    /**
     * 停止监控线程
     */
    void stopMonitoring();
    
    /**
     * 检查监控是否运行中
     */
    bool isMonitoring() const { return monitoring_.load(std::memory_order_acquire); }
    
    // ========================================================================
    // 手动操作
    // ========================================================================
    
    /**
     * 立即执行一次健康检查
     * @return 当前健康状态
     */
    IpcHealthStatus checkHealth();
    
    /**
     * 手动触发软重启
     * @return 是否成功
     */
    bool triggerSoftReset();
    
    /**
     * 手动触发重连 (仅客户端)
     * @return 是否成功
     */
    bool triggerReconnect();
    
    // ========================================================================
    // 状态查询
    // ========================================================================
    
    /**
     * 获取当前健康状态
     */
    IpcHealthStatus getStatus() const { return status_.load(std::memory_order_acquire); }
    
    /**
     * 检查是否需要重连 (用于客户端主循环检查)
     */
    bool needsReconnect() const { return needsReconnect_.load(std::memory_order_acquire); }
    
    /**
     * 清除重连标志
     */
    void clearReconnectFlag() { needsReconnect_.store(false, std::memory_order_release); }
    
    /**
     * 检查 IPC 是否健康可用
     */
    bool isHealthy() const { 
        auto s = status_.load(std::memory_order_acquire);
        return s == IpcHealthStatus::HEALTHY || s == IpcHealthStatus::DEGRADED;
    }
    
    /**
     * 获取诊断信息
     */
    IpcDiagnostics getDiagnostics() const;

private:
    // ========================================================================
    // 内部方法
    // ========================================================================
    
    void monitorLoop();
    bool validateHeader(IpcDiagnostics& diag);
    bool validatePointers(IpcDiagnostics& diag);
    bool performSoftReset();
    bool performReconnect();
    void updateStatus(IpcHealthStatus newStatus);
    uint64_t getCurrentTimeMs() const;
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    IpcRingBuffer* ringBuffer_ = nullptr;
    std::string ipcName_;
    bool isServer_ = false;
    
    // 配置
    IpcWatchdogConfig config_;
    
    // 回调
    OnHealthChangeCallback onHealthChange_;
    OnSoftResetCallback onSoftReset_;
    OnReconnectCallback onReconnect_;
    mutable std::mutex callbackMutex_;
    
    // 监控线程
    std::thread monitorThread_;
    std::atomic<bool> monitoring_{false};
    std::atomic<bool> shouldStop_{false};
    
    // 状态
    std::atomic<IpcHealthStatus> status_{IpcHealthStatus::DISCONNECTED};
    std::atomic<bool> needsReconnect_{false};
    
    // 诊断信息
    mutable std::mutex diagMutex_;
    IpcDiagnostics diagnostics_;
    
    // 故障计数
    uint32_t consecutiveFailures_ = 0;
    uint32_t reconnectAttempts_ = 0;
};

} // namespace ipc
} // namespace crust

#endif // CRUST_IPC_WATCHDOG_H
