/**
 * analyze_region.cpp - 区域文件分析工具
 * 
 * 读取 .crust3 区域文件和 .crustregistry 方块注册表，
 * 分析每个 Section 的光源和光照数据。
 * 
 * 编译: 
 *   cl /EHsc /std:c++17 analyze_region.cpp lz4.c -I../include -I../third_party/lz4
 * 
 * 使用:
 *   analyze_region.exe <region.crust3> <registry.crustregistry>
 */

#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <string>
#include <map>
#include <algorithm>

// ============================================================================
// 数据结构定义 (从项目复制，保持独立)
// ============================================================================

#pragma pack(push, 1)

// v3 区域文件头
struct RegionHeaderV3 {
    uint64_t magic;              // "CRUST_V3"
    uint32_t version;            // = 3
    uint32_t flags;
    uint32_t chunkCount;
    uint32_t reserved1;
    int32_t  regionX;
    int32_t  regionZ;
    
    uint64_t indexOffset;
    uint32_t indexCount;
    uint32_t indexEntrySize;
    uint64_t dataSize;
    
    int8_t   minSectionY;
    int8_t   maxSectionY;
    uint8_t  sectionsPerChunk;
    uint8_t  defaultCompression;
    uint32_t reserved2;
    
    uint64_t createdTime;
    uint64_t modifiedTime;
    
    uint32_t headerCrc32;
    uint32_t indexCrc32;
    
    uint8_t  reserved[4008];
};
static_assert(sizeof(RegionHeaderV3) == 4096, "RegionHeaderV3 must be 4KB");

// 区块索引条目
struct ChunkIndexEntry {
    int32_t chunkX;
    int32_t chunkZ;
    
    uint64_t fileOffset;
    uint32_t compressedSize;
    uint32_t uncompressedSize;
    
    uint8_t  compressionType;
    uint8_t  flags;
    uint16_t sectionMaskLo;
    uint16_t sectionMaskHi;
    uint16_t reserved;
};
static_assert(sizeof(ChunkIndexEntry) == 32, "ChunkIndexEntry must be 32 bytes");

// LOD Header
struct LODHeader {
    uint16_t dominant_block_id;
    uint16_t nonEmptyCount;
    uint16_t tickingCount;
    uint16_t fluidCount;
    uint8_t  average_light;
    uint8_t  physics_mask;
    uint8_t  roughness;
    uint8_t  uniform_light;
};
static_assert(sizeof(LODHeader) == 12, "LODHeader must be 12 bytes");

// 方块注册表头
struct RegistryHeader {
    char     magic[8];           // "CRUSTREG"
    uint32_t version;            // = 1
    uint32_t entryCount;         // = 65536
    uint8_t  reserved[16];
};
static_assert(sizeof(RegistryHeader) == 32, "RegistryHeader must be 32 bytes");

#pragma pack(pop)

// ============================================================================
// LZ4 解压（简化接口）
// ============================================================================

extern "C" {
int LZ4_decompress_safe(const char* src, char* dst, int srcSize, int dstCapacity);
}

// ============================================================================
// 常量
// ============================================================================

static constexpr uint64_t CRUST3_MAGIC = 0x33565F5453555243ULL;  // "CRUST_V3"
static constexpr size_t SECTION_BLOCK_DATA_SIZE = 8192;
static constexpr size_t SECTION_BLOCK_LIGHT_SIZE = 2048;
static constexpr size_t SECTION_SKY_LIGHT_SIZE = 2048;

// ============================================================================
// 全局数据
// ============================================================================

// 方块注册表
struct BlockRegistry {
    uint8_t flags[65536];           // 标志位
    uint8_t emission[65536];        // 发光度 0-15
    uint8_t opacity[65536];         // 不透明度 0-15
    uint8_t faceOcclusion[65536];   // 面遮挡
    
    bool loaded = false;
    
    bool load(const char* path);
    int getEmission(uint16_t blockId) const { return emission[blockId]; }
    bool isLightSource(uint16_t blockId) const { return emission[blockId] > 0; }
};

