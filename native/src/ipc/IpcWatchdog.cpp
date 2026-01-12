/**
 * IpcWatchdog 实现
 * 
 * IPC 健康监视器与软重启支持
 */

#include "ipc/IpcWatchdog.h"
#include <cstring>
#include <algorithm>

namespace crust {
namespace ipc {

// ============================================================================
// 辅助函数
// ============================================================================

const char* getHealthStatusName(IpcHealthStatus status) {
    switch (status) {
        case IpcHealthStatus::HEALTHY:      return "HEALTHY";
        case IpcHealthStatus::DEGRADED:     return "DEGRADED";
        case IpcHealthStatus::UNRESPONSIVE: return "UNRESPONSIVE";
        case IpcHealthStatus::CORRUPTED:    return "CORRUPTED";
        case IpcHealthStatus::DISCONNECTED: return "DISCONNECTED";
        case IpcHealthStatus::RECOVERING:   return "RECOVERING";
        default:                            return "UNKNOWN";
    }
}

// ============================================================================
// 构造/析构
// ============================================================================

IpcWatchdog::~IpcWatchdog() {
    stopMonitoring();
}

// ============================================================================
// 初始化
// ============================================================================

void IpcWatchdog::attachServer(IpcRingBuffer* ringBuffer) {
    ringBuffer_ = ringBuffer;
    isServer_ = true;
    ipcName_.clear();
    
    if (ringBuffer_ && ringBuffer_->isInitialized()) {
        updateStatus(IpcHealthStatus::HEALTHY);
    } else {
        updateStatus(IpcHealthStatus::DISCONNECTED);
    }
}

void IpcWatchdog::attachClient(IpcRingBuffer* ringBuffer, const char* ipcName) {
    ringBuffer_ = ringBuffer;
    isServer_ = false;
    ipcName_ = ipcName ? ipcName : "";
    
    if (ringBuffer_ && ringBuffer_->isInitialized()) {
        updateStatus(IpcHealthStatus::HEALTHY);
    } else {
        updateStatus(IpcHealthStatus::DISCONNECTED);
    }
}

void IpcWatchdog::setConfig(const IpcWatchdogConfig& config) {
    config_ = config;
}

// ============================================================================
// 回调设置
// ============================================================================

void IpcWatchdog::setOnHealthChange(OnHealthChangeCallback callback) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    onHealthChange_ = std::move(callback);
}

void IpcWatchdog::setOnSoftReset(OnSoftResetCallback callback) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    onSoftReset_ = std::move(callback);
}

void IpcWatchdog::setOnReconnect(OnReconnectCallback callback) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    onReconnect_ = std::move(callback);
}

// ============================================================================
// 监控控制
// ============================================================================

bool IpcWatchdog::startMonitoring() {
    if (monitoring_.load(std::memory_order_acquire)) {
        return true;  // 已在运行
    }
    
    if (!ringBuffer_) {
        return false;  // 未附加
    }
    
    shouldStop_.store(false, std::memory_order_release);
    monitoring_.store(true, std::memory_order_release);
    
    monitorThread_ = std::thread(&IpcWatchdog::monitorLoop, this);
    return true;
}

void IpcWatchdog::stopMonitoring() {
    if (!monitoring_.load(std::memory_order_acquire)) {
        return;
    }
    
    shouldStop_.store(true, std::memory_order_release);
    
    if (monitorThread_.joinable()) {
        monitorThread_.join();
    }
    
    monitoring_.store(false, std::memory_order_release);
}

// ============================================================================
// 手动操作
// ============================================================================

IpcHealthStatus IpcWatchdog::checkHealth() {
    if (!ringBuffer_) {
        updateStatus(IpcHealthStatus::DISCONNECTED);
        return IpcHealthStatus::DISCONNECTED;
    }
    
    IpcDiagnostics diag;
    diag.lastCheckTime = getCurrentTimeMs();
    
    // 检查连接状态
    if (!ringBuffer_->isInitialized()) {
        diag.errorCode = 1;
        std::strncpy(diag.errorMessage, "RingBuffer not initialized", 
                     sizeof(diag.errorMessage) - 1);
        diag.status = IpcHealthStatus::DISCONNECTED;
        
        {
            std::lock_guard<std::mutex> lock(diagMutex_);
            diagnostics_ = diag;
            diagnostics_.totalChecks++;
            diagnostics_.failedChecks++;
        }
        
        updateStatus(IpcHealthStatus::DISCONNECTED);
        return IpcHealthStatus::DISCONNECTED;
    }
    
    // 验证 Header
    if (!validateHeader(diag)) {
        {
            std::lock_guard<std::mutex> lock(diagMutex_);
            diagnostics_ = diag;
            diagnostics_.totalChecks++;
            diagnostics_.failedChecks++;
        }
        
        updateStatus(diag.status);
        return diag.status;
    }
    
    // 验证指针
    if (!validatePointers(diag)) {
        {
            std::lock_guard<std::mutex> lock(diagMutex_);
            diagnostics_ = diag;
            diagnostics_.totalChecks++;
            diagnostics_.failedChecks++;
        }
        
        updateStatus(diag.status);
        return diag.status;
    }
    
    // 一切正常
    diag.status = IpcHealthStatus::HEALTHY;
    diag.lastHealthyTime = diag.lastCheckTime;
    
    {
        std::lock_guard<std::mutex> lock(diagMutex_);
        diagnostics_ = diag;
        diagnostics_.totalChecks++;
        diagnostics_.lastHealthyTime = diag.lastHealthyTime;
    }
    
    consecutiveFailures_ = 0;
    updateStatus(IpcHealthStatus::HEALTHY);
    return IpcHealthStatus::HEALTHY;
}

