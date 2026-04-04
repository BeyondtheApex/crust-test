/**
 * @file BeardifierSubmitRing.h
 * @brief Beardifier 異步提交環形緩衝區
 *
 * =============================================================================
 * 設計概述
 * =============================================================================
 *
 * 獨立的 SPSC (Single-Producer / Single-Consumer) 環形緩衝區：
 * - **Producer**: Java 通過 FFM 寫入結構數據 (Rigid[] + Junction[])
 * - **Consumer**: C++ GpuPipelineExecutor PrepThread 輪詢讀取
 *
 * 與 GpuGenRequestRing 並行工作，實現兩階段異步調度：
 * 1. GpuGenRequest 提交 chunk 生成 (sectionMask + beardifierMask)
 *    → GPU 按 NORMAL 生成所有 section
 * 2. Java 準備好結構數據 → 寫入 BeardifierSubmitRing
 *    → GPU 用 NORMAL_WITH_STRUCT 重算受影響的 section
 *    → 覆蓋回已有的 SectionData
 *    → chunk 標記 COMPLETE
 *
 * =============================================================================
 * 共享記憶體布局
 * =============================================================================
 *
 * [BeardifierRingHeader (64B)] + [BeardifierSlot[capacity] (slotSize each)]
 *
 * Java 端通過 crust_beardifierRingAddress() 取得基地址，
 * 然後按偏移寫入 header 和 slot 數據。
 *
 * =============================================================================
 */

#pragma once

#include "crust_core.h"
#include "gpu/SectionBatchQueue.h" // BeardifierRigid, BeardifierJunction, BeardifierChunkData
#include <atomic>
#include <cstdint>
#include <cstring>

namespace crust
{
  namespace scheduler
  {

    // ============================================================================
    // 常量
    // ============================================================================

    /// 默認 slot 數據區大小 (4KB，足以容納 ~90 個 Rigid + ~80 個 Junction)
    constexpr uint32_t BEARDIFIER_DEFAULT_SLOT_DATA_SIZE = 4096;

    /// 默認環形緩衝區容量
    constexpr uint32_t BEARDIFIER_DEFAULT_RING_CAPACITY = 256;

    /// Slot 對齊要求
    constexpr uint32_t BEARDIFIER_SLOT_ALIGNMENT = 64;

    // ============================================================================
    // BeardifierSlotHeader — 每個 Slot 的固定頭部 (32 bytes)
    // ============================================================================

    /**
     * Java 寫入的 Beardifier 數據 slot 頭部。
     *
     * 布局:
     * [0x00] chunkX, chunkZ          (8B)  — 目標 chunk 坐標
     * [0x08] requestId               (4B)  — 對應的原始 GpuGenRequest.requestId
     * [0x0C] affectedSectionMask     (4B)  — 受 Beardifier 影響的 section 掩碼
     * [0x10] rigidCount              (4B)  — Rigid 結構件數量
     * [0x14] junctionCount           (4B)  — Junction 數量
     * [0x18] totalDataBytes          (4B)  — data[] 中實際使用的字節數
     * [0x1C] status                  (4B)  — slot 狀態
     */
    struct BeardifierSlotHeader
    {
      int32_t chunkX;
      int32_t chunkZ;
      uint32_t requestId;
      uint32_t affectedSectionMask;
      uint32_t rigidCount;
      uint32_t junctionCount;
      uint32_t totalDataBytes;
      uint32_t status; ///< 0=EMPTY, 1=PENDING, 2=CLAIMED

      /// Slot 狀態值
      enum Status : uint32_t
      {
        SLOT_EMPTY = 0,
        SLOT_PENDING = 1,
        SLOT_CLAIMED = 2
      };

      BeardifierSlotHeader()
      {
        std::memset(this, 0, sizeof(BeardifierSlotHeader));
      }
    };

    static_assert(sizeof(BeardifierSlotHeader) == 32, "BeardifierSlotHeader must be 32 bytes");

