/**
 * BeardifierSubmitRing.cpp — Beardifier 異步提交環形緩衝區實現
 */

#include "scheduler/BeardifierSubmitRing.h"
#include "Logger.h"

#include <algorithm>
#include <cstdlib>

namespace crust
{
  namespace scheduler
  {

    static constexpr const char *LOG_CAT = "BeardifierRing";

    BeardifierSubmitRing::BeardifierSubmitRing(
        int32_t worldId,
        uint32_t capacity,
        uint32_t slotDataSize)
    {
      // 每個 slot 的完整大小 = header + data，對齊到 BEARDIFIER_SLOT_ALIGNMENT
      uint32_t rawSlotSize = sizeof(BeardifierSlotHeader) + slotDataSize;
      uint32_t slotSize = (rawSlotSize + BEARDIFIER_SLOT_ALIGNMENT - 1)
                          & ~(BEARDIFIER_SLOT_ALIGNMENT - 1);

      // 總共享記憶體: Header (64B) + Slot[capacity]
      sharedMemorySize_ = sizeof(BeardifierRingHeader) + capacity * slotSize;

      // 64 字節對齊分配
#ifdef _WIN32
      sharedMemory_ = _aligned_malloc(sharedMemorySize_, 64);
#else
      if (posix_memalign(&sharedMemory_, 64, sharedMemorySize_) != 0)
      {
        sharedMemory_ = nullptr;
      }
#endif

      if (!sharedMemory_)
      {
        LOG_ERROR(LOG_CAT, "Failed to allocate ring buffer: {} bytes", sharedMemorySize_);
        return;
      }

      std::memset(sharedMemory_, 0, sharedMemorySize_);

      // 設置指針
      header_ = reinterpret_cast<BeardifierRingHeader *>(sharedMemory_);
      slotsBase_ = static_cast<uint8_t *>(sharedMemory_) + sizeof(BeardifierRingHeader);

      // 初始化 header
      header_->writeIndex.store(0, std::memory_order_relaxed);
      header_->readIndex.store(0, std::memory_order_relaxed);
      header_->capacity = capacity;
      header_->worldId = worldId;
      header_->slotSize = slotSize;
      header_->slotDataSize = slotDataSize;
      header_->flags = BeardifierRingHeader::FLAG_ACTIVE;

      LOG_INFO(LOG_CAT,
               "Ring created: world={}, capacity={}, slotSize={} (data={}), totalSize={}",
               worldId, capacity, slotSize, slotDataSize, sharedMemorySize_);
    }

    BeardifierSubmitRing::~BeardifierSubmitRing()
    {
      shutdown();
      if (sharedMemory_)
      {
#ifdef _WIN32
        _aligned_free(sharedMemory_);
#else
        free(sharedMemory_);
#endif
        sharedMemory_ = nullptr;
      }
    }

    bool BeardifierSubmitRing::hasPending() const
    {
      if (!header_)
        return false;
      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t c = claimIndex_.load(std::memory_order_relaxed);
      return w != c;
    }

    uint32_t BeardifierSubmitRing::getPendingCount() const
    {
      if (!header_)
        return 0;
      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t c = claimIndex_.load(std::memory_order_relaxed);
      uint32_t cap = header_->capacity;
      return w >= c ? w - c : cap - c + w;
    }

    size_t BeardifierSubmitRing::claimBatch(
        BeardifierSlotHeader **outHeaders,
        const uint8_t **outDataPtrs,
        size_t maxCount)
    {
      if (!header_ || !slotsBase_ || !outHeaders || !outDataPtrs)
        return 0;

      uint32_t w = header_->writeIndex.load(std::memory_order_acquire);
      uint32_t c = claimIndex_.load(std::memory_order_relaxed);

      if (w == c)
        return 0;

      uint32_t cap = header_->capacity;
      uint32_t available = w >= c ? w - c : cap - c + w;
      size_t count = std::min(static_cast<size_t>(available), maxCount);
      uint32_t slotSize = header_->slotSize;

      for (size_t i = 0; i < count; ++i)
      {
        uint32_t idx = (c + static_cast<uint32_t>(i)) % cap;
        uint8_t *slotPtr = slotsBase_ + idx * slotSize;
        outHeaders[i] = reinterpret_cast<BeardifierSlotHeader *>(slotPtr);
        outDataPtrs[i] = slotPtr + sizeof(BeardifierSlotHeader);
      }

      claimIndex_.store((c + static_cast<uint32_t>(count)) % cap,
                        std::memory_order_release);
      return count;
    }

    void BeardifierSubmitRing::advanceRead(uint32_t count)
    {
      if (!header_)
        return;
      uint32_t r = header_->readIndex.load(std::memory_order_relaxed);
      header_->readIndex.store(
          (r + count) % header_->capacity,
          std::memory_order_release);
    }

    void BeardifierSubmitRing::resetClaim()
    {
      if (!header_)
        return;
      claimIndex_.store(header_->readIndex.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
    }

    bool BeardifierSubmitRing::isActive() const
    {
      return header_ && (header_->flags & BeardifierRingHeader::FLAG_ACTIVE);
    }

    void BeardifierSubmitRing::shutdown()
    {
      if (header_)
        header_->flags = BeardifierRingHeader::FLAG_SHUTDOWN;
    }

    const uint8_t *BeardifierSubmitRing::getSlotData(uint32_t slotIndex) const
    {
      if (!slotsBase_ || !header_ || slotIndex >= header_->capacity)
        return nullptr;
      return slotsBase_ + slotIndex * header_->slotSize + sizeof(BeardifierSlotHeader);
    }

    BeardifierSlotHeader *BeardifierSubmitRing::getSlotHeader(uint32_t slotIndex) const
    {
      if (!slotsBase_ || !header_ || slotIndex >= header_->capacity)
        return nullptr;
      return reinterpret_cast<BeardifierSlotHeader *>(
          slotsBase_ + slotIndex * header_->slotSize);
    }

  } // namespace scheduler
} // namespace crust