bool BlockRegistry::load(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        printf("Error: Cannot open registry file: %s\n", path);
        return false;
    }
    
    RegistryHeader header;
    if (fread(&header, sizeof(header), 1, f) != 1) {
        printf("Error: Cannot read registry header\n");
        fclose(f);
        return false;
    }
    
    if (memcmp(header.magic, "CRUSTREG", 8) != 0) {
        printf("Error: Invalid registry magic\n");
        fclose(f);
        return false;
    }
    
    // 读取数据数组
    if (fread(flags, 1, 65536, f) != 65536 ||
        fread(emission, 1, 65536, f) != 65536 ||
        fread(opacity, 1, 65536, f) != 65536 ||
        fread(faceOcclusion, 1, 65536, f) != 65536) {
        printf("Error: Cannot read registry data\n");
        fclose(f);
        return false;
    }
    
    fclose(f);
    loaded = true;
    
    // 统计光源数量
    int lightSourceCount = 0;
    for (int i = 0; i < 65536; i++) {
        if (emission[i] > 0) lightSourceCount++;
    }
    printf("Registry loaded: %d light source types\n", lightSourceCount);
    
    return true;
}

BlockRegistry g_registry;

// ============================================================================
// Section 分析结果
// ============================================================================

struct SectionAnalysis {
    int8_t sectionY;
    int nonEmptyBlocks;
    int lightSourceCount;           // 发光方块数量
    int totalBlockLight;            // 方块光总值
    int totalSkyLight;              // 天空光总值
    int blocksWithBlockLight;       // 有方块光的方块数
    int blocksWithSkyLight;         // 有天空光的方块数
    int maxBlockLight;
    int maxSkyLight;
    std::map<uint16_t, int> lightSourceTypes;  // 光源类型统计
};

// ============================================================================
// 分析函数
// ============================================================================

SectionAnalysis analyzeSection(const uint8_t* data, size_t& offset, int8_t sectionY) {
    SectionAnalysis result = {};
    result.sectionY = sectionY;
    
    // Section 头部 (8 bytes)
    // [0] sectionY, [1] flags, [2] state, [3] reserved, [4-7] dataFlags
    offset += 8;
    
    // 方块数据 (8192 bytes = 4096 * 16bit)
    const uint16_t* blocks = reinterpret_cast<const uint16_t*>(data + offset);
    offset += SECTION_BLOCK_DATA_SIZE;
    
    // 光照数据 (4096 bytes)
    const uint8_t* blockLight = data + offset;
    offset += SECTION_BLOCK_LIGHT_SIZE;
    
    const uint8_t* skyLight = data + offset;
    offset += SECTION_SKY_LIGHT_SIZE;
    
    // LOD Header (12 bytes，但可能对齐到更大)
    offset += sizeof(LODHeader);
    // 对齐到 128 字节（根据序列化代码）
    // 实际上序列化代码只写了 12 字节，这里只跳过 12 字节
    
    // 分析方块
    for (int i = 0; i < 4096; i++) {
        uint16_t blockId = blocks[i];
        if (blockId != 0) {
            result.nonEmptyBlocks++;
        }
        
        // 检查是否是光源
        if (g_registry.loaded && g_registry.isLightSource(blockId)) {
            result.lightSourceCount++;
            result.lightSourceTypes[blockId]++;
        }
    }
    
    // 分析光照 (nibble 格式: 2 个光照值每字节)
    for (int i = 0; i < 2048; i++) {
        uint8_t bl = blockLight[i];
        uint8_t bl_lo = bl & 0x0F;
        uint8_t bl_hi = (bl >> 4) & 0x0F;
        
        result.totalBlockLight += bl_lo + bl_hi;
        if (bl_lo > 0) result.blocksWithBlockLight++;
        if (bl_hi > 0) result.blocksWithBlockLight++;
        if (bl_lo > result.maxBlockLight) result.maxBlockLight = bl_lo;
        if (bl_hi > result.maxBlockLight) result.maxBlockLight = bl_hi;
        
        uint8_t sl = skyLight[i];
        uint8_t sl_lo = sl & 0x0F;
        uint8_t sl_hi = (sl >> 4) & 0x0F;
        
        result.totalSkyLight += sl_lo + sl_hi;
        if (sl_lo > 0) result.blocksWithSkyLight++;
        if (sl_hi > 0) result.blocksWithSkyLight++;
        if (sl_lo > result.maxSkyLight) result.maxSkyLight = sl_lo;
        if (sl_hi > result.maxSkyLight) result.maxSkyLight = sl_hi;
    }
    
    return result;
}

