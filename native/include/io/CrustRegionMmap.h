#pragma once
/**
 * CrustRegionMmap - 支持 mmap 的区域文件格式 v2
 * 
 * 设计目标:
 * 1. 读取时可直接 mmap，无需反序列化
 * 2. 固定布局，Section/SectionData 可直接映射到内存结构
 * 3. 支持复杂对象 (BlockEntity, NBT) 的存储
 * 
 * 文件结构 (mmap 友好):
 * ┌─────────────────────────────────────────────────────────────┐
 * │ RegionFileHeader (256 bytes, 页对齐)                         │
 * ├─────────────────────────────────────────────────────────────┤
 * │ ChunkDirectory (N × 64 bytes)                                │
 * │   - 每个区块一个条目，固定大小便于直接索引                    │
 * ├─────────────────────────────────────────────────────────────┤
 * │ SectionDataPool                                              │
 * │   - 所有 Section 的 SectionData (每个 12416 bytes 对齐)      │
 * │   - 可直接 mmap 后作为 SectionData* 使用                     │
 * ├─────────────────────────────────────────────────────────────┤
 * │ ComplexDataPool                                              │
 * │   - NBT、BlockEntity 等复杂对象                              │
 * │   - 通过索引表访问                                           │
 * └─────────────────────────────────────────────────────────────┘
 */

#include <cstdint>
#include <cstring>

namespace crust {
namespace io {

// Magic: "CRUST2\x00\x00" (8 bytes) - v2 mmap format
static constexpr uint64_t CRUST2_MAGIC = 0x0000325453555243ULL;
static constexpr uint32_t CRUST2_VERSION = 2;

// 对齐常量
static constexpr size_t PAGE_SIZE = 4096;
static constexpr size_t SECTION_DATA_SIZE = 12416;  // 与 SectionData 一致
static constexpr size_t SECTION_DATA_ALIGNED = ((SECTION_DATA_SIZE + 127) / 128) * 128;

/**
 * 区域文件头 (256 bytes, 固定)
 */
#pragma pack(push, 1)
struct RegionFileHeader {
    // 基本信息 (32 bytes) [0x00 - 0x1F]
    uint64_t magic;              // [0x00] "CRUST2\x00\x00"
    uint32_t version;            // [0x08] = 2
    uint32_t flags;              // [0x0C] 标志位
    uint32_t chunk_count;        // [0x10] 有效区块数量
    uint32_t total_sections;     // [0x14] 总 Section 数量
    int32_t  region_x;           // [0x18] 区域坐标 (用于 32x32 分片)
    int32_t  region_z;           // [0x1C] 
    
    // 坐标范围 (16 bytes) [0x20 - 0x2F]
    int32_t  min_chunk_x;        // [0x20]
    int32_t  min_chunk_z;        // [0x24]
    int32_t  max_chunk_x;        // [0x28]
    int32_t  max_chunk_z;        // [0x2C]
    
    // Section 范围 (4 bytes) [0x30 - 0x33]
    int8_t   min_section_y;      // [0x30] 如 -4
    int8_t   max_section_y;      // [0x31] 如 19
    uint8_t  sections_per_chunk; // [0x32] 每个区块的 Section 数
    uint8_t  reserved1;          // [0x33]
    
    // 数据区域偏移 (32 bytes) [0x34 - 0x53]
    uint64_t chunk_dir_offset;   // [0x34]
    uint64_t section_pool_offset;// [0x3C]
    uint64_t complex_pool_offset;// [0x44]
    uint64_t complex_index_offset;//[0x4C]
    
    // 大小信息 (16 bytes) [0x54 - 0x63]
    uint64_t section_pool_size;  // [0x54]
    uint64_t complex_pool_size;  // [0x5C]
    
    // 时间戳 (16 bytes) [0x64 - 0x73]
    uint64_t created_time;       // [0x64]
    uint64_t modified_time;      // [0x6C]
    
    // 校验和 (8 bytes) [0x74 - 0x7B]
    uint32_t header_crc32;       // [0x74]
    uint32_t data_crc32;         // [0x78]
    
    // 保留 [0x7C - 0xFF] = 256 - 0x7C = 256 - 124 = 132 bytes
    uint8_t  reserved[132];
    
    RegionFileHeader() {
        std::memset(this, 0, sizeof(*this));
        magic = CRUST2_MAGIC;
        version = CRUST2_VERSION;
    }
    
