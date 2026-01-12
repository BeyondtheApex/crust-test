/**
 * SectionData - 对齐的 Section 内存布局
 * 
 * 设计目标:
 * 1. 128字节缓存行对齐 - Header 包含元数据和 Biome 数据
 * 2. 连续内存布局 - Header + BlockData + LightData 一体
 * 3. 复杂对象外挂 - NBT/Entity 通过 complex_id 索引
 * 4. 零拷贝 FFM 访问 - Java 可直接读写
 * 5. 乐观并发控制 - 版本号机制实现无锁读取
 * 6. Biome 快速路径 - 单一生物群系优化
 * 
 * 内存布局 (总大小: 12416 字节，128字节对齐):
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ SectionHeader (128 字节，包含 Biome 数据)                        │
 * │  [0x00] state              (1 字节)  - SectionState             │
 * │  [0x01] reserved_01        (1 字节)  - 保留                     │
 * │  [0x02] biome_palette_size (2 字节)  - 生物群系调色板大小        │
 * │  [0x04] reserved_04        (4 字节)  - 保留 (原 complex_id)     │
 * │  [0x08] reserved_08        (1 字节)  - 保留                     │
 * │  [0x09] reserved_09        (1 字节)  - 保留                     │
 * │  [0x0A] reserved_0a        (1 字节)  - 保留                     │
 * │  [0x0B] biome_flags        (1 字节)  - Biome 标志位             │
 * │  [0x0C] timestamp          (8 字节)  - 最后修改时间戳            │
 * │  [0x14] checksum           (4 字节)  - 数据校验和               │
 * │  [0x18] version            (4 字节)  - 乐观并发版本号 (atomic)  │
 * │         └─ 奇数=写入中, 偶数=稳定                                │
 * │  [0x1C] dominant_biome_id  (2 字节)  - 主导生物群系 ID          │
 * │  [0x1E] reserved           (2 字节)  - 保留                     │
 * │  [0x20] biome_indices[64]  (64 字节) - Biome 采样点索引          │
 * │  [0x60] biome_palette[16]  (32 字节) - Biome 调色板 (uint16_t)  │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ BlockData (8192 字节 = 4096 × uint16_t)                         │
 * │  [0x80 - 0x207F] 方块状态ID数组，Y-Z-X 排列                      │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ LightData (4096 字节 = 2 × 2048)                                │
 * │  [0x2080 - 0x287F] BlockLight (2048 字节，nibble)               │
 * │  [0x2880 - 0x307F] SkyLight   (2048 字节，nibble)               │
 * └─────────────────────────────────────────────────────────────────┘
 * 
 * 注意: 脏标记系统已统一到：
 * - Section::flags_ (FLAG_UNSAVED, FLAG_NEEDS_LIGHT_UPDATE, FLAG_LIGHT_INITIALIZED)
 * - World::TypedDirtyTracker (PERSISTENCE, LIGHT_AFFECTED)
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
#include "ComplexDataConstants.h"  // INVALID_COMPLEX_ID
#include "LODHeader.h"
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
constexpr size_t SECTION_HEADER_SIZE = 128;          // 头部大小 (包含 Biome，128字节对齐)
constexpr size_t SECTION_BLOCK_DATA_SIZE = 8192;     // 方块数据 = 4096 × 2
constexpr size_t SECTION_LIGHT_DATA_SIZE = 4096;     // 光照数据 = 2048 × 2
constexpr size_t SECTION_BLOCK_LIGHT_SIZE = 2048;    // 方块光
constexpr size_t SECTION_SKY_LIGHT_SIZE = 2048;      // 天空光
constexpr size_t SECTION_ALIGNMENT = 128;            // 128字节对齐

/** Biome 数据常量 (已合并到 Header 中) */
constexpr size_t BIOME_SAMPLE_COUNT = 64;            // 4x4x4 = 64 个采样点
constexpr size_t BIOME_PALETTE_MAX_SIZE = 16;        // 最多 16 种 biome
constexpr size_t SECTION_BIOME_INDICES_SIZE = 64;    // biome_indices[64] (每点 1 字节索引)
constexpr size_t SECTION_BIOME_PALETTE_SIZE = 32;    // biome_palette[16] (每项 2 字节 ID)