// ============================================================================
// 区块分析
// ============================================================================

struct ChunkAnalysis {
    int32_t chunkX;
    int32_t chunkZ;
    std::vector<SectionAnalysis> sections;
    int totalLightSources = 0;
    int totalBlocksWithBlockLight = 0;
    int totalBlocksWithSkyLight = 0;
};

ChunkAnalysis analyzeChunk(const std::vector<uint8_t>& data) {
    ChunkAnalysis result = {};
    
    if (data.size() < 16) {
        printf("  Error: Chunk data too small (%zu bytes)\n", data.size());
        return result;
    }
    
    // 读取区块头部
    memcpy(&result.chunkX, data.data(), 4);
    memcpy(&result.chunkZ, data.data() + 4, 4);
    uint8_t sectionCount = data[8];
    
    size_t offset = 16;  // 跳过头部
    
    for (int i = 0; i < sectionCount && offset < data.size(); i++) {
        int8_t sectionY = static_cast<int8_t>(data[offset]);
        
        SectionAnalysis section = analyzeSection(data.data(), offset, sectionY);
        
        result.totalLightSources += section.lightSourceCount;
        result.totalBlocksWithBlockLight += section.blocksWithBlockLight;
        result.totalBlocksWithSkyLight += section.blocksWithSkyLight;
        
        result.sections.push_back(section);
    }
    
    return result;
}

// ============================================================================
// 主函数
// ============================================================================

void printUsage(const char* prog) {
    printf("Usage: %s <region.crust3> [registry.crustregistry]\n", prog);
    printf("\nAnalyzes a crust3 region file and reports:\n");
    printf("  - Light sources per section (if registry provided)\n");
    printf("  - Block light and sky light statistics\n");
}

