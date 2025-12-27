#pragma once
/**
 * CrustRegionCompressed.h - 压缩区域文件格式 v3
 * 
 * 设计目标:
 * 1. 流式写入 (Append-only Write) - 无需随机写入
 * 2. mmap 读取 (Memory Mapped Read) - 零拷贝访问索引
 * 3. LZ4/Zstd 压缩 - 体积缩减 80%~90%
 * 
 * 文件结构:
 * ┌─────────────────────────────────────────────────────────────┐
 * │ RegionHeader (4KB, 页对齐)                                   │
 * ├─────────────────────────────────────────────────────────────┤
 * │ 数据区 (Data Body) - 变长, 紧凑排列                          │
 * │   - [Chunk 0 压缩数据]                                       │
 * │   - [Chunk 1 压缩数据]                                       │
 * │   - ...                                                      │
 * ├─────────────────────────────────────────────────────────────┤
 * │ 索引表 (Index Table) - 位于文件末尾                          │
 * │   - ChunkIndexEntry[0]: Offset, Size, CompressionType        │
 * │   - ChunkIndexEntry[1]: ...                                  │
 * └─────────────────────────────────────────────────────────────┘
 */

#include <cstdint>
#include <cstring>
#include <vector>

namespace crust {
namespace io {

// Magic: "CRUST_V3" (8 bytes)
static constexpr uint64_t CRUST3_MAGIC = 0x33565F5453555243ULL;  // "CRUST_V3"
static constexpr uint32_t CRUST3_VERSION = 3;

// ============================================================================
// 压缩配置
// ============================================================================

/**
 * 压缩算法类型
 */
enum class CompressionType : uint8_t {
    NONE = 0,   // 无压缩 (调试用)
    LZ4 = 1,    // LZ4 极速压缩 (默认)
    ZSTD = 2,   // Zstandard 高压缩比
    GZIP = 3    // Gzip 兼容性 (未实现)
};

/**
 * 压缩等级
 */
enum class CompressionLevel : uint8_t {
    FASTEST = 0,    // 最快 (LZ4: 1, ZSTD: 1)
    DEFAULT = 1,    // 默认 (LZ4: 1, ZSTD: 3)
    BETTER = 2,     // 更好 (LZ4: HC, ZSTD: 10)
    BEST = 3        // 最佳 (LZ4: HC_MAX, ZSTD: 19)
};

/**
 * 压缩配置
 */
struct CompressionConfig {
    CompressionType type = CompressionType::LZ4;
    CompressionLevel level = CompressionLevel::DEFAULT;
    int rawLevel = -1;  // 直接指定原始库等级 (-1 = 使用 level 映射)
    
    CompressionConfig() = default;
    
    CompressionConfig(CompressionType t, CompressionLevel l = CompressionLevel::DEFAULT)
        : type(t), level(l), rawLevel(-1) {}
    
    // 预设配置
    static CompressionConfig fast() { return {CompressionType::LZ4, CompressionLevel::FASTEST}; }
    static CompressionConfig balanced() { return {CompressionType::LZ4, CompressionLevel::DEFAULT}; }
    static CompressionConfig compact() { return {CompressionType::ZSTD, CompressionLevel::DEFAULT}; }
    static CompressionConfig archive() { return {CompressionType::ZSTD, CompressionLevel::BEST}; }
};

// ============================================================================
// 文件格式结构
// ============================================================================

#pragma pack(push, 1)

/**
 * 复杂数据类型标志
 */
enum class SectionDataType : uint8_t {
    BLOCK_ENTITY = 0x01,   // BlockEntity NBT 数据
    STRUCTURE = 0x02,      // Structure 数据 (starts + references)
    ENTITY = 0x04,         // Entity NBT 数据
    BLOCK_TICKS = 0x08,    // ScheduledTick (方块)
    FLUID_TICKS = 0x10,    // ScheduledTick (流体)
    CONTAINER = 0x20,      // Container 数据 (容器槽位 + BlobStore)
};

/**
 * Section 复杂数据索引条目 (16 bytes)
 * 
 * 标识单个 Section 的某种复杂数据在复杂数据池中的位置
 */
struct SectionComplexIndex {
    int32_t  chunkX;             // [0x00] 区块 X
    int32_t  chunkZ;             // [0x04] 区块 Z
    int8_t   sectionY;           // [0x08] Section Y
    uint8_t  dataType;           // [0x09] SectionDataType
    uint16_t reserved;           // [0x0A]
    uint32_t dataOffset;         // [0x0C] 相对于 complexPoolOffset 的偏移
    
    SectionComplexIndex() {
        std::memset(this, 0, sizeof(*this));
    }
    
    SectionComplexIndex(int32_t cx, int32_t cz, int8_t sy, SectionDataType type, uint32_t offset)
        : chunkX(cx), chunkZ(cz), sectionY(sy)
        , dataType(static_cast<uint8_t>(type)), reserved(0)
        , dataOffset(offset) {}
};
static_assert(sizeof(SectionComplexIndex) == 16, "SectionComplexIndex must be 16 bytes");

/**
 * 复杂数据块头部 (8 bytes)
 * 
 * 每个复杂数据块之前的头部，标识数据大小
 */
struct ComplexDataBlockHeader {
    uint32_t dataSize;           // [0x00] 数据大小 (不含本头部)
    uint16_t entryCount;         // [0x04] 条目数量 (如 BlockEntity 数量)
    uint8_t  compressionType;    // [0x06] 压缩类型 (0=无)
    uint8_t  flags;              // [0x07] 标志位
    