/** 计算总大小 (对齐到128字节，Biome 已合并到 Header) */
constexpr size_t SECTION_TOTAL_RAW = SECTION_HEADER_SIZE + SECTION_BLOCK_DATA_SIZE + SECTION_LIGHT_DATA_SIZE;
constexpr size_t SECTION_TOTAL_SIZE = ((SECTION_TOTAL_RAW + SECTION_ALIGNMENT - 1) / SECTION_ALIGNMENT) * SECTION_ALIGNMENT;

/** 偏移量常量 (供 FFM 使用) */
namespace SectionOffsets {
    // Header 内偏移
    constexpr size_t STATE = 0x00;
    constexpr size_t FLAGS = 0x01;
    constexpr size_t BIOME_PALETTE_SIZE = 0x02;
    constexpr size_t COMPLEX_ID = 0x04;
    constexpr size_t LIGHT_FLAGS = 0x08;
    constexpr size_t SKY_LIGHT_VALID = 0x09;
    constexpr size_t BLOCK_LIGHT_VALID = 0x0A;
    constexpr size_t BIOME_FLAGS = 0x0B;
    constexpr size_t TIMESTAMP = 0x0C;
    constexpr size_t CHECKSUM = 0x14;
    constexpr size_t VERSION = 0x18;           // 并发版本号
    constexpr size_t DOMINANT_BIOME_ID = 0x1C; // 主导 biome
    constexpr size_t RESERVED = 0x1E;
    
    // Header 内 Biome 数据偏移（已合并到 Header 中）
    constexpr size_t BIOME_INDICES = 0x20;     // 64 字节
    constexpr size_t BIOME_PALETTE = 0x60;     // 32 字节
    
    // 数据区偏移（从 Header 后开始）
    constexpr size_t BLOCK_DATA = SECTION_HEADER_SIZE;  // 0x80 (128)
    constexpr size_t BLOCK_LIGHT = BLOCK_DATA + SECTION_BLOCK_DATA_SIZE;  // 0x2080
    constexpr size_t SKY_LIGHT = BLOCK_LIGHT + SECTION_BLOCK_LIGHT_SIZE;  // 0x2880
}

// 注意：SectionFlags 命名空间已废弃，所有脏标记统一使用：
// - Section::flags_ (FLAG_UNSAVED, FLAG_NEEDS_LIGHT_UPDATE, FLAG_LIGHT_INITIALIZED)
// - World::TypedDirtyTracker (PERSISTENCE, LIGHT_AFFECTED)

// INVALID_COMPLEX_ID 定义在 UnifiedComplexData.h 中，此处不再重复定义

// ============================================================================
// SectionHeader - 64字节对齐的头部结构
// ============================================================================

/**
 * Section 头部 (128 字节，包含 Biome 数据)
 * 
 * 合并元数据和 Biome 数据，节省 64 字节空间
 */
#pragma pack(push, 1)
struct alignas(128) SectionHeader {
    // ========== 状态信息 (4 字节) ==========
    uint8_t state;                    // [0x00] SectionState 枚举值
    uint8_t reserved_01;              // [0x01] 保留 (原 flags，已废弃)
    uint16_t biome_palette_size;      // [0x02] 生物群系调色板大小
    
    // ========== 保留 (4 字节) ==========
    uint32_t reserved_04;             // [0x04] 保留 (原 complex_id，现用 Section.unified_complex_id_)
    
    // ========== 光照信息 (4 字节) ==========
    uint8_t reserved_08;              // [0x08] 保留 (原 light_flags，已废弃)
    uint8_t reserved_09;              // [0x09] 保留 (原 sky_light_valid，已废弃)
    uint8_t reserved_0a;              // [0x0A] 保留 (原 block_light_valid，已废弃)
    uint8_t biome_flags;              // [0x0B] Biome 标志位
    
    // ========== 时间戳 (8 字节) ==========
    uint64_t timestamp;               // [0x0C] 最后修改时间 (纳秒)
    
    // ========== 校验 (4 字节) ==========
    uint32_t checksum;                // [0x14] CRC32 校验和
    
    // ========== 并发控制 (4 字节) ==========
    // 乐观并发版本号：
    // - 奇数 = 正在写入中
    // - 偶数 = 数据稳定
    // 读取时: v1 = version; 读数据; v2 = version; if (v1 == v2 && v1 % 2 == 0) 成功
    std::atomic<uint32_t> version;    // [0x18] 乐观锁版本号
    
