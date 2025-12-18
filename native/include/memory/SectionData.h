/**
 * SectionData - 对齐的 Section 内存布局
 * 
 * 设计目标:
 * 1. 64字节缓存行对齐 - 减少内存碎片，优化 SIMD
 * 2. 连续内存布局 - Header + BlockData + LightData 一体
 * 3. 复杂对象外挂 - NBT/Entity 通过 complex_id 索引
 * 4. 零拷贝 FFM 访问 - Java 可直接读写
 * 5. 乐观并发控制 - 版本号机制实现无锁读取
 * 6. Biome 快速路径 - 单一生物群系优化
 * 
 * 内存布局 (总大小: 12352 字节，64字节对齐):
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ SectionHeader (64 字节，缓存行对齐)                              │
 * │  [0x00] LODHeader          (12 字节) - 计数器和摘要              │
 * │  [0x0C] state              (1 字节)  - SectionState             │
 * │  [0x0D] flags              (1 字节)  - 标志位 (SectionFlags)    │
 * │  [0x0E] biome_palette_size (2 字节)  - 生物群系调色板大小        │
 * │  [0x10] complex_id         (4 字节)  - 复杂数据索引 (NBT/Entity)│
 * │  [0x14] light_flags        (1 字节)  - 光照标志                 │
 * │  [0x15] sky_light_valid    (1 字节)  - 天空光有效               │
 * │  [0x16] block_light_valid  (1 字节)  - 方块光有效               │
 * │  [0x17] reserved1          (1 字节)  - 保留                     │
 * │  [0x18] timestamp          (8 字节)  - 最后修改时间戳            │
 * │  [0x20] checksum           (4 字节)  - 数据校验和               │
 * │  [0x24] version            (4 字节)  - 乐观并发版本号 (atomic)  │
 * │         └─ 奇数=写入中, 偶数=稳定                                │
 * │  [0x28] dominant_biome_id  (2 字节)  - 主导生物群系 ID          │
 * │  [0x2A] reserved2          (2 字节)  - 保留                     │
 * │  [0x2C] reserved[20]       (20 字节) - 保留对齐到64字节          │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ BlockData (8192 字节 = 4096 × uint16_t)                         │
 * │  [0x40 - 0x203F] 方块状态ID数组，Y-Z-X 排列                      │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ LightData (4096 字节 = 2 × 2048)                                │
 * │  [0x2040 - 0x283F] BlockLight (2048 字节，nibble)               │
 * │  [0x2840 - 0x303F] SkyLight   (2048 字节，nibble)               │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ Padding (64 字节对齐填充)                                        │
 * └─────────────────────────────────────────────────────────────────┘
 * 
 * 乐观并发控制使用方式:
 *   1. 读取: v1 = version; 读取数据; v2 = version;
 *      if (v1 == v2 && (v1 & 1) == 0) 读取成功
 *   2. 写入: beginWrite(); 修改数据; endWrite();
 * 
 * Biome 快速路径:
 *   - 如果 biome_palette_size == 1，直接读 dominant_biome_id
 *   - 否则需要通过 complex_id 查找完整 biome 调色板
 */

#ifndef CRUST_SECTION_DATA_H
#define CRUST_SECTION_DATA_H

#include "crust_core.h"  // SECTION_SIZE, SECTION_VOLUME
#include "LODHeader.h"
#include "GlobalComplexDataStore.h"
#include <cstdint>
#include <cstring>
#include <atomic>