int main(int argc, char* argv[]) {
    printf("=== Crust Region Analyzer ===\n\n");
    
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }
    
    const char* regionPath = argv[1];
    const char* registryPath = argc > 2 ? argv[2] : nullptr;
    
    // 加载注册表（可选）
    if (registryPath) {
        printf("Loading registry: %s\n", registryPath);
        if (!g_registry.load(registryPath)) {
            printf("Warning: Registry load failed, light source detection disabled\n");
        }
    } else {
        printf("No registry provided, light source detection disabled\n");
    }
    printf("\n");
    
    // 打开区域文件
    printf("Opening region: %s\n", regionPath);
    FILE* f = fopen(regionPath, "rb");
    if (!f) {
        printf("Error: Cannot open region file\n");
        return 1;
    }
    
    // 读取头部
    RegionHeaderV3 header;
    if (fread(&header, sizeof(header), 1, f) != 1) {
        printf("Error: Cannot read header\n");
        fclose(f);
        return 1;
    }
    
    if (header.magic != CRUST3_MAGIC) {
        printf("Error: Invalid magic (expected CRUST_V3)\n");
        fclose(f);
        return 1;
    }
    
    printf("Region info:\n");
    printf("  Version: %u\n", header.version);
    printf("  Chunks: %u\n", header.chunkCount);
    printf("  Section Y range: %d to %d\n", header.minSectionY, header.maxSectionY);
    printf("  Index offset: %llu\n", header.indexOffset);
    printf("\n");
    
    // 读取索引表
    std::vector<ChunkIndexEntry> entries(header.indexCount);
    fseek(f, static_cast<long>(header.indexOffset), SEEK_SET);
    if (fread(entries.data(), sizeof(ChunkIndexEntry), header.indexCount, f) != header.indexCount) {
        printf("Error: Cannot read index table\n");
        fclose(f);
        return 1;
    }
    
    // 统计汇总
    int totalChunks = 0;
    int totalSections = 0;
    int totalLightSources = 0;
    int totalBlocksWithBlockLight = 0;
    int totalBlocksWithSkyLight = 0;
    
    printf("=== Per-Chunk Analysis ===\n\n");
    
    // 分析每个区块
    for (const auto& entry : entries) {
        // 读取压缩数据
        std::vector<uint8_t> compressed(entry.compressedSize);
        fseek(f, static_cast<long>(entry.fileOffset), SEEK_SET);
        if (fread(compressed.data(), 1, entry.compressedSize, f) != entry.compressedSize) {
            printf("Chunk (%d, %d): Read error\n", entry.chunkX, entry.chunkZ);
            continue;
        }
        
        // 解压
        std::vector<uint8_t> decompressed(entry.uncompressedSize);
        int decompSize = LZ4_decompress_safe(
            reinterpret_cast<const char*>(compressed.data()),
            reinterpret_cast<char*>(decompressed.data()),
            static_cast<int>(entry.compressedSize),
            static_cast<int>(entry.uncompressedSize)
        );
        
        if (decompSize <= 0) {
            printf("Chunk (%d, %d): Decompress error\n", entry.chunkX, entry.chunkZ);
            continue;
        }
        
        // 分析
        ChunkAnalysis chunk = analyzeChunk(decompressed);
        
        printf("Chunk (%d, %d): %zu sections\n", entry.chunkX, entry.chunkZ, chunk.sections.size());
        
        for (const auto& section : chunk.sections) {
            if (section.nonEmptyBlocks > 0 || section.blocksWithBlockLight > 0 || section.blocksWithSkyLight > 0) {
                printf("  Section Y=%d: %d blocks", section.sectionY, section.nonEmptyBlocks);
                
                if (section.lightSourceCount > 0) {
                    printf(", %d light sources", section.lightSourceCount);
                }
                
                printf("\n");
                printf("    Block Light: %d blocks lit, max=%d, avg=%.2f\n",
                    section.blocksWithBlockLight, 
                    section.maxBlockLight,
                    section.blocksWithBlockLight > 0 ? 
                        (float)section.totalBlockLight / 4096.0f : 0.0f);
                printf("    Sky Light:   %d blocks lit, max=%d, avg=%.2f\n",
                    section.blocksWithSkyLight,
                    section.maxSkyLight,
                    section.blocksWithSkyLight > 0 ?
                        (float)section.totalSkyLight / 4096.0f : 0.0f);
                
                // 输出光源类型
                if (!section.lightSourceTypes.empty()) {
                    printf("    Light source types:\n");
                    for (const auto& [blockId, count] : section.lightSourceTypes) {
                        printf("      BlockID %u: %d (emission=%d)\n", 
                            blockId, count, g_registry.getEmission(blockId));
                    }
                }
            }
        }
        
        totalChunks++;
        totalSections += static_cast<int>(chunk.sections.size());
        totalLightSources += chunk.totalLightSources;
        totalBlocksWithBlockLight += chunk.totalBlocksWithBlockLight;
        totalBlocksWithSkyLight += chunk.totalBlocksWithSkyLight;
    }
    
    fclose(f);
    
    // 汇总
    printf("\n=== Summary ===\n");
    printf("Total chunks: %d\n", totalChunks);
    printf("Total sections: %d\n", totalSections);
    printf("Total light sources: %d\n", totalLightSources);
    printf("Total blocks with block light: %d\n", totalBlocksWithBlockLight);
    printf("Total blocks with sky light: %d\n", totalBlocksWithSkyLight);
    
    return 0;
}
