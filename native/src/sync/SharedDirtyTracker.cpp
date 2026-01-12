/**
 * SharedDirtyTracker.cpp - 共享内存脏状态追踪器实现
 */

#include "sync/SharedDirtyTracker.h"
#include <cstring>
#include <algorithm>

#ifdef _MSC_VER
#include <intrin.h>

// MSVC 使用 _BitScanForward64
inline int ctz64(uint64_t x) {
    unsigned long index;
    _BitScanForward64(&index, x);
    return static_cast<int>(index);
}

// MSVC 原子操作兼容
inline uint64_t atomic_fetch_or_u64(volatile uint64_t* ptr, uint64_t val) {
    return _InterlockedOr64(reinterpret_cast<volatile long long*>(ptr), static_cast<long long>(val));
}

inline uint64_t atomic_fetch_and_u64(volatile uint64_t* ptr, uint64_t val) {
    return _InterlockedAnd64(reinterpret_cast<volatile long long*>(ptr), static_cast<long long>(val));
}

#else
#define ctz64(x) __builtin_ctzll(x)
#define atomic_fetch_or_u64(ptr, val) __atomic_fetch_or(ptr, val, __ATOMIC_ACQ_REL)
#define atomic_fetch_and_u64(ptr, val) __atomic_fetch_and(ptr, val, __ATOMIC_ACQ_REL)
#endif

namespace crust {
namespace sync {

// ============================================================================
// 静态方法
// ============================================================================

size_t SharedDirtyTracker::getRequiredSize() {
    // Header + RegionTable + BitmapData
    return sizeof(SharedDirtyHeader) 
         + sizeof(RegionEntry) * MAX_DIRTY_REGIONS
         + DIRTY_BITMAP_TOTAL_SIZE;
}

int64_t SharedDirtyTracker::packSectionPos(int sx, int sy, int sz) {
    // sx: 22位, sy: 8位 (偏移128), sz: 22位
    int64_t syOffset = static_cast<int64_t>(sy + 128) & 0xFF;
    return (static_cast<int64_t>(sx) & 0x3FFFFF) |
           (syOffset << 22) |
           ((static_cast<int64_t>(sz) & 0x3FFFFF) << 30);
}

void SharedDirtyTracker::unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz) {
    sx = static_cast<int32_t>((packed << 42) >> 42);  // 符号扩展 22 位
    sy = static_cast<int32_t>((packed >> 22) & 0xFF) - 128;
    sz = static_cast<int32_t>((packed << 12) >> 42);  // 符号扩展 22 位
}

void SharedDirtyTracker::sectionToRegion(int sx, int sz, int& rx, int& rz, int& localSx, int& localSz) {
    // Region 坐标 (每 Region 32 chunks = 32 sections on X/Z)
    rx = sx >> 5;  // sx / 32
    rz = sz >> 5;  // sz / 32
    
    // 本地坐标 (0-31)
    localSx = sx & 31;
    localSz = sz & 31;
    
    // 处理负坐标
    if (sx < 0 && localSx != 0) {
        rx -= 1;
        localSx += REGION_CHUNK_SIZE;
    }
    if (sz < 0 && localSz != 0) {
        rz -= 1;
        localSz += REGION_CHUNK_SIZE;
    }
}

int SharedDirtyTracker::computeBitIndex(int localSx, int localSy, int localSz) {
    // 布局: [sx][sy][sz] -> sx * (Y_COUNT * CHUNK_SIZE) + sy * CHUNK_SIZE + sz
    return localSx * (SECTION_Y_COUNT * REGION_CHUNK_SIZE) 
         + localSy * REGION_CHUNK_SIZE 
         + localSz;
}

// ============================================================================
// 初始化
// ============================================================================

bool SharedDirtyTracker::initialize(void* baseAddress) {
    if (!baseAddress) return false;
    
    header_ = static_cast<SharedDirtyHeader*>(baseAddress);
    regionTable_ = reinterpret_cast<RegionEntry*>(
        static_cast<uint8_t*>(baseAddress) + sizeof(SharedDirtyHeader)
    );
    bitmapData_ = reinterpret_cast<uint8_t*>(regionTable_) 
                + sizeof(RegionEntry) * MAX_DIRTY_REGIONS;
    readOnly_ = false;
    
    // 初始化 Header
    header_->magic = DIRTY_TRACKER_MAGIC;
    header_->version = DIRTY_TRACKER_VERSION;
    header_->regionCount.store(0, std::memory_order_release);
    header_->maxRegions = MAX_DIRTY_REGIONS;
    
    for (size_t i = 0; i < MAX_DIRTY_TYPES; ++i) {
        header_->dirtyStats[i].store(0, std::memory_order_release);
    }
    
    // 清零 Region 表
    std::memset(regionTable_, 0, sizeof(RegionEntry) * MAX_DIRTY_REGIONS);
    
    // 清零位图数据
    std::memset(bitmapData_, 0, DIRTY_BITMAP_TOTAL_SIZE);
    
    return true;
}

bool SharedDirtyTracker::attach(void* baseAddress, bool readOnly) {
    if (!baseAddress) return false;
    
    header_ = static_cast<SharedDirtyHeader*>(baseAddress);
    
    // 验证魔数
    if (header_->magic != DIRTY_TRACKER_MAGIC) {
        header_ = nullptr;
        return false;
    }
    
    // 验证版本
    if (header_->version != DIRTY_TRACKER_VERSION) {
        header_ = nullptr;
        return false;
    }
    
    regionTable_ = reinterpret_cast<RegionEntry*>(
        static_cast<uint8_t*>(baseAddress) + sizeof(SharedDirtyHeader)
    );
    bitmapData_ = reinterpret_cast<uint8_t*>(regionTable_) 
                + sizeof(RegionEntry) * MAX_DIRTY_REGIONS;
    readOnly_ = readOnly;
    
    return true;
}

void SharedDirtyTracker::detach() {
    header_ = nullptr;
    regionTable_ = nullptr;
    bitmapData_ = nullptr;
    readOnly_ = false;
}

// ============================================================================
// Region 管理
// ============================================================================

const RegionEntry* SharedDirtyTracker::findRegion(int rx, int rz) const {
    if (!header_) return nullptr;
    
    uint32_t count = header_->regionCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < count; ++i) {
        const RegionEntry& r = regionTable_[i];
        if (r.valid.load(std::memory_order_acquire) && r.rx == rx && r.rz == rz) {
            return &r;
        }
    }
    return nullptr;
}