namespace crust {

// ============================================================================
// SectionState - Section 状态机（在此定义避免循环依赖）
// ============================================================================

enum class SectionState : uint8_t {
    EMPTY,        // 全空气, blocks=nullptr
    UNIFORM,      // 单一方块, 指向共享池
    LOD_ONLY,     // 只有 LODHeader
    INFLATED,     // 完整数据
    SHARED_REF    // 引用计数共享 (未来)
};

// ============================================================================
// 常量定义
// ============================================================================

// SECTION_SIZE 和 SECTION_VOLUME 已在 crust_core.h 定义

/** 内存布局常量 */
constexpr size_t SECTION_HEADER_SIZE = 64;           // 头部大小 (缓存行对齐)
constexpr size_t SECTION_BLOCK_DATA_SIZE = 8192;     // 方块数据 = 4096 × 2
constexpr size_t SECTION_LIGHT_DATA_SIZE = 4096;     // 光照数据 = 2048 × 2
constexpr size_t SECTION_BLOCK_LIGHT_SIZE = 2048;    // 方块光
constexpr size_t SECTION_SKY_LIGHT_SIZE = 2048;      // 天空光
constexpr size_t SECTION_ALIGNMENT = 64;             // 64字节缓存行对齐

/** 计算总大小 (对齐到64字节) */
constexpr size_t SECTION_TOTAL_RAW = SECTION_HEADER_SIZE + SECTION_BLOCK_DATA_SIZE + SECTION_LIGHT_DATA_SIZE;
constexpr size_t SECTION_TOTAL_SIZE = ((SECTION_TOTAL_RAW + SECTION_ALIGNMENT - 1) / SECTION_ALIGNMENT) * SECTION_ALIGNMENT;

/** 偏移量常量 (供 FFM 使用) */
namespace SectionOffsets {
    // Header 内偏移
    constexpr size_t LOD_HEADER = 0x00;
    constexpr size_t STATE = 0x0C;
    constexpr size_t FLAGS = 0x0D;
    constexpr size_t BIOME_PALETTE_SIZE = 0x0E;
    constexpr size_t COMPLEX_ID = 0x10;
    constexpr size_t LIGHT_FLAGS = 0x14;
    constexpr size_t SKY_LIGHT_VALID = 0x15;
    constexpr size_t BLOCK_LIGHT_VALID = 0x16;
    constexpr size_t TIMESTAMP = 0x18;
    constexpr size_t CHECKSUM = 0x20;
    constexpr size_t VERSION = 0x24;           // 并发版本号
    constexpr size_t DOMINANT_BIOME_ID = 0x28; // 主导 biome
    
    // 数据区偏移
    constexpr size_t BLOCK_DATA = SECTION_HEADER_SIZE;  // 0x40
    constexpr size_t BLOCK_LIGHT = BLOCK_DATA + SECTION_BLOCK_DATA_SIZE;  // 0x2040
    constexpr size_t SKY_LIGHT = BLOCK_LIGHT + SECTION_BLOCK_LIGHT_SIZE;  // 0x2840
}

/** 标志位定义 */
namespace SectionFlags {
    constexpr uint8_t DIRTY = 0x01;              // 需要同步到 Java
    constexpr uint8_t NEEDS_LIGHT_UPDATE = 0x02; // 需要光照更新
    constexpr uint8_t NEEDS_RENDER = 0x04;       // 需要重新渲染
    constexpr uint8_t COMPRESSED = 0x08;         // 数据已压缩 (LOD模式)
    constexpr uint8_t HAS_BLOCK_ENTITIES = 0x10; // 包含方块实体
    constexpr uint8_t HAS_ENTITIES = 0x20;       // 包含实体
}

// INVALID_COMPLEX_ID 已在 GlobalComplexDataStore.h 中定义

// ============================================================================
// SectionHeader - 64字节对齐的头部结构
// ============================================================================

/**
 * Section 头部 (64 字节)
 * 
 * 包含所有元数据，紧凑排列以利用缓存行
 */
#pragma pack(push, 1)
struct alignas(64) SectionHeader {
    // ========== LOD 摘要 (12 字节) ==========
    LODHeader lod;                    // [0x00] 计数器和渲染摘要
    
    // ========== 状态信息 (4 字节) ==========
    uint8_t state;                    // [0x0C] SectionState 枚举值
    uint8_t flags;                    // [0x0D] 标志位 (SectionFlags)
    uint16_t biome_palette_size;      // [0x0E] 生物群系调色板大小
    
