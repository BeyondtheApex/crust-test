/**
 * SharedDirtyTracker - 共享内存友好的脏状态追踪器
 * 
 * 设计特点：
 * - 预分配固定容量，无需动态扩展
 * - 使用位图存储，每个 Section 占 1 bit
 * - 完全基于偏移寻址，跨进程可读
 * - 原子操作保证线程安全
 * 
 * 内存布局：
 * ┌─────────────────────────────────────────────────────┐
 * │ SharedDirtyHeader (64 bytes)                         │
 * │   - magic, version, regionCount, maxRegions          │
 * │   - dirtyStats[DirtyType] 每类型脏计数               │
 * ├─────────────────────────────────────────────────────┤
 * │ RegionEntry[MAX_REGIONS] (固定大小表)                 │
 * │   - rx, rz, bitmapOffset, valid                      │
 * ├─────────────────────────────────────────────────────┤
 * │ BitmapData (预分配的位图区域)                         │
 * │   - 每 Region 每 DirtyType 一个位图                  │
 * └─────────────────────────────────────────────────────┘
 * 
 * Region 设计：
 * - 每个 Region 覆盖 32×32 Chunks = 512×512 Sections (X/Z)
 * - Y 方向: 32 Sections (-8 到 +23)
 * - 每 Region 位图大小: 512 × 32 × 512 = 8M bits = 1MB
 *   → 太大！改用 32×32 chunks = 32×24×32 sections = 24K bits = 3KB
 */

#ifndef CRUST_SHARED_DIRTY_TRACKER_H
#define CRUST_SHARED_DIRTY_TRACKER_H

