#pragma once
/**
 * TestRegionLoader.h - 测试用区域文件加载器
 * 
 * 提供 GTest 可用的接口，加载 .crust3 和 .crustregistry 文件，
 * 用于离线测试光照系统。
 * 
 * 用法:
 *   TestRegionLoader loader;
 *   loader.loadRegistry("block_registry.crustregistry");
 *   loader.loadRegion("test.crust3");
 *   
 *   for (auto& chunk : loader.getChunks()) {
 *       for (auto& section : chunk.sections) {
 *           // 访问方块和光照数据
 *       }
 *   }
 */

#ifndef TEST_REGION_LOADER_H
#define TEST_REGION_LOADER_H

#include <cstdint>
#include <cstring>
#include <vector>
#include <string>
#include <map>
#include <memory>
#include <algorithm>

// LZ4 前向声明
extern "C" {
int LZ4_decompress_safe(const char* src, char* dst, int srcSize, int dstCapacity);
}

namespace crust {
namespace test {

// ============================================================================
// 常量
// ============================================================================

static constexpr size_t SECTION_VOLUME = 16 * 16 * 16;          // 4096
static constexpr size_t SECTION_BLOCK_DATA_SIZE = 8192;         // 4096 * 2 bytes
static constexpr size_t SECTION_BLOCK_LIGHT_SIZE = 2048;        // 4096 / 2 bytes
static constexpr size_t SECTION_SKY_LIGHT_SIZE = 2048;          // 4096 / 2 bytes

static constexpr uint64_t CRUST3_MAGIC = 0x33565F5453555243ULL; // "CRUST_V3"

// ============================================================================
// 数据结构
// ============================================================================

#pragma pack(push, 1)

struct RegionHeaderV3 {
    uint64_t magic;
    uint32_t version;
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
    
    bool isValid() const { return magic == CRUST3_MAGIC && version == 3; }
};
static_assert(sizeof(RegionHeaderV3) == 4096, "RegionHeaderV3 must be 4KB");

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

struct RegistryHeader {
    char     magic[8];
    uint32_t version;
    uint32_t entryCount;
    uint8_t  reserved[16];
};
static_assert(sizeof(RegistryHeader) == 32, "RegistryHeader must be 32 bytes");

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

#pragma pack(pop)

// ============================================================================
// TestBlockRegistry - 方块注册表
// ============================================================================

class TestBlockRegistry {
public:
    uint8_t flags[65536] = {0};
    uint8_t emission[65536] = {0};
    uint8_t opacity[65536] = {0};
    uint8_t faceOcclusion[65536] = {0};
    
    bool loaded_ = false;
    
    bool load(const std::string& path);
    bool isLoaded() const { return loaded_; }
    
    int getEmission(uint16_t blockId) const { return emission[blockId]; }
    int getOpacity(uint16_t blockId) const { return opacity[blockId]; }
    bool isLightSource(uint16_t blockId) const { return emission[blockId] > 0; }
    bool isOpaque(uint16_t blockId) const { return opacity[blockId] == 15; }
    bool isTransparent(uint16_t blockId) const { return opacity[blockId] == 0; }
    
    // 统计
    int countLightSources() const;
    int countOpaqueBlocks() const;
};

// ============================================================================
// TestSection - 单个 Section 数据
// ============================================================================

class TestSection {
public:
    int8_t sectionY = 0;
    uint8_t flags = 0;
    uint8_t state = 0;
    
    // 方块数据 (4096 个 16-bit block IDs)
    std::vector<uint16_t> blocks;
    
    // 光照数据 (nibble 格式)
    std::vector<uint8_t> blockLight;  // 2048 bytes
    std::vector<uint8_t> skyLight;    // 2048 bytes
    
    // LOD 摘要
    LODHeader lod;
    
    TestSection() : blocks(4096, 0), blockLight(2048, 0), skyLight(2048, 0) {
        std::memset(&lod, 0, sizeof(lod));
    }
    
    // 方块访问 (x, y, z in 0-15)
    uint16_t getBlock(int x, int y, int z) const {
        return blocks[y * 256 + z * 16 + x];
    }
    
    // 光照访问 (返回 0-15)
    int getBlockLight(int x, int y, int z) const {
        int idx = y * 256 + z * 16 + x;
        int byteIdx = idx / 2;
        if (idx % 2 == 0) {
            return blockLight[byteIdx] & 0x0F;
        } else {
            return (blockLight[byteIdx] >> 4) & 0x0F;
        }
    }
    
    int getSkyLight(int x, int y, int z) const {
        int idx = y * 256 + z * 16 + x;
        int byteIdx = idx / 2;
        if (idx % 2 == 0) {
            return skyLight[byteIdx] & 0x0F;
        } else {
            return (skyLight[byteIdx] >> 4) & 0x0F;
        }
    }
    