RegionEntry* SharedDirtyTracker::findRegion(int rx, int rz) {
    return const_cast<RegionEntry*>(
        static_cast<const SharedDirtyTracker*>(this)->findRegion(rx, rz)
    );
}

RegionEntry* SharedDirtyTracker::getOrCreateRegion(int rx, int rz) {
    if (!header_ || readOnly_) return nullptr;
    
    // 先尝试查找
    RegionEntry* existing = findRegion(rx, rz);
    if (existing) return existing;
    
    // 分配新 Region
    uint32_t idx = header_->regionCount.fetch_add(1, std::memory_order_acq_rel);
    if (idx >= MAX_DIRTY_REGIONS) {
        header_->regionCount.fetch_sub(1, std::memory_order_release);
        return nullptr;  // 已满
    }
    
    // 初始化 Region
    RegionEntry& region = regionTable_[idx];
    region.rx = rx;
    region.rz = rz;
    region.bitmapOffset = static_cast<uint32_t>(
        idx * REGION_BITMAP_SIZE * static_cast<size_t>(SharedDirtyType::COUNT)
    );
    
    // 清零该 Region 的位图
    uint8_t* regionBitmap = bitmapData_ + region.bitmapOffset;
    std::memset(regionBitmap, 0, REGION_BITMAP_SIZE * static_cast<size_t>(SharedDirtyType::COUNT));
    
    // 最后设置 valid 标志 (确保其他数据已写入)
    region.valid.store(1, std::memory_order_release);
    
    return &region;
}

uint64_t* SharedDirtyTracker::getBitmap(const RegionEntry* region, SharedDirtyType type) {
    if (!region || !bitmapData_) return nullptr;
    
    size_t offset = region->bitmapOffset + 
                    static_cast<size_t>(type) * REGION_BITMAP_SIZE;
    return reinterpret_cast<uint64_t*>(bitmapData_ + offset);
}

const uint64_t* SharedDirtyTracker::getBitmap(const RegionEntry* region, SharedDirtyType type) const {
    return const_cast<SharedDirtyTracker*>(this)->getBitmap(region, type);
}

// ============================================================================
// 标记操作
// ============================================================================