    ComplexDataBlockHeader() : dataSize(0), entryCount(0), compressionType(0), flags(0) {}
};
static_assert(sizeof(ComplexDataBlockHeader) == 8, "ComplexDataBlockHeader must be 8 bytes");

/**
 * 区域文件头 (4096 bytes = 4KB, 页对齐)
 */
struct RegionHeaderV3 {
    // 基本信息 (32 bytes)
    uint64_t magic;              // [0x00] "CRUST_V3"
    uint32_t version;            // [0x08] = 3
    uint32_t flags;              // [0x0C] 标志位
    uint32_t chunkCount;         // [0x10] 区块数量
    uint32_t reserved1;          // [0x14]
    int32_t  regionX;            // [0x18] 区域坐标
    int32_t  regionZ;            // [0x1C]
    
    // 索引信息 (24 bytes)
    uint64_t indexOffset;        // [0x20] 索引表在文件中的偏移
    uint32_t indexCount;         // [0x28] 索引条目数量
    uint32_t indexEntrySize;     // [0x2C] 单个索引条目大小 (便于版本兼容)
    uint64_t dataSize;           // [0x30] 数据区总大小
    
    // Section 范围 (8 bytes)
    int8_t   minSectionY;        // [0x38] 如 -4
    int8_t   maxSectionY;        // [0x39] 如 19
    uint8_t  sectionsPerChunk;   // [0x3A] 每区块 Section 数
    uint8_t  defaultCompression; // [0x3B] 默认压缩类型
    uint32_t reserved2;          // [0x3C]
    
    // 时间戳 (16 bytes)
    uint64_t createdTime;        // [0x40]
    uint64_t modifiedTime;       // [0x48]
    
    // 校验和 (8 bytes)
    uint32_t headerCrc32;        // [0x50]
    uint32_t indexCrc32;         // [0x54]
    
    // ===== 复杂数据扩展 (40 bytes) [0x58 - 0x7F] =====
    uint64_t complexIndexOffset; // [0x58] 复杂数据索引表偏移 (0=无)
    uint32_t complexIndexCount;  // [0x60] 复杂数据索引条目数量
    uint32_t complexIndexSize;   // [0x64] 单个复杂索引条目大小 (=16)
    uint64_t complexPoolOffset;  // [0x68] 复杂数据池偏移
    uint64_t complexPoolSize;    // [0x70] 复杂数据池大小
    uint32_t complexFlags;       // [0x78] 复杂数据标志 (哪些类型存在)
    uint32_t reservedComplex;    // [0x7C]
    
    // 保留 [0x80 - 0xFFF] = 4096 - 128 = 3968 bytes
    uint8_t  reserved[3968];
    
    RegionHeaderV3() {
        std::memset(this, 0, sizeof(*this));
        magic = CRUST3_MAGIC;
        version = CRUST3_VERSION;
        indexEntrySize = 32;  // sizeof(ChunkIndexEntry)
        complexIndexSize = 16; // sizeof(SectionComplexIndex)
    }
    
    bool isValid() const {
        return magic == CRUST3_MAGIC && version == CRUST3_VERSION;
    }
    
    bool hasComplexData() const {
        return complexIndexOffset > 0 && complexIndexCount > 0;
    }
    
    bool hasDataType(SectionDataType type) const {
        return (complexFlags & static_cast<uint32_t>(type)) != 0;
    }
};
static_assert(sizeof(RegionHeaderV3) == 4096, "RegionHeaderV3 must be 4KB");

/**
 * 区块索引条目 (32 bytes)
 */
struct ChunkIndexEntry {
    // 坐标 (8 bytes)
    int32_t chunkX;              // [0x00]
    int32_t chunkZ;              // [0x04]
    
    // 数据位置 (16 bytes)
    uint64_t fileOffset;         // [0x08] 压缩数据在文件中的偏移
    uint32_t compressedSize;     // [0x10] 压缩后的大小
    uint32_t uncompressedSize;   // [0x14] 解压后的大小
    
    // 元数据 (8 bytes)
    uint8_t  compressionType;    // [0x18] CompressionType
    uint8_t  flags;              // [0x19] 标志位
    uint16_t sectionMaskLo;      // [0x1A] Section 掩码低 16 位
    uint16_t sectionMaskHi;      // [0x1C] Section 掩码高 16 位 (扩展)
    uint16_t reserved;           // [0x1E]
    
    ChunkIndexEntry() {
        std::memset(this, 0, sizeof(*this));
    }
    
    bool isValid() const { return flags != 0; }
    
    uint32_t getSectionMask() const {
        return (static_cast<uint32_t>(sectionMaskHi) << 16) | sectionMaskLo;
    }
    
    void setSectionMask(uint32_t mask) {
        sectionMaskLo = static_cast<uint16_t>(mask);
        sectionMaskHi = static_cast<uint16_t>(mask >> 16);
    }
};
static_assert(sizeof(ChunkIndexEntry) == 32, "ChunkIndexEntry must be 32 bytes");

#pragma pack(pop)

// ============================================================================
// 常量
// ============================================================================

static constexpr size_t HEADER_SIZE = 4096;
static constexpr size_t INDEX_ENTRY_SIZE = 32;

} // namespace io
} // namespace crust
