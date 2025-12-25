#pragma once
/**
 * Crust Region Format v1
 * 
 * 弹性面积区域存储格式，用于：
 * 1. 从游戏中转储区块用于测试
 * 2. 存储任意矩形区域的区块数据
 * 
 * 文件结构:
 *   - FileHeader (64 bytes)
 *   - ChunkEntry[] (N × 24 bytes)
 *   - ChunkData[] (可变大小，可压缩)
 */

#include <cstdint>
#include <cstring>

namespace crust {
namespace io {

// Magic number: "CRUST\x00\x00\x01"
static constexpr uint64_t CRUST_MAGIC = 0x0100005453555243ULL;

static constexpr uint32_t CRUST_VERSION = 1;

// 压缩类型
enum class CompressionType : uint8_t {
    NONE = 0,
    LZ4 = 1,
    ZSTD = 2
};

// Section 数据标志
enum SectionDataFlags : uint16_t {
    SECTION_FLAG_HAS_BLOCKS = 0x0001,
    SECTION_FLAG_HAS_LIGHT  = 0x0002,
    SECTION_FLAG_UNIFORM    = 0x0004,
    SECTION_FLAG_EMPTY      = 0x0008
};

/**
 * 文件头 (64 bytes)
 */
#pragma pack(push, 1)
struct FileHeader {
    uint64_t magic;          // "CRUST\x00\x00\x01"
    uint32_t version;        // 格式版本 = 1
    uint32_t flags;          // 保留标志
    uint32_t chunk_count;    // 区块总数
    int32_t  min_x;          // 最小区块 X
    int32_t  min_z;          // 最小区块 Z
    int32_t  max_x;          // 最大区块 X
    int32_t  max_z;          // 最大区块 Z
    int8_t   min_section_y;  // 最小 section Y (如 -4 = -64 blocks)
    int8_t   max_section_y;  // 最大 section Y (如 19 = 320 blocks)
    uint8_t  compression;    // 压缩类型
    uint8_t  reserved[25];   // 保留
    
    FileHeader() {
        std::memset(this, 0, sizeof(*this));
        magic = CRUST_MAGIC;
        version = CRUST_VERSION;
    }
    
    bool isValid() const {
        return magic == CRUST_MAGIC && version == CRUST_VERSION;
    }
    
    // 获取区域宽度（区块数）
    int32_t getWidth() const { return max_x - min_x + 1; }
    
    // 获取区域深度（区块数）
    int32_t getDepth() const { return max_z - min_z + 1; }
    
    // 获取 section 范围
    int8_t getSectionCount() const { return max_section_y - min_section_y + 1; }
    
    CompressionType getCompression() const { 
        return static_cast<CompressionType>(compression); 
    }
    
    void setCompression(CompressionType type) {
        compression = static_cast<uint8_t>(type);
    }
};
static_assert(sizeof(FileHeader) == 64, "FileHeader must be 64 bytes");

/**
 * 区块索引条目 (24 bytes)
 * 
 * 索引表按 (chunk_z, chunk_x) 排序，支持二分查找
 */
struct ChunkEntry {
    int32_t  chunk_x;         // 区块 X 坐标
    int32_t  chunk_z;         // 区块 Z 坐标
    uint64_t file_offset;     // 数据在文件中的偏移
    uint32_t compressed_size; // 压缩后大小
    uint32_t crc32;           // 数据校验和
    
    ChunkEntry() : chunk_x(0), chunk_z(0), file_offset(0), 
                   compressed_size(0), crc32(0) {}
    
    ChunkEntry(int32_t x, int32_t z) 
        : chunk_x(x), chunk_z(z), file_offset(0), 
          compressed_size(0), crc32(0) {}
    
    // 用于排序和查找
    bool operator<(const ChunkEntry& other) const {
        if (chunk_z != other.chunk_z) return chunk_z < other.chunk_z;
        return chunk_x < other.chunk_x;
    }
    