bool IpcWatchdog::triggerSoftReset() {
    if (!ringBuffer_ || !ringBuffer_->isInitialized()) {
        return false;
    }
    
    updateStatus(IpcHealthStatus::RECOVERING);
    bool success = performSoftReset();
    
    if (success) {
        updateStatus(IpcHealthStatus::HEALTHY);
        consecutiveFailures_ = 0;
    } else {
        updateStatus(IpcHealthStatus::CORRUPTED);
    }
    
    return success;
}

bool IpcWatchdog::triggerReconnect() {
    if (isServer_) {
        return false;  // 服务端不支持重连
    }
    
    updateStatus(IpcHealthStatus::RECOVERING);
    bool success = performReconnect();
    
    if (success) {
        updateStatus(IpcHealthStatus::HEALTHY);
        reconnectAttempts_ = 0;
        needsReconnect_.store(false, std::memory_order_release);
    } else {
        updateStatus(IpcHealthStatus::DISCONNECTED);
    }
    
    return success;
}

// ============================================================================
// 状态查询
// ============================================================================

IpcDiagnostics IpcWatchdog::getDiagnostics() const {
    std::lock_guard<std::mutex> lock(diagMutex_);
    IpcDiagnostics diag = diagnostics_;
    diag.status = status_.load(std::memory_order_acquire);
    return diag;
}

// ============================================================================
// 监控线程
// ============================================================================

