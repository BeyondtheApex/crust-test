/**
 * VERequestQueue - VE 请求队列 (Java 直接写入，Native 后台线程读取)
 * 
 * 设计原则：
 * 1. Java 通过 FFM 直接写入请求队列 (无函数调用开销)
 * 2. Native 后台线程轮询队列，批量收集请求
 * 3. GPU 执行 VE 计算
 * 4. 结果直接写入 ChunkColumn.veResult_ (16 bytes LightweightVEResult)
 * 5. 设置 veResult_.flags |= VE_FLAG_VALID
 * 6. Java 读取 veResult_.flags & VE_FLAG_VALID 判断完成 (无 FFM 调用)
 * 
 * 内存布局：见 crust_memory_layout.h 中的 VE Queue 常量
 */

#ifndef CRUST_VE_REQUEST_QUEUE_H
#define CRUST_VE_REQUEST_QUEUE_H

#include "crust_memory_layout.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <functional>
#include <vector>

namespace crust {

// 前向声明
class ChunkColumn;
class World;

/**
 * VE 请求结构 (16 bytes, 对应 Java 写入格式)
 */
struct alignas(16) VERequest {
    int32_t chunkX;         // [0x00] Chunk X 坐标
    int32_t chunkZ;         // [0x04] Chunk Z 坐标
    uint64_t columnPtr;     // [0x08] ChunkColumn 内存地址
    
    VERequest() : chunkX(0), chunkZ(0), columnPtr(0) {}
    VERequest(int32_t x, int32_t z, uint64_t ptr) 
        : chunkX(x), chunkZ(z), columnPtr(ptr) {}
};

static_assert(sizeof(VERequest) == CRUST_VE_REQUEST_SIZE, 
    "VERequest size mismatch with memory layout");

/**
 * VE 队列 Header (64 bytes, cache-line aligned)
 */
struct alignas(64) VEQueueHeader {
    std::atomic<uint32_t> writeIndex;   // [0x00] Java 写入位置
    std::atomic<uint32_t> readIndex;    // [0x04] Native 读取位置
    uint32_t capacity;                  // [0x08] 队列容量
    int32_t worldId;                    // [0x0C] 世界 ID
    std::atomic<uint32_t> flags;        // [0x10] 状态标志
    uint8_t reserved[44];               // [0x14-0x3F] 对齐填充
    
    VEQueueHeader() 
        : writeIndex(0), readIndex(0), capacity(0), worldId(-1), flags(0) {
        std::memset(reserved, 0, sizeof(reserved));
    }
};

static_assert(sizeof(VEQueueHeader) == CRUST_VE_QUEUE_HEADER_SIZE,
    "VEQueueHeader size mismatch with memory layout");

/**
 * VE 请求队列 - Per-World 实例
 * 
 * 使用 SPSC (Single Producer Single Consumer) 无锁队列
 * - Producer: Java 线程 (通过 FFM 直接写入)
 * - Consumer: Native 后台线程
 */
class VERequestQueue {
public:
    /**
     * 创建队列
     * @param worldId 世界 ID
     * @param capacity 队列容量 (建议 1024)
     */
    VERequestQueue(int32_t worldId, uint32_t capacity = CRUST_VE_QUEUE_DEFAULT_CAPACITY);
    ~VERequestQueue();
    
    // 禁止拷贝
    VERequestQueue(const VERequestQueue&) = delete;
    VERequestQueue& operator=(const VERequestQueue&) = delete;
    
    // ========================================================================
    // 队列访问
    // ========================================================================
    
    /**
     * 获取共享内存基地址 (暴露给 Java FFM)
     */
    void* getSharedMemory() { return sharedMemory_; }
    
    /**
     * 获取共享内存大小
     */
    size_t getSharedMemorySize() const { return sharedMemorySize_; }
    
    /**
     * 检查队列是否有待处理请求
     */
    bool hasPending() const;
    
    /**
     * 批量获取待处理请求 (由 Native 后台线程调用)
     * @param out 输出请求数组
     * @param maxCount 最大获取数量
     * @return 实际获取的请求数量
     */
    size_t dequeue(VERequest* out, size_t maxCount);
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    /**
     * 启动后台处理线程
     * @param processCallback 请求处理回调
     */
    void startProcessingThread(std::function<void(const std::vector<VERequest>&)> processCallback);
    
    /**
     * 停止后台线程
     */
    void stopProcessingThread();
    
    /**
     * 队列是否激活
     */
    bool isActive() const;
    
private:
    int32_t worldId_;
    
    // 共享内存 (Header + Request Array)
    void* sharedMemory_;
    size_t sharedMemorySize_;
    
    // 直接访问指针 (指向 sharedMemory_ 内部)
    VEQueueHeader* header_;
    VERequest* requests_;
    
    // 后台处理线程
    std::unique_ptr<std::thread> processingThread_;
    std::atomic<bool> shouldStop_;
    
    // 处理回调
    std::function<void(const std::vector<VERequest>&)> processCallback_;
    
    // 后台线程主循环
    void processingLoop();
};

} // namespace crust

#endif // CRUST_VE_REQUEST_QUEUE_H
