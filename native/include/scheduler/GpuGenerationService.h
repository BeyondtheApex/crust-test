/**
 * GpuGenerationService.h — GPU 世界生成服務
 *
 * 作為 ServiceScheduler 的 IService 實現，在專用線程上運行。
 * Java 通過環形緩衝區寫入生成請求，Service 拣出並調用 WorldGenerator。
 *
 * 任務流:
 *   Java FFM write → GpuGenRequestRing → GpuGenerationService.onTick()
 *     → WorldGenerator.executeSections() → 結果寫入 native Section
 *     → request.status 設為 COMPLETE → Java 輪詢 status
 */

#ifndef CRUST_SCHEDULER_GPU_GENERATION_SERVICE_H
#define CRUST_SCHEDULER_GPU_GENERATION_SERVICE_H

#include "scheduler/IService.h"
#include "scheduler/ThreadStats.h"
#include "scheduler/BeardifierSubmitRing.h"
#include "gpu/SectionBatchSSBO.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// 前向聲明 pipeline executor
namespace crust
{
  namespace scheduler
  {
    class GpuPipelineExecutor;
  }
}

// 前向聲明，避免循環依賴
namespace crust
{
  namespace gpu
  {
    class WorldGenerator;
  } // namespace gpu
} // namespace crust

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // GpuGenRequest — 單個生成請求 (32 bytes, 32-byte aligned)
    // ============================================================================

    /**
     * Java 寫入的 chunk 生成請求。
     *
     * 指定一個 chunk 列和需要生成的 section 遮罩:
     * - sectionMask:     bit i = 1 表示 section (minSectionY + i) 需要生成
     * - beardifierMask:  bit i = 1 表示該 section 有 Beardifier 結構數據
     * - columnAddr:      ChunkColumn* 裸指針 (Java 通過 FFM 取得)
     * - priority:        排序用優先級 (0=URGENT, 1=HIGH, 2=NORMAL, 3=LOW)
     * - playerDistance:  到最近玩家的 Chebyshev 距離
     * - unlockValue:     已完成 NOISE 的鄰居數 (用於下游解鎖排序)
     *
     * 生命週期安全: ChunkColumn 使用延遲釋放機制 — 當 GPU 正在處理
     * 某個 column 時，即使 Java 側卸載了對應 chunk，該 column 的內存
     * 也不會被歸還到池中，直到 GPU 完成所有引用該 column 的請求。
     */
    struct alignas(32) GpuGenRequest
    {
      int32_t chunkX;          // [0x00] Chunk X
      int32_t chunkZ;          // [0x04] Chunk Z
      uint32_t sectionMask;    // [0x08] 需生成的 section 位遮罩 (24 bits)
      uint32_t beardifierMask; // [0x0C] 有 Beardifier 的 section 位遮罩
      uint64_t columnAddr;     // [0x10] ChunkColumn* 裸指針 (延遲釋放保證有效)
      uint16_t requestId;      // [0x18] 請求 ID (Java 用來追蹤)
      uint8_t priority;        // [0x1A] 優先級: 0=URGENT, 1=HIGH, 2=NORMAL, 3=LOW
      uint8_t status;          // [0x1B] 狀態: 0=空, 1=待處理, 2=處理中, 3=完成, 4=錯誤
      uint16_t playerDistance; // [0x1C] 到最近玩家的 Chebyshev 距離
      uint16_t unlockValue;    // [0x1E] 已完成 NOISE 的鄰居數 (下游解鎖排序)

      GpuGenRequest()
      {
        std::memset(this, 0, sizeof(GpuGenRequest));
      }
    };

    static_assert(sizeof(GpuGenRequest) == 32,
                  "GpuGenRequest must be 32 bytes");

    // (flags 已移除，priority 現在是請求結構的一部分)

    // ============================================================================
    // GpuGenRequest status 值 (寫在 GpuGenRequest.status 欄位, uint8_t)
    // ============================================================================

    /// 空閒/未使用
    constexpr uint8_t GPU_GEN_STATUS_EMPTY = 0;
    /// 待處理 (Java 已寫入)
    constexpr uint8_t GPU_GEN_STATUS_PENDING = 1;
    /// 正在處理 (Native 已拾取)
    constexpr uint8_t GPU_GEN_STATUS_PROCESSING = 2;
    /// 完成
    constexpr uint8_t GPU_GEN_STATUS_COMPLETE = 3;
    /// 錯誤
    constexpr uint8_t GPU_GEN_STATUS_ERROR = 4;
    /// 已取消 (Java 卸載 chunk 時設置)
    constexpr uint8_t GPU_GEN_STATUS_CANCELLED = 5;

    // ============================================================================
    // GpuGenRequest priority 值 (寫在 GpuGenRequest.priority 欄位)
    // ============================================================================

    /// 緊急: 下游嚴重飢餓
    constexpr uint8_t GPU_GEN_PRIORITY_URGENT = 0;
    /// 高: 玩家附近
    constexpr uint8_t GPU_GEN_PRIORITY_HIGH = 1;
    /// 正常
    constexpr uint8_t GPU_GEN_PRIORITY_NORMAL = 2;
    /// 低: 遠距預生成
    constexpr uint8_t GPU_GEN_PRIORITY_LOW = 3;

    // ============================================================================
    // GpuCompletionEvent — 完成通知事件 (16 bytes, Native → Java)
    // ============================================================================

    struct GpuCompletionEvent
    {
      int32_t chunkX;     // [0x00]
      int32_t chunkZ;     // [0x04]
      uint8_t status;     // [0x08] GPU_GEN_STATUS_COMPLETE or ERROR
      uint8_t _pad[3];    // [0x09-0x0B]
      uint32_t requestId; // [0x0C]
    };
    static_assert(sizeof(GpuCompletionEvent) == 16, "GpuCompletionEvent must be 16 bytes");

    // ============================================================================
    // GpuCompletionRingHeader — 完成環形緩衝區 header (64 bytes)
    // ============================================================================

    struct alignas(64) GpuCompletionRingHeader
    {
      std::atomic<uint32_t> writeIndex; // [0x00] Native 寫入位置
      std::atomic<uint32_t> readIndex;  // [0x04] Java 讀取位置
      uint32_t capacity;                // [0x08] 容量
      uint32_t flags;                   // [0x0C] 狀態標誌
      uint8_t reserved[48];             // [0x10-0x3F] 保留

      GpuCompletionRingHeader() { std::memset(this, 0, sizeof(*this)); }
    };
    static_assert(sizeof(GpuCompletionRingHeader) == 64, "Header must be 64 bytes");

    // ============================================================================
    // GpuCompletionRing — SPSC 完成環 (Native 寫 / Java 讀)
    // ============================================================================

    class GpuCompletionRing
    {
    public:
      GpuCompletionRing(uint32_t capacity);
      ~GpuCompletionRing();

      GpuCompletionRing(const GpuCompletionRing &) = delete;
      GpuCompletionRing &operator=(const GpuCompletionRing &) = delete;

      /// 推送完成事件 (Native 端調用, 線程安全: 單生產者)
      bool push(const GpuCompletionEvent &event);

      /// 批量推送
      size_t pushBatch(const GpuCompletionEvent *events, size_t count);

      /// 共享記憶體地址 (暴露給 Java FFM)
      void *getSharedMemory() { return memory_; }
      size_t getSharedMemorySize() const { return memorySize_; }

    private:
      void *memory_ = nullptr;
      size_t memorySize_ = 0;
      GpuCompletionRingHeader *header_ = nullptr;
      GpuCompletionEvent *events_ = nullptr;
    };

    // ============================================================================
    // GpuGenRingBuffer — 環形請求緩衝區 (Java 寫 / Native 讀)
    // ============================================================================

    /**
     * 環形緩衝區 header (64 bytes, cache-line aligned)
     */
    struct alignas(64) GpuGenRingHeader
    {
      std::atomic<uint32_t> writeIndex; // [0x00] Java 寫入位置
      std::atomic<uint32_t> readIndex;  // [0x04] Native 讀取位置
      uint32_t capacity;                // [0x08] 緩衝區容量
      uint32_t flags;                   // [0x0C] 狀態標誌
      int32_t worldId;                  // [0x10] 世界 ID
      int32_t minSectionY;              // [0x14] 世界最低 Section Y
      int32_t maxSectionY;              // [0x18] 世界最高 Section Y
      uint32_t padding;                 // [0x1C]

      // === Java 直讀時序數據 (原 reserved 區域) ===
      std::atomic<uint64_t> lastJobDurationUs; // [0x20] 上一批 batch 處理耗時 (μs)
      std::atomic<uint32_t> inflightCount;     // [0x28] 已 claim 但未完成的 chunk 數
      uint32_t reserved1;                      // [0x2C] 保留
      uint8_t reserved2[16];                   // [0x30-0x3F] 保留

      GpuGenRingHeader()
      {
        std::memset(this, 0, sizeof(GpuGenRingHeader));
      }
    };

    static_assert(sizeof(GpuGenRingHeader) == 64,
                  "GpuGenRingHeader must be 64 bytes");

    /// Ring buffer flag: 啟用
    constexpr uint32_t GPU_GEN_RING_ACTIVE = 0x01;
    /// Ring buffer flag: 關閉中
    constexpr uint32_t GPU_GEN_RING_SHUTDOWN = 0x02;

    // ============================================================================
    // GpuGenRequestRing — SPSC 環形緩衝區管理
    // ============================================================================

    /**
     * 管理請求環形緩衝區的分配和訪問。
     * Java 通過 FFM 獲取共享記憶體地址後直接寫入。
     */
    class GpuGenRequestRing
    {
    public:
      /// @param worldId 世界 ID
      /// @param capacity 請求容量 (建議 512 或 1024)
      /// @param minSectionY 最低 section Y
      /// @param maxSectionY 最高 section Y
      GpuGenRequestRing(int32_t worldId, uint32_t capacity,
                        int32_t minSectionY, int32_t maxSectionY);
      ~GpuGenRequestRing();

      // 禁止拷貝
      GpuGenRequestRing(const GpuGenRequestRing &) = delete;
      GpuGenRequestRing &operator=(const GpuGenRequestRing &) = delete;

      /// 共享記憶體基地址（暴露給 Java FFM）
      void *getSharedMemory() { return sharedMemory_; }
      size_t getSharedMemorySize() const { return sharedMemorySize_; }

      /// Header 指針（Java 可讀取 capacity, minSectionY 等）
      GpuGenRingHeader *getHeader() { return header_; }

      /// 是否有待處理請求
      bool hasPending() const;

      /// 待處理數量
      uint32_t getPendingCount() const;

      /// 取得待處理請求的指標 (in-place, 不推進 readIndex)
      /// @param outPtrs  輸出指標陣列
      /// @param maxCount 最多取幾個
      /// @return 實際可用數量
      size_t peekBatch(GpuGenRequest **outPtrs, size_t maxCount);

      /// 認領待處理請求 (推進 claimIndex, 不推進 readIndex)
      /// Pipeline 專用: PrepThread 呼叫此方法避免重複讀取。
      /// ReadbackThread 完成後才呼叫 advanceRead 推進 readIndex。
      /// @param outPtrs  輸出指標陣列
      /// @param maxCount 最多取幾個
      /// @return 實際認領數量
      size_t claimBatch(GpuGenRequest **outPtrs, size_t maxCount);

      /// 推進 readIndex (完成處理後調用)
      void advanceRead(uint32_t count);

      /// 重置 claimIndex 到當前 readIndex (用於恢復/重置場景)
      void resetClaim();

      /// 是否有未被認領的待處理條目
      bool hasUnclaimed() const;

      /// 是否啟用
      bool isActive() const;

      /// 關閉
      void shutdown();

    private:
      void *sharedMemory_ = nullptr;
      size_t sharedMemorySize_ = 0;
      GpuGenRingHeader *header_ = nullptr;
      GpuGenRequest *requests_ = nullptr;

      /// Pipeline 專用: PrepThread 認領進度 (介於 readIndex 和 writeIndex 之間)
      /// 不放在 shared memory header 中，因為 Java 端不需要此欄位。
      std::atomic<uint32_t> claimIndex_{0};
    };

    // ============================================================================
    // GpuGenWorldEntry — 每世界的 Ring + Generator 捆綁
    // ============================================================================

    struct GpuGenWorldEntry
    {
      int32_t worldId;
      gpu::WorldGenerator *generator = nullptr;
      std::unique_ptr<GpuGenRequestRing> ring;
      std::unique_ptr<GpuCompletionRing> completionRing; ///< 完成通知環 (Native → Java)
      std::unique_ptr<BeardifierSubmitRing> beardifierRing; ///< Beardifier 異步 ring (可選)
      std::atomic<uint64_t> totalProcessed{0};
      std::atomic<uint64_t> totalSections{0};
    };

    // ============================================================================
    // GpuGenerationService — GPU 生成服務 (IService 實現, 多世界)
    // ============================================================================

    /**
     * 在 ServiceScheduler 的單一專用線程上運行。
     * 輪詢所有已註冊世界的 ring buffer，分別呼叫對應的 WorldGenerator。
     *
     * 生命週期:
     *   1. 構造 (maxBatchSize)
     *   2. addWorld(worldId, generator, ring) — 可多次
     *   3. scheduler.registerDedicatedService() + scheduler.start()
     *   4. ... Java 寫 ring → onTick 處理 ...
     *   5. removeWorld(worldId) 或 scheduler.shutdown()
     *
     * 每次 onTick():
     *   for each world:
     *     peekBatch → 轉換 SectionRequest → executeSections → 標記 COMPLETE → advanceRead
     *
     * 流水線模式 (usePipeline=true):
     *   每個世界使用 GpuPipelineExecutor (3線程)，onTick 為空操作。
     *   PrepThread / GpuThread / ReadbackThread 自主運行。
     */
    class GpuGenerationService : public IService
    {
    public:
      /// @param maxBatchSize 每個世界每次 tick 最大處理請求數 (chunk columns)
      /// @param usePipeline true = 使用三線程流水線, false = 原始串行模式
      explicit GpuGenerationService(uint32_t maxBatchSize = gpu::SectionBatchLimits::MAX_COLUMNS_PER_BATCH, bool usePipeline = false);
      ~GpuGenerationService() override;

      // ====== 世界管理 (在服務啟動前/後皆可呼叫) ======

      /// 新增世界。ring + completionRing 所有權轉移。
      /// @param beardifierRing 可選的 Beardifier 異步 ring (所有權轉移)
      /// @return true 成功, false worldId 已存在或參數空
      bool addWorld(int32_t worldId,
                    gpu::WorldGenerator *generator,
                    std::unique_ptr<GpuGenRequestRing> ring,
                    std::unique_ptr<GpuCompletionRing> completionRing,
                    std::unique_ptr<BeardifierSubmitRing> beardifierRing = nullptr);

      /// 移除世界 (ring 隨之銷毀)
      void removeWorld(int32_t worldId);

      /// 取得指定世界的 ring (用於 API 暴露地址給 Java)
      GpuGenRequestRing *getRing(int32_t worldId);

      /// 取得指定世界的完成環 (用於 API 暴露地址給 Java)
      GpuCompletionRing *getCompletionRing(int32_t worldId);

      /// 取得指定世界的 Beardifier ring
      BeardifierSubmitRing *getBeardifierRing(int32_t worldId);

      // ====== IService 介面 ======

      const char *name() const override { return "GPU_Gen"; }
      void onStart() override;
      void onTick(float dt) override;
      void onStop() override;
      bool hasWork() const override;

      // ====== 統計 (per-world) ======

      uint64_t getTotalRequestsProcessed(int32_t worldId) const;
      uint64_t getTotalSectionsGenerated(int32_t worldId) const;

      /// 所有世界的合計
      uint64_t getTotalRequestsProcessed() const;
      uint64_t getTotalSectionsGenerated() const;

      // ====== 幀時序查詢 (流水線模式, 供 Java AdaptiveBatchScheduler) ======

      /// 最後 Job 處理耗時 (微秒)
      uint64_t getLastJobDurationUs() const;
      /// 自最後 Job 完成的空閒時間 (微秒)
      uint64_t getIdleDurationUs() const;
      /// 當前在飛行中的請求數
      uint64_t getInflightCount() const;

    private:
      void processWorld(GpuGenWorldEntry &entry);

      uint32_t maxBatchSize_;
      bool usePipeline_;
      std::vector<GpuGenRequest *> requestPtrs_;

      mutable std::mutex worldsMutex_;
      std::unordered_map<int32_t, std::shared_ptr<GpuGenWorldEntry>> worlds_;

      // 流水線執行器 (全局共用 3 線程, usePipeline_=true 時使用)
      std::unique_ptr<GpuPipelineExecutor> pipelineExecutor_;

      // 輪詢起始索引 (round-robin fairness)
      size_t roundRobinStart_ = 0;
    };

  } // namespace scheduler
} // namespace crust

#endif // CRUST_SCHEDULER_GPU_GENERATION_SERVICE_H