    // ========== Biome 信息 (4 字节) ==========
    uint16_t dominant_biome_id;       // [0x1C] 主导生物群系 ID
                                      // 如果 biome_palette_size == 1，直接读这个
    uint16_t reserved;                // [0x1E] 保留
    
    // ========== Biome 数据 (96 字节，4x4x4 采样) ==========
    uint8_t biome_indices[BIOME_SAMPLE_COUNT];          // [0x20] 64 字节，每点索引到调色板
    uint16_t biome_palette[BIOME_PALETTE_MAX_SIZE];     // [0x60] 32 字节，最多 16 种 biome
    
    // ========== 方法 ==========
    
    /** 初始化为空 Section */
    void initEmpty() {
        state = static_cast<uint8_t>(SectionState::EMPTY);
        reserved_01 = 0;
        biome_palette_size = 1;  // 默认单一 biome
        reserved_04 = 0;  // 保留字段
        reserved_08 = 0;
        reserved_09 = 0;
        reserved_0a = 0;
        biome_flags = 0;
        timestamp = 0;
        checksum = 0;
        version.store(0, std::memory_order_relaxed);  // 初始版本 0 (偶数=稳定)
        dominant_biome_id = 0;  // 默认 plains (ID 需要从 Java 设置)
        reserved = 0;
        std::memset(biome_indices, 0, sizeof(biome_indices));
        std::memset(biome_palette, 0, sizeof(biome_palette));
    }
    
    // 注意：hasComplexData() 已删除
    // 请使用 Section::getUnifiedComplexId() != INVALID_COMPLEX_ID
    
    // 注意：isDirty/markDirty/needsLightUpdate 等方法已删除
    // 请使用 Section::flags_ 和 World::TypedDirtyTracker
    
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
static_assert(sizeof(SectionHeader) == 128, "SectionHeader must be exactly 128 bytes");
static_assert(alignof(SectionHeader) == 128, "SectionHeader must be 128-byte aligned");

// ============================================================================
// SectionData - 完整的 Section 内存块
// ============================================================================

/**
 * 完整的 Section 数据块
 * 
 * 这是一个 POD 结构，可以直接通过 FFM 访问
 * 总大小: 12416 字节 (节省 64 字节)
 */
struct alignas(128) SectionData {
    // Header (128 字节，包含 Biome 数据)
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
    
    // ========== Biome 访问方法 ==========
    
    /** 计算 biome 采样点索引 (4x4x4 网格) */
    static inline int getBiomeIndex(int x, int y, int z) {
        // x, y, z 是 biome 坐标 (0-3)，不是方块坐标
        return (y << 4) | (z << 2) | x;  // y*16 + z*4 + x
    }
    
    /** 从方块坐标获取 biome 采样点索引 */
    static inline int getBiomeIndexFromBlock(int x, int y, int z) {
        // 方块坐标 0-15 转换为 biome 坐标 0-3
        return getBiomeIndex(x >> 2, y >> 2, z >> 2);
    }
    
    /** 获取指定采样点的 biome ID */
    uint16_t getBiome(int bx, int by, int bz) const {
        int idx = getBiomeIndex(bx, by, bz);
        uint8_t paletteIdx = header.biome_indices[idx];
        if (paletteIdx >= BIOME_PALETTE_MAX_SIZE) paletteIdx = 0;
        return header.biome_palette[paletteIdx];
    }
    
    /** 从方块坐标获取 biome ID */
    uint16_t getBiomeFromBlock(int x, int y, int z) const {
        return getBiome(x >> 2, y >> 2, z >> 2);
    }
    
    /** 设置指定采样点的 biome（会更新调色板） */
    void setBiome(int bx, int by, int bz, uint16_t biomeId) {
        int idx = getBiomeIndex(bx, by, bz);
        
        // 查找或添加到调色板
        int paletteIdx = -1;
        for (int i = 0; i < header.biome_palette_size && i < BIOME_PALETTE_MAX_SIZE; ++i) {
            if (header.biome_palette[i] == biomeId) {
                paletteIdx = i;
                break;
            }
        }
        
        if (paletteIdx < 0) {
            // 添加新 biome 到调色板
            if (header.biome_palette_size < BIOME_PALETTE_MAX_SIZE) {
                paletteIdx = header.biome_palette_size++;
                header.biome_palette[paletteIdx] = biomeId;
            } else {
                // 调色板已满，强制使用第一个
                paletteIdx = 0;
            }
        }
        
        header.biome_indices[idx] = static_cast<uint8_t>(paletteIdx);
    }
    