bool SharedDirtyTracker::markDirty(SharedDirtyType type, int sx, int sy, int sz) {
    if (!header_ || readOnly_) return false;
    if (sy < SECTION_Y_MIN || sy > SECTION_Y_MAX) return false;
    
    int rx, rz, localSx, localSz;
    sectionToRegion(sx, sz, rx, rz, localSx, localSz);
    
    RegionEntry* region = getOrCreateRegion(rx, rz);
    if (!region) return false;
    
    int localSy = sy - SECTION_Y_MIN;
    int bitIndex = computeBitIndex(localSx, localSy, localSz);
    
    uint64_t* bitmap = getBitmap(region, type);
    if (!bitmap) return false;
    
    int wordIdx = bitIndex / 64;
    int bitPos = bitIndex % 64;
    uint64_t mask = 1ULL << bitPos;
    
    // 原子设置位
    uint64_t old = atomic_fetch_or_u64(&bitmap[wordIdx], mask);
    
    if (!(old & mask)) {
        // 新标记，更新计数
        header_->dirtyStats[static_cast<size_t>(type)].fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

int SharedDirtyTracker::markDirtyBulk(SharedDirtyType type, const int64_t* positions, int count) {
    if (!header_ || readOnly_ || !positions || count <= 0) return 0;
    
    int newCount = 0;
    for (int i = 0; i < count; ++i) {
        int sx, sy, sz;
        unpackSectionPos(positions[i], sx, sy, sz);
        if (markDirty(type, sx, sy, sz)) {
            ++newCount;
        }
    }
    return newCount;
}

void SharedDirtyTracker::markClean(SharedDirtyType type, int sx, int sy, int sz) {
    if (!header_ || readOnly_) return;
    if (sy < SECTION_Y_MIN || sy > SECTION_Y_MAX) return;
    
    int rx, rz, localSx, localSz;
    sectionToRegion(sx, sz, rx, rz, localSx, localSz);
    
    RegionEntry* region = findRegion(rx, rz);
    if (!region) return;
    
    int localSy = sy - SECTION_Y_MIN;
    int bitIndex = computeBitIndex(localSx, localSy, localSz);
    
    uint64_t* bitmap = getBitmap(region, type);
    if (!bitmap) return;
    
    int wordIdx = bitIndex / 64;
    int bitPos = bitIndex % 64;
    uint64_t mask = 1ULL << bitPos;
    
    // 原子清除位
    uint64_t old = atomic_fetch_and_u64(&bitmap[wordIdx], ~mask);
    
    if (old & mask) {
        // 之前是脏的，现在清除了，减少计数
        header_->dirtyStats[static_cast<size_t>(type)].fetch_sub(1, std::memory_order_relaxed);
    }
}

void SharedDirtyTracker::clearType(SharedDirtyType type) {
    if (!header_ || readOnly_) return;
    
    uint32_t regionCount = header_->regionCount.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < regionCount; ++i) {
        RegionEntry& region = regionTable_[i];
        if (!region.valid.load(std::memory_order_acquire)) continue;
        
        uint64_t* bitmap = getBitmap(&region, type);
        if (bitmap) {
            std::memset(bitmap, 0, REGION_BITMAP_SIZE);
        }
    }
    
    header_->dirtyStats[static_cast<size_t>(type)].store(0, std::memory_order_release);
}

void SharedDirtyTracker::clearAll() {
    for (size_t i = 0; i < static_cast<size_t>(SharedDirtyType::COUNT); ++i) {
        clearType(static_cast<SharedDirtyType>(i));
    }
}

// ============================================================================
// 查询操作
// ============================================================================

bool SharedDirtyTracker::isDirty(SharedDirtyType type, int sx, int sy, int sz) const {
    if (!header_) return false;
    if (sy < SECTION_Y_MIN || sy > SECTION_Y_MAX) return false;
    
    int rx, rz, localSx, localSz;
    sectionToRegion(sx, sz, rx, rz, localSx, localSz);
    
    const RegionEntry* region = findRegion(rx, rz);
    if (!region) return false;
    
    int localSy = sy - SECTION_Y_MIN;
    int bitIndex = computeBitIndex(localSx, localSy, localSz);
    
    const uint64_t* bitmap = getBitmap(region, type);
    if (!bitmap) return false;
    
    int wordIdx = bitIndex / 64;
    int bitPos = bitIndex % 64;
    
    return (bitmap[wordIdx] & (1ULL << bitPos)) != 0;
}

uint32_t SharedDirtyTracker::getDirtyCount(SharedDirtyType type) const {
    if (!header_) return 0;
    return header_->dirtyStats[static_cast<size_t>(type)].load(std::memory_order_relaxed);
}

uint32_t SharedDirtyTracker::getRegionCount() const {
    if (!header_) return 0;
    return header_->regionCount.load(std::memory_order_relaxed);
}

uint64_t SharedDirtyTracker::getDirtyMask64(SharedDirtyType type, int sx, int sy, int sz) const {
    if (!header_) return 0;
    if (sy < SECTION_Y_MIN || sy > SECTION_Y_MAX) return 0;
    
    int rx, rz, localSx, localSz;
    sectionToRegion(sx, sz, rx, rz, localSx, localSz);
    
    const RegionEntry* region = findRegion(rx, rz);
    if (!region) return 0;
    
    int localSy = sy - SECTION_Y_MIN;
    int bitIndex = computeBitIndex(localSx, localSy, localSz);
    
    // 确保对齐到 64 位边界
    int wordIdx = bitIndex / 64;
    
    const uint64_t* bitmap = getBitmap(region, type);
    if (!bitmap) return 0;
    
    return bitmap[wordIdx];
}

} // namespace sync
} // namespace crust