    // ========== 复杂数据索引 (4 字节) ==========
    uint32_t complex_id;              // [0x10] 指向 GlobalComplexDataStore
    
    // ========== 光照信息 (4 字节) ==========
    uint8_t light_flags;              // [0x14] 光照状态标志
    uint8_t sky_light_valid;          // [0x15] 天空光是否有效 (0=无效)
    uint8_t block_light_valid;        // [0x16] 方块光是否有效 (0=无效)
    uint8_t reserved1;                // [0x17] 保留
    
    // ========== 时间戳 (8 字节) ==========
    uint64_t timestamp;               // [0x18] 最后修改时间 (纳秒)
    
    // ========== 校验 (4 字节) ==========
    uint32_t checksum;                // [0x20] CRC32 校验和
    
    // ========== 并发控制 (4 字节) ==========
    // 乐观并发版本号：
    // - 奇数 = 正在写入中
    // - 偶数 = 数据稳定
    // 读取时: v1 = version; 读数据; v2 = version; if (v1 == v2 && v1 % 2 == 0) 成功
    std::atomic<uint32_t> version;    // [0x24] 乐观锁版本号
    
    // ========== Biome 信息 (4 字节) ==========
    uint16_t dominant_biome_id;       // [0x28] 主导生物群系 ID
                                      // 如果 biome_palette_size == 1，直接读这个
    uint16_t reserved2;               // [0x2A] 保留
    
    // ========== 保留 (20 字节) ==========
    uint8_t reserved[20];             // [0x2C-0x3F] 对齐到64字节
    
    // ========== 方法 ==========
    
    /** 初始化为空 Section */
    void initEmpty() {
        lod = LODHeader();
        state = static_cast<uint8_t>(SectionState::EMPTY);
        flags = 0;
        biome_palette_size = 1;  // 默认单一 biome
        complex_id = INVALID_COMPLEX_ID;
        light_flags = 0;
        sky_light_valid = 0;
        block_light_valid = 0;
        reserved1 = 0;
        timestamp = 0;
        checksum = 0;
        version.store(0, std::memory_order_relaxed);  // 初始版本 0 (偶数=稳定)
        dominant_biome_id = 0;  // 默认 plains (ID 需要从 Java 设置)
        reserved2 = 0;
        std::memset(reserved, 0, sizeof(reserved));
    }
    
    /** 检查是否有复杂数据 */
    bool hasComplexData() const {
        return complex_id != INVALID_COMPLEX_ID;
    }
    
    /** 检查脏标记 */
    bool isDirty() const { return flags & SectionFlags::DIRTY; }
    void markDirty() { flags |= SectionFlags::DIRTY; }
    void clearDirty() { flags &= ~SectionFlags::DIRTY; }
    
    /** 检查是否需要光照更新 */
    bool needsLightUpdate() const { return flags & SectionFlags::NEEDS_LIGHT_UPDATE; }
    void markNeedsLightUpdate() { flags |= SectionFlags::NEEDS_LIGHT_UPDATE; }
    void clearNeedsLightUpdate() { flags &= ~SectionFlags::NEEDS_LIGHT_UPDATE; }
    
    // ========== 乐观并发控制 ==========
    
    /** 开始写入（版本号变为奇数） */
    void beginWrite() {
        version.fetch_add(1, std::memory_order_acquire);
    }
    
    /** 结束写入（版本号变为偶数） */
    void endWrite() {
        version.fetch_add(1, std::memory_order_release);
    }
    
    /** 获取当前版本号 */
    uint32_t getVersion() const {
        return version.load(std::memory_order_acquire);
    }
    
    /** 检查版本是否稳定（偶数） */
    static bool isStable(uint32_t v) {
        return (v & 1) == 0;
    }
    
    // ========== Biome 快捷访问 ==========
    
    /** 是否只有单一 biome（可以直接读 dominant_biome_id） */
    bool hasSingleBiome() const {
        return biome_palette_size <= 1;
    }
    