    /** 从方块坐标设置 biome */
    void setBiomeFromBlock(int x, int y, int z, uint16_t biomeId) {
        setBiome(x >> 2, y >> 2, z >> 2, biomeId);
    }
    
    /** 用单一 biome 填充所有采样点 */
    void fillBiome(uint16_t biomeId) {
        header.biome_palette[0] = biomeId;
        header.biome_palette_size = 1;
        header.dominant_biome_id = biomeId;
        std::memset(header.biome_indices, 0, sizeof(header.biome_indices));  // 全部指向 palette[0]
    }
    
    /** 检查是否只有单一 biome */
    bool isSingleBiome() const {
        return header.biome_palette_size <= 1;
    }
    
    /** 获取主导 biome（用于 LOD）*/
    uint16_t getDominantBiome() const {
        return header.dominant_biome_id;
    }
    
    /** 重新计算主导 biome（选择出现次数最多的）*/
    uint16_t recomputeDominantBiome() {
        if (header.biome_palette_size <= 1) {
            header.dominant_biome_id = header.biome_palette[0];
            return header.dominant_biome_id;
        }
        
        // 统计每个调色板条目的出现次数
        int counts[BIOME_PALETTE_MAX_SIZE] = {0};
        for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
            uint8_t idx = header.biome_indices[i];
            if (idx < header.biome_palette_size) {
                counts[idx]++;
            }
        }
        
        // 找出出现最多的
        int maxIdx = 0;
        int maxCount = counts[0];
        for (int i = 1; i < header.biome_palette_size; ++i) {
            if (counts[i] > maxCount) {
                maxCount = counts[i];
                maxIdx = i;
            }
        }
        
        header.dominant_biome_id = header.biome_palette[maxIdx];
        return header.dominant_biome_id;
    }
    
    // ========== 构造函数（Lazy 策略）==========
    
    /**
     * 默认构造（Lazy：只初始化 header 128B，跳过数组 12KB）
     */
    SectionData() {
        header.state = static_cast<uint8_t>(SectionState::EMPTY);
        header.reserved_01 = 0;
        header.biome_palette_size = 1;
        header.reserved_04 = 0;
        header.reserved_08 = 0;
        header.reserved_09 = 0;
        header.reserved_0a = 0;
        header.biome_flags = 0;
        header.timestamp = 0;
        header.checksum = 0;
        header.version.store(0, std::memory_order_relaxed);
        header.dominant_biome_id = 0;
        header.reserved = 0;
        // Lazy: 跳过 blocks/lights/biomes 数组
    }
    
    // ========== 初始化方法 ==========
    
    /** 初始化为空 Section (全空气，全亮，默认 biome) */
    void initEmpty() {
        header.initEmpty();
        std::memset(blocks, 0, sizeof(blocks));
        std::memset(block_light, 0, sizeof(block_light));
        // 天空光默认最亮 (15 = 0xFF 每 nibble)
        std::memset(sky_light, 0xFF, sizeof(sky_light));
        // 保留字节保持为 0（已在 header.initEmpty() 中完成）
        
        // 初始化 biome 为单一默认 biome (plains = 0)
        // (已在 header.initEmpty() 中完成)
        header.biome_palette[0] = 0;  // 默认 biome ID (将由 Java 设置)
    }
    
    /** 填充单一方块 */
    void fill(uint16_t blockId) {
        for (int i = 0; i < SECTION_VOLUME; ++i) {
            blocks[i] = blockId;
        }
        // 脏标记统一在 Section::flags_ 和 TypedDirtyTracker 中管理
    }
};

// 编译时检查
static_assert(sizeof(SectionData) == SECTION_TOTAL_SIZE || sizeof(SectionData) <= 12416, 
              "SectionData size unexpected");
static_assert(alignof(SectionData) == 128, "SectionData must be 128-byte aligned");

} // namespace crust

#endif // CRUST_SECTION_DATA_H
