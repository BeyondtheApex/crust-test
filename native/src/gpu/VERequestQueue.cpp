/**
 * VERequestQueue 实现
 * 
 * SPSC 无锁队列，用于 Java 到 Native 的 VE 请求传递。
 */

#include "gpu/VERequestQueue.h"
#include <cstring>
#include <chrono>

namespace crust {

// ============================================================================
// 构造与析构
// ============================================================================

VERequestQueue::VERequestQueue(int32_t worldId, uint32_t capacity)
    : worldId_(worldId)
    , sharedMemory_(nullptr)
    , sharedMemorySize_(0)
    , header_(nullptr)
    , requests_(nullptr)
    , shouldStop_(false) {
    
    // 计算共享内存大小
    sharedMemorySize_ = CRUST_VE_QUEUE_HEADER_SIZE + capacity * CRUST_VE_REQUEST_SIZE;
    
    // 分配 64 字节对齐的共享内存
    #if defined(_WIN32)
        sharedMemory_ = _aligned_malloc(sharedMemorySize_, 64);
    #else
        if (posix_memalign(&sharedMemory_, 64, sharedMemorySize_) != 0) {
            sharedMemory_ = nullptr;
        }
    #endif
    
    if (!sharedMemory_) {
        throw std::runtime_error("Failed to allocate VE request queue memory");
    }
    
    // 清零内存
    std::memset(sharedMemory_, 0, sharedMemorySize_);
    
    // 设置指针
    header_ = reinterpret_cast<VEQueueHeader*>(sharedMemory_);
    requests_ = reinterpret_cast<VERequest*>(
        static_cast<uint8_t*>(sharedMemory_) + CRUST_VE_QUEUE_HEADER_SIZE);
    
    // 初始化 Header
    header_->writeIndex.store(0, std::memory_order_relaxed);
    header_->readIndex.store(0, std::memory_order_relaxed);
    header_->capacity = capacity;
    header_->worldId = worldId;
    header_->flags.store(CRUST_VE_QUEUE_FLAG_ACTIVE, std::memory_order_release);
}

VERequestQueue::~VERequestQueue() {
    stopProcessingThread();
    
    if (sharedMemory_) {
        #if defined(_WIN32)
            _aligned_free(sharedMemory_);
        #else
            free(sharedMemory_);
        #endif
        sharedMemory_ = nullptr;
    }
}

// ============================================================================
// 队列操作
// ============================================================================

bool VERequestQueue::hasPending() const {
    if (!header_) return false;
    
    uint32_t write = header_->writeIndex.load(std::memory_order_acquire);
    uint32_t read = header_->readIndex.load(std::memory_order_relaxed);
    return write != read;
}

size_t VERequestQueue::dequeue(VERequest* out, size_t maxCount) {
    if (!header_ || !requests_ || !out) return 0;
    
    uint32_t write = header_->writeIndex.load(std::memory_order_acquire);
    uint32_t read = header_->readIndex.load(std::memory_order_relaxed);
    
    if (write == read) {
        return 0; // 队列空
    }
    
    // 计算可读取数量
    uint32_t available = write - read;
    size_t count = (available < maxCount) ? available : maxCount;
    
    // 读取请求
    uint32_t capacity = header_->capacity;
    for (size_t i = 0; i < count; i++) {
        uint32_t idx = (read + i) % capacity;
        out[i] = requests_[idx];
    }
    
    // 更新读取索引
    header_->readIndex.store(read + static_cast<uint32_t>(count), std::memory_order_release);
    
    return count;
}

bool VERequestQueue::isActive() const {
    if (!header_) return false;
    uint32_t flags = header_->flags.load(std::memory_order_acquire);
    return (flags & CRUST_VE_QUEUE_FLAG_ACTIVE) && 
           !(flags & CRUST_VE_QUEUE_FLAG_SHUTDOWN);
}

// ============================================================================
// 后台线程管理
// ============================================================================

void VERequestQueue::startProcessingThread(
        std::function<void(const std::vector<VERequest>&)> processCallback) {
    
    if (processingThread_) {
        return; // 已在运行
    }
    
    processCallback_ = std::move(processCallback);
    shouldStop_.store(false, std::memory_order_release);
    
    processingThread_ = std::make_unique<std::thread>([this]() {
        processingLoop();
    });
}

void VERequestQueue::stopProcessingThread() {
    if (!processingThread_) return;
    
    // 设置停止标志
    shouldStop_.store(true, std::memory_order_release);
    header_->flags.fetch_or(CRUST_VE_QUEUE_FLAG_SHUTDOWN, std::memory_order_release);
    
    // 等待线程结束
    if (processingThread_->joinable()) {
        processingThread_->join();
    }
    processingThread_.reset();
}

// ============================================================================
// 后台线程主循环
// ============================================================================

void VERequestQueue::processingLoop() {
    // 批量读取缓冲区
    constexpr size_t BATCH_SIZE = 64;
    std::vector<VERequest> batch;
    batch.reserve(BATCH_SIZE);
    VERequest buffer[BATCH_SIZE];
    
    while (!shouldStop_.load(std::memory_order_acquire)) {
        // 尝试批量读取请求
        size_t count = dequeue(buffer, BATCH_SIZE);
        
        if (count > 0) {
            // 收集到批次
            batch.clear();
            for (size_t i = 0; i < count; i++) {
                batch.push_back(buffer[i]);
            }
            
            // 调用处理回调
            if (processCallback_) {
                processCallback_(batch);
            }
        } else {
            // 队列空，短暂休眠避免忙等待
            // 使用 1ms 休眠，在高吞吐量和低延迟之间平衡
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }
}

} // namespace crust