void IpcWatchdog::monitorLoop() {
    while (!shouldStop_.load(std::memory_order_acquire)) {
        // 执行健康检查
        IpcHealthStatus status = checkHealth();
        
        // 处理故障
        if (status != IpcHealthStatus::HEALTHY && 
            status != IpcHealthStatus::DEGRADED) {
            
            consecutiveFailures_++;
            
            // 达到阈值，尝试恢复
            if (consecutiveFailures_ >= config_.maxConsecutiveFailures) {
                if (status == IpcHealthStatus::CORRUPTED && config_.autoSoftReset) {
                    // 尝试软重启
                    if (performSoftReset()) {
                        consecutiveFailures_ = 0;
                        
                        // 触发回调
                        std::lock_guard<std::mutex> lock(callbackMutex_);
                        if (onSoftReset_) {
                            IpcDiagnostics diag = getDiagnostics();
                            onSoftReset_(diag);
                        }
                    }
                } else if (status == IpcHealthStatus::DISCONNECTED && 
                           config_.autoReconnect && !isServer_) {
                    // 客户端尝试重连
                    if (reconnectAttempts_ < config_.maxReconnectAttempts) {
                        needsReconnect_.store(true, std::memory_order_release);
                        
                        if (performReconnect()) {
                            reconnectAttempts_ = 0;
                            consecutiveFailures_ = 0;
                            needsReconnect_.store(false, std::memory_order_release);
                        } else {
                            reconnectAttempts_++;
                        }
                    }
                }
            }
        }
        
        // 等待下一次检查
        auto sleepTime = std::chrono::milliseconds(config_.heartbeatIntervalMs);
        auto sleepEnd = std::chrono::steady_clock::now() + sleepTime;
        
        while (std::chrono::steady_clock::now() < sleepEnd && 
               !shouldStop_.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}

// ============================================================================
// 验证函数
// ============================================================================

bool IpcWatchdog::validateHeader(IpcDiagnostics& diag) {
    IpcHeader* hdr = ringBuffer_->getHeader();
    if (!hdr) {
        diag.errorCode = 10;
        std::strncpy(diag.errorMessage, "Header pointer is null",
                     sizeof(diag.errorMessage) - 1);
        diag.status = IpcHealthStatus::CORRUPTED;
        return false;
    }
    
    // 保存快照
    diag.magic = hdr->magic;
    diag.version = hdr->version;
    
    // 检查 magic
    if (hdr->magic != IPC_MAGIC) {
        diag.errorCode = 11;
        std::snprintf(diag.errorMessage, sizeof(diag.errorMessage),
                      "Invalid magic: 0x%08X (expected 0x%08X)", 
                      hdr->magic, IPC_MAGIC);
        diag.status = IpcHealthStatus::CORRUPTED;
        return false;
    }
    
    // 检查 version
    if (hdr->version != IPC_VERSION) {
        diag.errorCode = 12;
        std::snprintf(diag.errorMessage, sizeof(diag.errorMessage),
                      "Version mismatch: %u (expected %u)",
                      hdr->version, IPC_VERSION);
        diag.status = IpcHealthStatus::CORRUPTED;
        return false;
    }
    
    return true;
}

bool IpcWatchdog::validatePointers(IpcDiagnostics& diag) {
    IpcHeader* hdr = ringBuffer_->getHeader();
    
    // 读取指针值
    uint32_t reqHead = hdr->requestHead.load(std::memory_order_acquire);
    uint32_t reqTail = hdr->requestTail.load(std::memory_order_acquire);
    uint32_t respHead = hdr->responseHead.load(std::memory_order_acquire);
    uint32_t respTail = hdr->responseTail.load(std::memory_order_acquire);
    
    // 保存快照
    diag.requestHead = reqHead;
    diag.requestTail = reqTail;
    diag.responseHead = respHead;
    diag.responseTail = respTail;
    
    // 检查请求环指针有效性
    if (reqHead >= IPC_REQUEST_RING_SIZE || reqTail >= IPC_REQUEST_RING_SIZE) {
        diag.errorCode = 20;
        std::snprintf(diag.errorMessage, sizeof(diag.errorMessage),
                      "Request ring pointers out of range: head=%u, tail=%u, size=%zu",
                      reqHead, reqTail, IPC_REQUEST_RING_SIZE);
        diag.status = IpcHealthStatus::CORRUPTED;
        return false;
    }
    
    // 检查响应环指针有效性
    if (respHead >= IPC_RESPONSE_RING_SIZE || respTail >= IPC_RESPONSE_RING_SIZE) {
        diag.errorCode = 21;
        std::snprintf(diag.errorMessage, sizeof(diag.errorMessage),
                      "Response ring pointers out of range: head=%u, tail=%u, size=%zu",
                      respHead, respTail, IPC_RESPONSE_RING_SIZE);
        diag.status = IpcHealthStatus::CORRUPTED;
        return false;
    }
    
    return true;
}

// ============================================================================
// 软重启实现
// ============================================================================

bool IpcWatchdog::performSoftReset() {
    if (!ringBuffer_ || !ringBuffer_->isInitialized()) {
        return false;
    }
    
    IpcHeader* hdr = ringBuffer_->getHeader();
    if (!hdr) {
        return false;
    }
    
    // 记录软重启
    {
        std::lock_guard<std::mutex> lock(diagMutex_);
        diagnostics_.softResets++;
    }
    
    // 重置指针到安全状态
    // 策略: 将所有指针归零，丢弃所有待处理的请求和响应
    
    // 1. 首先重置 magic 为 0，阻止其他进程访问
    uint32_t oldMagic = hdr->magic;
    hdr->magic = 0;
    
    // 内存屏障
    std::atomic_thread_fence(std::memory_order_seq_cst);
    
    // 2. 重置请求环
    hdr->requestHead.store(0, std::memory_order_release);
    hdr->requestTail.store(0, std::memory_order_release);
    
    // 3. 重置响应环
    hdr->responseHead.store(0, std::memory_order_release);
    hdr->responseTail.store(0, std::memory_order_release);
    
    // 4. 恢复 magic
    std::atomic_thread_fence(std::memory_order_seq_cst);
    hdr->magic = oldMagic;
    
    return true;
}

// ============================================================================
// 重连实现
// ============================================================================

bool IpcWatchdog::performReconnect() {
    if (isServer_ || ipcName_.empty()) {
        return false;
    }
    
    // 记录重连尝试
    {
        std::lock_guard<std::mutex> lock(diagMutex_);
        diagnostics_.reconnects++;
    }
    
    // 先检查是否有自定义重连回调
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        if (onReconnect_) {
            return onReconnect_();
        }
    }
    
    // 默认重连逻辑
    if (!ringBuffer_) {
        return false;
    }
    
    // 关闭现有连接
    ringBuffer_->close();
    
    // 等待一段时间后重连
    std::this_thread::sleep_for(std::chrono::milliseconds(config_.reconnectDelayMs));
    
    // 尝试重新连接
    return ringBuffer_->connect(ipcName_.c_str());
}

// ============================================================================
// 状态更新
// ============================================================================

void IpcWatchdog::updateStatus(IpcHealthStatus newStatus) {
    IpcHealthStatus oldStatus = status_.exchange(newStatus, std::memory_order_acq_rel);
    
    if (oldStatus != newStatus) {
        // 状态变化，触发回调
        std::lock_guard<std::mutex> lock(callbackMutex_);
        if (onHealthChange_) {
            onHealthChange_(oldStatus, newStatus);
        }
    }
}

// ============================================================================
// 时间工具
// ============================================================================

uint64_t IpcWatchdog::getCurrentTimeMs() const {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}

} // namespace ipc
} // namespace crust