    bool operator==(const ChunkEntry& other) const {
        return chunk_x == other.chunk_x && chunk_z == other.chunk_z;
    }
};
static_assert(sizeof(ChunkEntry) == 24, "ChunkEntry must be 24 bytes");

/**
 * 区块数据头 (16 bytes)
 */
struct ChunkDataHeader {
    uint64_t section_mask;    // 位掩码，表示哪些 section 存在
    uint16_t heightmap_size;  // 高度图数据大小
    uint8_t  heightmap_flags; // 哪些高度图存在
    uint8_t  reserved[5];     // 保留
    
    ChunkDataHeader() : section_mask(0), heightmap_size(0), 
                        heightmap_flags(0) {
        std::memset(reserved, 0, sizeof(reserved));
    }
    
    // 检查 section Y 是否存在
    bool hasSection(int8_t sectionY, int8_t minSectionY) const {
        int index = sectionY - minSectionY;
        if (index < 0 || index >= 64) return false;
        return (section_mask >> index) & 1;
    }
    
    // 设置 section 存在
    void setSection(int8_t sectionY, int8_t minSectionY) {
        int index = sectionY - minSectionY;
        if (index >= 0 && index < 64) {
            section_mask |= (1ULL << index);
        }
    }
    
    // 计算存在的 section 数量
    int countSections() const {
#ifdef _MSC_VER
        return static_cast<int>(__popcnt64(section_mask));
#else
        return __builtin_popcountll(section_mask);
#endif
    }
};
static_assert(sizeof(ChunkDataHeader) == 16, "ChunkDataHeader must be 16 bytes");

/**
 * Section 数据头 (2 bytes)
 */
struct SectionHeader {
    uint16_t flags;  // SectionDataFlags
    
    SectionHeader() : flags(0) {}
    
    bool hasBlocks() const { return flags & SECTION_FLAG_HAS_BLOCKS; }
    bool hasLight() const { return flags & SECTION_FLAG_HAS_LIGHT; }
    bool isUniform() const { return flags & SECTION_FLAG_UNIFORM; }
    bool isEmpty() const { return flags & SECTION_FLAG_EMPTY; }
    
    void setHasBlocks(bool v) { 
        if (v) flags |= SECTION_FLAG_HAS_BLOCKS; 
        else flags &= ~SECTION_FLAG_HAS_BLOCKS; 
    }
    void setHasLight(bool v) { 
        if (v) flags |= SECTION_FLAG_HAS_LIGHT; 
        else flags &= ~SECTION_FLAG_HAS_LIGHT; 
    }
    void setUniform(bool v) { 
        if (v) flags |= SECTION_FLAG_UNIFORM; 
        else flags &= ~SECTION_FLAG_UNIFORM; 
    }
    void setEmpty(bool v) { 
        if (v) flags |= SECTION_FLAG_EMPTY; 
        else flags &= ~SECTION_FLAG_EMPTY; 
    }
};
static_assert(sizeof(SectionHeader) == 2, "SectionHeader must be 2 bytes");

#pragma pack(pop)

// 高度图类型标志 (使用 REGION_ 前缀避免与 crust_api.h 宏冲突)
enum RegionHeightmapFlags : uint8_t {
    REGION_HM_MOTION_BLOCKING           = 0x01,
    REGION_HM_MOTION_BLOCKING_NO_LEAVES = 0x02,
    REGION_HM_OCEAN_FLOOR               = 0x04,
    REGION_HM_WORLD_SURFACE             = 0x08
};

// 每种高度图大小 = 256 个 short = 512 bytes
static constexpr size_t REGION_HEIGHTMAP_SIZE = 256 * sizeof(int16_t);

// Section 序列化数据大小 (使用 SERIALIZED_ 前缀避免与 SectionData.h 冲突)
static constexpr size_t SERIALIZED_BLOCK_DATA_SIZE = 16 * 16 * 16 * sizeof(uint16_t); // 8192
static constexpr size_t SERIALIZED_LIGHT_DATA_SIZE = 16 * 16 * 16; // 4096 (4 bits per block)

} // namespace io
} // namespace crust