    bool isValid() const {
        return magic == CRUST2_MAGIC && version == CRUST2_VERSION;
    }
};
static_assert(sizeof(RegionFileHeader) == 256, "RegionFileHeader must be 256 bytes");

/**
 * 区块目录条目 (64 bytes, 固定大小)
 * 
 * 每个区块一个条目，可通过坐标直接计算索引
 */
struct ChunkDirEntry {
    // 坐标 (8 bytes)
    int32_t chunk_x;             // [0x00]
    int32_t chunk_z;             // [0x04]
    
    // 状态 (8 bytes)
    uint32_t flags;              // [0x08] 区块标志
    uint32_t section_mask_lo;    // [0x0C] 低 32 位 section 掩码
    uint32_t section_mask_hi;    // [0x10] 高 32 位 section 掩码
    uint32_t complex_count;      // [0x14] 复杂对象数量
    
    // Section 数据位置 (16 bytes)
    uint32_t first_section_idx;  // [0x18] 第一个 section 在池中的索引
    uint32_t section_count;      // [0x1C] 此区块的 section 数量
    uint64_t complex_data_offset;// [0x20] 复杂数据在池中的偏移
    
    // 高度图 (16 bytes) - 压缩存储
    uint32_t heightmap_offset;   // [0x28] 高度图数据偏移 (0=无)
    uint16_t heightmap_size;     // [0x2C] 高度图数据大小
    uint8_t  heightmap_flags;    // [0x2E] 哪些高度图存在
    uint8_t  reserved1;          // [0x2F]
    
    // 统计信息 (8 bytes)
    uint32_t last_update;        // [0x30] 最后更新时间戳
    uint16_t inhabited_time_lo;  // [0x34] 区块被占用时间 (低16位)
    uint16_t inhabited_time_hi;  // [0x36] 区块被占用时间 (高16位)
    
    // 保留 (8 bytes)
    uint8_t  reserved[8];        // [0x38 - 0x3F]
    
    ChunkDirEntry() {
        std::memset(this, 0, sizeof(*this));
    }
    
    uint64_t getSectionMask() const {
        return (static_cast<uint64_t>(section_mask_hi) << 32) | section_mask_lo;
    }
    
    void setSectionMask(uint64_t mask) {
        section_mask_lo = static_cast<uint32_t>(mask);
        section_mask_hi = static_cast<uint32_t>(mask >> 32);
    }
    
    bool isValid() const { return flags != 0; }
};
static_assert(sizeof(ChunkDirEntry) == 64, "ChunkDirEntry must be 64 bytes");

/**
 * Section 在文件中的布局 (12544 bytes = 12416 SectionData + 128 LODHeader扩展)
 * 
 * 直接 mmap 后可作为 SectionData 使用
 */
struct FileSectionData {
    // SectionHeader (128 bytes) - 与内存中的 SectionHeader 完全一致
    uint8_t header[128];
    
    // BlockData (8192 bytes) - 16^3 × uint16_t
    uint8_t blocks[8192];
    
    // LightData (4096 bytes) - BlockLight + SkyLight
    uint8_t light[4096];
    
    // LODHeader 扩展 (128 bytes padding to alignment)
    uint8_t lod_extended[128];
};
static_assert(sizeof(FileSectionData) == 12544, "FileSectionData alignment");

// 对齐到 128 字节
static constexpr size_t FILE_SECTION_SIZE = 12544;

/**
 * 复杂数据索引条目 (32 bytes)
 */
struct ComplexDataIndex {
    uint32_t chunk_x;            // [0x00] 所属区块 X
    uint32_t chunk_z;            // [0x04] 所属区块 Z
    int8_t   section_y;          // [0x08] 所属 Section Y (-128 表示区块级)
    uint8_t  type;               // [0x09] ComplexDataType
    uint16_t local_x;            // [0x0A] 局部坐标 X (0-15, 或 0xFFFF 表示无)
    uint16_t local_y;            // [0x0C] 局部坐标 Y (0-15)
    uint16_t local_z;            // [0x0E] 局部坐标 Z (0-15)
    
    uint64_t data_offset;        // [0x10] 数据在 ComplexPool 中的偏移
    uint32_t data_size;          // [0x18] 数据大小
    uint32_t flags;              // [0x1C] 标志位
    
    ComplexDataIndex() {
        std::memset(this, 0, sizeof(*this));
    }
};
static_assert(sizeof(ComplexDataIndex) == 32, "ComplexDataIndex must be 32 bytes");

#pragma pack(pop)

} // namespace io
} // namespace crust