    // 统计
    int countNonEmpty() const;
    int countLightSources(const TestBlockRegistry& registry) const;
    int countBlocksWithBlockLight() const;
    int countBlocksWithSkyLight() const;
};

// ============================================================================
// 高度图标志 (与 CrustRegionFormat.h 一致)
// ============================================================================
static constexpr uint8_t REGION_HM_MOTION_BLOCKING = 0x01;
static constexpr uint8_t REGION_HM_MOTION_BLOCKING_NO_LEAVES = 0x02;
static constexpr uint8_t REGION_HM_OCEAN_FLOOR = 0x04;
static constexpr uint8_t REGION_HM_WORLD_SURFACE = 0x08;

// Section 数据标志
static constexpr uint16_t SECTION_FLAG_HAS_BLOCKS = 0x01;
static constexpr uint16_t SECTION_FLAG_HAS_LIGHT  = 0x02;

// ============================================================================
// TestChunk - 单个区块
// ============================================================================

class TestChunk {
public:
    int32_t chunkX = 0;
    int32_t chunkZ = 0;
    std::vector<TestSection> sections;
    
    // 高度图 (256 entries = 16x16)
    uint8_t heightmapFlags = 0;
    std::vector<int16_t> motionBlocking;
    std::vector<int16_t> motionBlockingNoLeaves;
    std::vector<int16_t> oceanFloor;
    std::vector<int16_t> worldSurface;
    
    TestSection* getSection(int8_t sectionY);
    const TestSection* getSection(int8_t sectionY) const;
    
    bool hasSection(int8_t sectionY) const;
    
    // 方块访问 (y 是世界坐标)
    uint16_t getBlock(int x, int y, int z) const;
    int getBlockLight(int x, int y, int z) const;
    int getSkyLight(int x, int y, int z) const;
    
    // 高度图访问 (x, z in 0-15)
    int16_t getWorldSurfaceHeight(int x, int z) const {
        if (worldSurface.size() != 256) return -64;
        return worldSurface[(z << 4) | x];
    }
};

// ============================================================================
// TestRegionLoader - 区域文件加载器
// ============================================================================

class TestRegionLoader {
public:
    TestRegionLoader() = default;
    ~TestRegionLoader() = default;
    
    // 加载方块注册表
    bool loadRegistry(const std::string& path);
    
    // 加载区域文件
    bool loadRegion(const std::string& path);
    
    // 访问数据
    const TestBlockRegistry& getRegistry() const { return registry_; }
    const std::vector<TestChunk>& getChunks() const { return chunks_; }
    
    TestChunk* getChunk(int32_t cx, int32_t cz);
    const TestChunk* getChunk(int32_t cx, int32_t cz) const;
    
    // 头部信息
    const RegionHeaderV3& getHeader() const { return header_; }
    
    // 统计
    int getChunkCount() const { return static_cast<int>(chunks_.size()); }
    int getTotalSections() const;
    int getTotalLightSources() const;
    
    // 状态
    bool isRegistryLoaded() const { return registry_.isLoaded(); }
    bool isRegionLoaded() const { return regionLoaded_; }
    
    // 清除
    void clear();
    
private:
    TestBlockRegistry registry_;
    RegionHeaderV3 header_;
    std::vector<TestChunk> chunks_;
    bool regionLoaded_ = false;
    
    bool parseChunk(const std::vector<uint8_t>& data, TestChunk& chunk);
    bool parseSection(const uint8_t* data, size_t& offset, TestSection& section);
};

// ============================================================================
// TestLightEnvironment - 光照测试环境
// ============================================================================

/**
 * 光照测试环境 - 提供 GTest 友好的接口
 * 
 * 用法:
 *   class LightTest : public ::testing::Test {
 *   protected:
 *       static TestLightEnvironment env;
 *       
 *       static void SetUpTestSuite() {
 *           env.setup("path/to/test1.crust3", "path/to/block_registry.crustregistry");
 *       }
 *   };
 */
class TestLightEnvironment {
public:
    TestRegionLoader loader;
    
    bool setup(const std::string& regionPath, const std::string& registryPath);
    
    // 方便的访问方法
    uint16_t getBlock(int32_t cx, int32_t cz, int x, int y, int z) const;
    int getBlockLight(int32_t cx, int32_t cz, int x, int y, int z) const;
    int getSkyLight(int32_t cx, int32_t cz, int x, int y, int z) const;
    int getEmission(uint16_t blockId) const;
    int getOpacity(uint16_t blockId) const;
    
    // 查找光源
    struct LightSource {
        int32_t cx, cz;
        int x, y, z;
        uint16_t blockId;
        int emission;
    };
    
    std::vector<LightSource> findAllLightSources() const;
    
    // 光照验证辅助
    bool verifyBlockLightPropagation(const LightSource& source, int radius) const;
};

} // namespace test
} // namespace crust

#endif // TEST_REGION_LOADER_H