#include <cstdint>
#include <cstddef>
#include <atomic>

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace crust {
namespace sync {

// ============================================================================
// 平台兼容的位操作
// ============================================================================

inline int countTrailingZeros64(uint64_t x) {
#ifdef _MSC_VER
    unsigned long index;
    _BitScanForward64(&index, x);
    return static_cast<int>(index);
#else
    return __builtin_ctzll(x);
#endif
}

// ============================================================================
// 常量定义
// ============================================================================

constexpr uint32_t DIRTY_TRACKER_MAGIC = 0x44495254;  // "DIRT"
constexpr uint32_t DIRTY_TRACKER_VERSION = 1;

// Region 配置
constexpr int REGION_CHUNK_SIZE = 32;    // 每 Region 32×32 chunks
constexpr int SECTION_Y_MIN = -8;        // Section Y 最小值
constexpr int SECTION_Y_MAX = 23;        // Section Y 最大值
constexpr int SECTION_Y_COUNT = SECTION_Y_MAX - SECTION_Y_MIN + 1;  // 32

// 每 Region 的 Section 数量: 32×32×32 = 32768
constexpr int SECTIONS_PER_REGION = REGION_CHUNK_SIZE * REGION_CHUNK_SIZE * SECTION_Y_COUNT;

// 位图大小 (bytes): 32768 bits = 4096 bytes = 4KB
constexpr size_t REGION_BITMAP_SIZE = (SECTIONS_PER_REGION + 7) / 8;

// 容量配置
constexpr size_t MAX_DIRTY_REGIONS = 256;   // 最多 256 个 Region
constexpr size_t MAX_DIRTY_TYPES = 8;       // 最多 8 种脏类型

// 总内存预算: 256 × 4KB × 8 = 8MB (保守估计，实际按需使用)
constexpr size_t DIRTY_BITMAP_TOTAL_SIZE = MAX_DIRTY_REGIONS * REGION_BITMAP_SIZE * MAX_DIRTY_TYPES;

// ============================================================================
// 脏标记类型
// ============================================================================

enum class SharedDirtyType : uint8_t {
    UNSAVED = 0,            // 需要保存到磁盘
    LIGHT_AFFECTED = 1,     // 光照已更新
    MESH_DIRTY = 2,         // 网格需要重建
    NEEDS_REBUILD = 3,      // 需要重建（通用）
    PENDING_GENERATION = 4, // 等待生成
    GENERATING = 5,         // 正在生成
    USER_MARK_1 = 6,        // 用户自定义标记 1
    USER_MARK_2 = 7,        // 用户自定义标记 2
    
    COUNT = 8               // 最大类型数
};

// ============================================================================
// RegionEntry - Region 表项 (32 bytes)
// ============================================================================

struct alignas(32) RegionEntry {
    int32_t rx;                        // Region X 坐标
    int32_t rz;                        // Region Z 坐标
    uint32_t bitmapOffset;             // 位图相对于 bitmapData 的偏移
    std::atomic<uint8_t> valid;        // 是否有效 (1=有效, 0=未分配)
    uint8_t reserved[19];              // 填充到 32 bytes
    
    RegionEntry() : rx(0), rz(0), bitmapOffset(0), valid(0) {
        for (auto& b : reserved) b = 0;
    }
};

static_assert(sizeof(RegionEntry) == 32, "RegionEntry must be 32 bytes");

// ============================================================================
// SharedDirtyHeader - 共享内存头部 (64 bytes)
// ============================================================================

struct alignas(64) SharedDirtyHeader {
    uint32_t magic;                              // 魔数
    uint32_t version;                            // 版本
    std::atomic<uint32_t> regionCount;           // 已分配 Region 数量
    uint32_t maxRegions;                         // 最大 Region 数量
    
    // 每种类型的脏 Section 计数
    std::atomic<uint32_t> dirtyStats[MAX_DIRTY_TYPES];
    
    // 填充到 64 bytes
    uint8_t reserved[64 - 16 - MAX_DIRTY_TYPES * 4];
};

static_assert(sizeof(SharedDirtyHeader) == 64, "SharedDirtyHeader must be 64 bytes");

// ============================================================================
// SharedDirtyTracker - 脏状态追踪器
// ============================================================================

class SharedDirtyTracker {
public:
    SharedDirtyTracker() = default;
    ~SharedDirtyTracker() = default;
    
    // 禁止拷贝
    SharedDirtyTracker(const SharedDirtyTracker&) = delete;
    SharedDirtyTracker& operator=(const SharedDirtyTracker&) = delete;
    
    // ========================================================================
    // 初始化
    // ========================================================================
    
    /**
     * 在共享内存中初始化 (主进程调用)
     * @param baseAddress 共享内存基地址
     * @return 是否成功
     */
    bool initialize(void* baseAddress);
    
    /**
     * 附加到已存在的共享内存 (GUI/调试进程调用)
     * @param baseAddress 共享内存基地址
     * @param readOnly 是否只读
     * @return 是否成功
     */
    bool attach(void* baseAddress, bool readOnly = true);
    
    /**
     * 分离共享内存 (GUI/调试进程断开连接时调用)
     * 清除内部指针，防止访问无效内存
     */
    void detach();
    
    /**
     * 获取所需的共享内存大小
     */
    static size_t getRequiredSize();
    
    // ========================================================================
    // 标记操作
    // ========================================================================
    
    /**
     * 标记 Section 为脏
     * @return true 如果是新标记 (之前未标记)
     */
    bool markDirty(SharedDirtyType type, int sx, int sy, int sz);
    
    /**
     * 批量标记 Section 为脏
     * @param positions 打包的坐标数组 (使用 packSectionPos)
     * @param count 坐标数量
     * @return 新标记的数量
     */
    int markDirtyBulk(SharedDirtyType type, const int64_t* positions, int count);
    
    /**
     * 标记 Section 为干净
     */
    void markClean(SharedDirtyType type, int sx, int sy, int sz);
    
    /**
     * 清除指定类型的所有脏标记
     */
    void clearType(SharedDirtyType type);
    
    /**
     * 清除所有脏标记
     */
    void clearAll();
    
    // ========================================================================
    // 查询操作
    // ========================================================================
    
    /**
     * 查询 Section 是否为脏
     */
    bool isDirty(SharedDirtyType type, int sx, int sy, int sz) const;
    
    /**
     * 获取指定类型的脏 Section 数量
     */
    uint32_t getDirtyCount(SharedDirtyType type) const;
    
    /**
     * 批量查询 64 个连续 Section 的脏状态
     * @param sx 起始 Section X (必须是 64 的倍数)
     * @return 64 bit 掩码，每 bit 对应一个 Section
     */
    uint64_t getDirtyMask64(SharedDirtyType type, int sx, int sy, int sz) const;
    
    /**
     * 遍历所有脏 Section
     * @param callback 回调函数 (sx, sy, sz) -> bool (返回 false 停止遍历)
     * @return 遍历的脏 Section 数量
     */
    template<typename Callback>
    int forEachDirty(SharedDirtyType type, Callback callback) const;
    
    // ========================================================================
    // 坐标工具
    // ========================================================================
    
    /**
     * 打包 Section 坐标为 int64_t
     */
    static int64_t packSectionPos(int sx, int sy, int sz);
    
    /**
     * 解包坐标
     */
    static void unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz);
    
    // ========================================================================
    // 访问器
    // ========================================================================
    
    bool isInitialized() const { return header_ != nullptr; }
    bool isReadOnly() const { return readOnly_; }
    uint32_t getRegionCount() const;
    
    /**
     * 获取头部指针 (用于 GUI 读取)
     */
    const SharedDirtyHeader* getHeader() const { return header_; }
    
    /**
     * 获取 Region 表 (用于 GUI 读取)
     */
    const RegionEntry* getRegionTable() const { return regionTable_; }

private:
    // ========================================================================
    // 内部方法
    // ========================================================================
    
    /**
     * 获取或创建 Region
     * @return Region 指针，失败返回 nullptr
     */
    RegionEntry* getOrCreateRegion(int rx, int rz);
    
    /**
     * 查找 Region (不创建)
     */
    const RegionEntry* findRegion(int rx, int rz) const;
    RegionEntry* findRegion(int rx, int rz);
    
    /**
     * 获取位图指针
     */
    uint64_t* getBitmap(const RegionEntry* region, SharedDirtyType type);
    const uint64_t* getBitmap(const RegionEntry* region, SharedDirtyType type) const;
    
    /**
     * 计算 Section 在位图中的 bit 索引
     */
    static int computeBitIndex(int localSx, int localSy, int localSz);
    
    /**
     * Section 坐标转 Region 坐标
     */
    static void sectionToRegion(int sx, int sz, int& rx, int& rz, int& localSx, int& localSz);
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    SharedDirtyHeader* header_ = nullptr;
    RegionEntry* regionTable_ = nullptr;
    uint8_t* bitmapData_ = nullptr;
    bool readOnly_ = false;
};

// ============================================================================
// 模板实现
// ============================================================================

template<typename Callback>
int SharedDirtyTracker::forEachDirty(SharedDirtyType type, Callback callback) const {
    if (!header_) return 0;
    
    int count = 0;
    uint32_t regionCount = header_->regionCount.load(std::memory_order_acquire);
    
    for (uint32_t i = 0; i < regionCount; ++i) {
        const RegionEntry& region = regionTable_[i];
        if (!region.valid.load(std::memory_order_acquire)) continue;
        
        const uint64_t* bitmap = getBitmap(&region, type);
        if (!bitmap) continue;
        
        // 遍历位图
        for (int wordIdx = 0; wordIdx < SECTIONS_PER_REGION / 64; ++wordIdx) {
            uint64_t word = bitmap[wordIdx];
            if (word == 0) continue;
            
            // 遍历每个 bit
            while (word) {
                int bitPos = countTrailingZeros64(word);  // 找到最低的 1
                word &= word - 1;  // 清除最低的 1
                
                int bitIndex = wordIdx * 64 + bitPos;
                int localSz = bitIndex % REGION_CHUNK_SIZE;
                int localSy = (bitIndex / REGION_CHUNK_SIZE) % SECTION_Y_COUNT;
                int localSx = bitIndex / (REGION_CHUNK_SIZE * SECTION_Y_COUNT);
                
                int sx = region.rx * REGION_CHUNK_SIZE + localSx;
                int sy = localSy + SECTION_Y_MIN;
                int sz = region.rz * REGION_CHUNK_SIZE + localSz;
                
                if (!callback(sx, sy, sz)) {
                    return count;
                }
                ++count;
            }
        }
    }
    
    return count;
}

} // namespace sync
} // namespace crust

#endif // CRUST_SHARED_DIRTY_TRACKER_H