    /** 获取 biome（单一时直接返回 dominant，否则需要查 complex_id） */
    uint16_t getBiome() const {
        return dominant_biome_id;
    }
};
#pragma pack(pop)

// 编译时检查
static_assert(sizeof(SectionHeader) == 64, "SectionHeader must be exactly 64 bytes");
static_assert(alignof(SectionHeader) == 64, "SectionHeader must be 64-byte aligned");

// ============================================================================
// SectionData - 完整的 Section 内存块
// ============================================================================

/**
 * 完整的 Section 数据块
 * 
 * 这是一个 POD 结构，可以直接通过 FFM 访问
 * 总大小: 12352 字节 (12.0625 KB)
 */
struct alignas(64) SectionData {
    // Header (64 字节)
    SectionHeader header;
    
    // 方块数据 (8192 字节)
    uint16_t blocks[SECTION_VOLUME];
    
    // 方块光照 (2048 字节，每方块 4 bits)
    uint8_t block_light[SECTION_BLOCK_LIGHT_SIZE];
    
    // 天空光照 (2048 字节，每方块 4 bits)
    uint8_t sky_light[SECTION_SKY_LIGHT_SIZE];
    
    // ========== 方块访问方法 ==========
    
    /** 计算方块索引 */
    static inline int getIndex(int x, int y, int z) {
        return (y << 8) | (z << 4) | x;  // y*256 + z*16 + x
    }
    
    /** 获取方块 ID */
    uint16_t getBlock(int x, int y, int z) const {
        return blocks[getIndex(x, y, z)];
    }
    
    /** 设置方块 ID */
    void setBlock(int x, int y, int z, uint16_t blockId) {
        blocks[getIndex(x, y, z)] = blockId;
    }
    
    // ========== 光照访问方法 ==========
    
    /** 获取方块光照 (0-15) */
    uint8_t getBlockLight(int x, int y, int z) const {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        return (block_light[byteIdx] >> (nibbleIdx * 4)) & 0x0F;
    }
    
    /** 设置方块光照 (0-15) */
    void setBlockLight(int x, int y, int z, uint8_t level) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        uint8_t mask = 0x0F << (nibbleIdx * 4);
        block_light[byteIdx] = (block_light[byteIdx] & ~mask) | ((level & 0x0F) << (nibbleIdx * 4));
    }
    
    /** 获取天空光照 (0-15) */
    uint8_t getSkyLight(int x, int y, int z) const {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        return (sky_light[byteIdx] >> (nibbleIdx * 4)) & 0x0F;
    }
    
    /** 设置天空光照 (0-15) */
    void setSkyLight(int x, int y, int z, uint8_t level) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        uint8_t mask = 0x0F << (nibbleIdx * 4);
        sky_light[byteIdx] = (sky_light[byteIdx] & ~mask) | ((level & 0x0F) << (nibbleIdx * 4));
    }
    
    // ========== 初始化方法 ==========
    
    /** 初始化为空 Section (全空气，全亮) */
    void initEmpty() {
        header.initEmpty();
        std::memset(blocks, 0, sizeof(blocks));
        std::memset(block_light, 0, sizeof(block_light));
        // 天空光默认最亮 (15 = 0xFF 每 nibble)
        std::memset(sky_light, 0xFF, sizeof(sky_light));
        header.sky_light_valid = 1;
        header.block_light_valid = 1;
    }
    
    /** 填充单一方块 */
    void fill(uint16_t blockId) {
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            blocks[i] = blockId;
        }
        header.markDirty();
    }
};

// 编译时检查
static_assert(sizeof(SectionData) == SECTION_TOTAL_SIZE || sizeof(SectionData) <= 12416, 
              "SectionData size unexpected");
static_assert(alignof(SectionData) == 64, "SectionData must be 64-byte aligned");

} // namespace crust

#endif // CRUST_SECTION_DATA_H