    // ============================================================================
    // BeardifierRingHeader — 環形緩衝區控制頭 (64 bytes)
    // ============================================================================

    struct alignas(64) BeardifierRingHeader
    {
      std::atomic<uint32_t> writeIndex; ///< [0x00] Java 寫入位置
      std::atomic<uint32_t> readIndex;  ///< [0x04] C++ 讀取位置
      uint32_t capacity;                ///< [0x08] Slot 數量
      int32_t worldId;                  ///< [0x0C] 世界 ID
      uint32_t slotSize;                ///< [0x10] 每個 slot 的完整大小 (header + data)
      uint32_t slotDataSize;            ///< [0x14] 每個 slot 的 data 區大小
      uint32_t flags;                   ///< [0x18] 狀態標誌
      uint32_t padding;                 ///< [0x1C]
      uint8_t reserved[32];             ///< [0x20-0x3F]

      /// 標誌位
      enum Flags : uint32_t
      {
        FLAG_ACTIVE = 0x01,
        FLAG_SHUTDOWN = 0x02
      };

      BeardifierRingHeader()
      {
        std::memset(this, 0, sizeof(BeardifierRingHeader));
      }
    };

    static_assert(sizeof(BeardifierRingHeader) == 64, "BeardifierRingHeader must be 64 bytes");

    // ============================================================================
    // BeardifierSubmitRing — SPSC 環形緩衝區管理
    // ============================================================================

    class BeardifierSubmitRing
    {
    public:
      /// @param worldId    世界 ID
      /// @param capacity   slot 數量 (建議 256)
      /// @param slotDataSize 每個 slot 的 data 區大小 (建議 4096)
      BeardifierSubmitRing(int32_t worldId,
                           uint32_t capacity = BEARDIFIER_DEFAULT_RING_CAPACITY,
                           uint32_t slotDataSize = BEARDIFIER_DEFAULT_SLOT_DATA_SIZE);
      ~BeardifierSubmitRing();

      // 禁止拷貝
      BeardifierSubmitRing(const BeardifierSubmitRing &) = delete;
      BeardifierSubmitRing &operator=(const BeardifierSubmitRing &) = delete;

      /// 共享記憶體基地址 (暴露給 Java FFM)
      void *getSharedMemory() { return sharedMemory_; }
      size_t getSharedMemorySize() const { return sharedMemorySize_; }

      /// Header 指針
      BeardifierRingHeader *getHeader() { return header_; }

      /// 是否有待處理的 slot
      bool hasPending() const;

      /// 待處理數量
      uint32_t getPendingCount() const;

      /// 認領一批待處理的 slot (推進 claimIndex，不推進 readIndex)
      /// @param outHeaders 輸出 slot header 指針數組
      /// @param outDataPtrs 輸出 slot data 區指針數組
      /// @param maxCount 最多取幾個
      /// @return 實際認領數量
      size_t claimBatch(BeardifierSlotHeader **outHeaders,
                        const uint8_t **outDataPtrs,
                        size_t maxCount);

      /// 推進 readIndex (完成處理後調用)
      void advanceRead(uint32_t count);

      /// 重置 claimIndex
      void resetClaim();

      /// 是否啟用
      bool isActive() const;

      /// 關閉
      void shutdown();

      /// 取得 slot 的 data 區指針 (根據 slot 索引)
      const uint8_t *getSlotData(uint32_t slotIndex) const;

      /// 取得 slot header 指針 (根據 slot 索引)
      BeardifierSlotHeader *getSlotHeader(uint32_t slotIndex) const;

    private:
      void *sharedMemory_ = nullptr;
      size_t sharedMemorySize_ = 0;
      BeardifierRingHeader *header_ = nullptr;
      uint8_t *slotsBase_ = nullptr; ///< 第一個 slot 的起始地址

      /// PrepThread 認領進度
      std::atomic<uint32_t> claimIndex_{0};
    };

  } // namespace scheduler
} // namespace crust
