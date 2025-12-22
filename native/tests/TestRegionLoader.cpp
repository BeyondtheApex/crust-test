/**
 * TestRegionLoader.cpp - 测试用区域文件加载器实现
 */

#include "TestRegionLoader.h"
#include <cstdio>

// LZ4 库
#include "lz4.h"

namespace crust {
namespace test {

// ============================================================================
// TestBlockRegistry 实现
// ============================================================================

bool TestBlockRegistry::load(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    
    RegistryHeader header;
    if (fread(&header, sizeof(header), 1, f) != 1) {
        fclose(f);
        return false;
    }
    
    if (std::memcmp(header.magic, "CRUSTREG", 8) != 0) {
        fclose(f);
        return false;
    }
    
    if (fread(flags, 1, 65536, f) != 65536 ||
        fread(emission, 1, 65536, f) != 65536 ||
        fread(opacity, 1, 65536, f) != 65536 ||
        fread(faceOcclusion, 1, 65536, f) != 65536) {
        fclose(f);
        return false;
    }
    
    fclose(f);
    loaded_ = true;
    return true;
}

int TestBlockRegistry::countLightSources() const {
    int count = 0;
    for (int i = 0; i < 65536; i++) {
        if (emission[i] > 0) count++;
    }
    return count;
}

int TestBlockRegistry::countOpaqueBlocks() const {
    int count = 0;
    for (int i = 0; i < 65536; i++) {
        if (opacity[i] == 15) count++;
    }
    return count;
}

// ============================================================================
// TestSection 实现
// ============================================================================

int TestSection::countNonEmpty() const {
    int count = 0;
    for (uint16_t b : blocks) {
        if (b != 0) count++;
    }
    return count;
}

int TestSection::countLightSources(const TestBlockRegistry& registry) const {
    int count = 0;
    for (uint16_t b : blocks) {
        if (registry.isLightSource(b)) count++;
    }
    return count;
}

int TestSection::countBlocksWithBlockLight() const {
    int count = 0;
    for (uint8_t byte : blockLight) {
        if ((byte & 0x0F) > 0) count++;
        if (((byte >> 4) & 0x0F) > 0) count++;
    }
    return count;
}

int TestSection::countBlocksWithSkyLight() const {
    int count = 0;
    for (uint8_t byte : skyLight) {
        if ((byte & 0x0F) > 0) count++;
        if (((byte >> 4) & 0x0F) > 0) count++;
    }
    return count;
}

// ============================================================================
// TestChunk 实现
// ============================================================================

TestSection* TestChunk::getSection(int8_t sectionY) {
    for (auto& s : sections) {
        if (s.sectionY == sectionY) return &s;
    }
    return nullptr;
}

const TestSection* TestChunk::getSection(int8_t sectionY) const {
    for (const auto& s : sections) {
        if (s.sectionY == sectionY) return &s;
    }
    return nullptr;
}

bool TestChunk::hasSection(int8_t sectionY) const {
    return getSection(sectionY) != nullptr;
}

uint16_t TestChunk::getBlock(int x, int y, int z) const {
    int8_t sy = static_cast<int8_t>(y >> 4);
    const TestSection* s = getSection(sy);
    if (!s) return 0;
    return s->getBlock(x & 15, y & 15, z & 15);
}

int TestChunk::getBlockLight(int x, int y, int z) const {
    int8_t sy = static_cast<int8_t>(y >> 4);
    const TestSection* s = getSection(sy);
    if (!s) return 0;
    return s->getBlockLight(x & 15, y & 15, z & 15);
}

int TestChunk::getSkyLight(int x, int y, int z) const {
    int8_t sy = static_cast<int8_t>(y >> 4);
    const TestSection* s = getSection(sy);
    if (!s) return 15;  // 默认天空光
    return s->getSkyLight(x & 15, y & 15, z & 15);
}

// ============================================================================
// TestRegionLoader 实现
// ============================================================================

bool TestRegionLoader::loadRegistry(const std::string& path) {
    return registry_.load(path);
}

bool TestRegionLoader::loadRegion(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        return false;
    }
    
    // 读取头部
    if (fread(&header_, sizeof(header_), 1, f) != 1) {
        fclose(f);
        return false;
    }
    
    if (!header_.isValid()) {
        fclose(f);
        return false;
    }
    
    // 读取索引表
    std::vector<ChunkIndexEntry> entries(header_.indexCount);
    fseek(f, static_cast<long>(header_.indexOffset), SEEK_SET);
    if (fread(entries.data(), sizeof(ChunkIndexEntry), header_.indexCount, f) != header_.indexCount) {
        fclose(f);
        return false;
    }
    
    // 加载每个区块
    chunks_.clear();
    chunks_.reserve(entries.size());
    
    for (const auto& entry : entries) {
        // 读取压缩数据
        std::vector<uint8_t> compressed(entry.compressedSize);
        fseek(f, static_cast<long>(entry.fileOffset), SEEK_SET);
        if (fread(compressed.data(), 1, entry.compressedSize, f) != entry.compressedSize) {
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
            continue;
        }
        
        // 解析区块
        TestChunk chunk;
        chunk.chunkX = entry.chunkX;  // 从索引获取坐标
        chunk.chunkZ = entry.chunkZ;
        if (parseChunk(decompressed, chunk)) {
            chunks_.push_back(std::move(chunk));
        }
    }
    
    fclose(f);
    regionLoaded_ = true;
    return true;
}

TestChunk* TestRegionLoader::getChunk(int32_t cx, int32_t cz) {
    for (auto& c : chunks_) {
        if (c.chunkX == cx && c.chunkZ == cz) return &c;
    }
    return nullptr;
}

const TestChunk* TestRegionLoader::getChunk(int32_t cx, int32_t cz) const {
    for (const auto& c : chunks_) {
        if (c.chunkX == cx && c.chunkZ == cz) return &c;
    }
    return nullptr;
}

int TestRegionLoader::getTotalSections() const {
    int total = 0;
    for (const auto& c : chunks_) {
        total += static_cast<int>(c.sections.size());
    }
    return total;
}

int TestRegionLoader::getTotalLightSources() const {
    if (!registry_.isLoaded()) return 0;
    
    int total = 0;
    for (const auto& c : chunks_) {
        for (const auto& s : c.sections) {
            total += s.countLightSources(registry_);
        }
    }
    return total;
}

void TestRegionLoader::clear() {
    chunks_.clear();
    regionLoaded_ = false;
    std::memset(&header_, 0, sizeof(header_));
}

bool TestRegionLoader::parseChunk(const std::vector<uint8_t>& data, TestChunk& chunk) {
    if (data.size() < 16) return false;
    
    size_t offset = 0;
    
    // ========================================================================
    // 1. ChunkDataHeader (16 bytes) - 新 V3 格式
    //    [0-3]   chunkX (int32)
    //    [4-7]   chunkZ (int32)
    //    [8]     sectionCount (uint8)
    //    [9]     heightmapFlags (uint8)
    //    [10-15] 保留
    // ========================================================================
    int32_t chunkX, chunkZ;
    std::memcpy(&chunkX, data.data() + offset, 4);
    offset += 4;
    std::memcpy(&chunkZ, data.data() + offset, 4);
    offset += 4;
    
    chunk.chunkX = chunkX;
    chunk.chunkZ = chunkZ;
    
    uint8_t sectionCount = data[offset];
    offset += 1;
    
    uint8_t heightmapFlags = data[offset];
    chunk.heightmapFlags = heightmapFlags;
    offset += 1;
    
    offset += 6;  // 保留 (包括填充到 16 字节)
    
    // ========================================================================
    // 2. 高度图数据 - 固定内存布局 (2048 bytes)
    //    按类型顺序: WORLD_SURFACE, MOTION_BLOCKING, OCEAN_FLOOR, MOTION_BLOCKING_NO_LEAVES
    //    每种 512 bytes = 256 × int16
    // ========================================================================
    auto readHeightmap = [&]() -> std::vector<int16_t> {
        std::vector<int16_t> hm(256);
        if (offset + 512 <= data.size()) {
            std::memcpy(hm.data(), data.data() + offset, 512);
            offset += 512;
        }
        return hm;
    };
    
    // 按新格式顺序读取: WORLD_SURFACE(0), MOTION_BLOCKING(1), OCEAN_FLOOR(2), MOTION_BLOCKING_NO_LEAVES(3)
    if (heightmapFlags & 0x01) {  // WORLD_SURFACE (bit 0)
        chunk.worldSurface = readHeightmap();
    }
    if (heightmapFlags & 0x02) {  // MOTION_BLOCKING (bit 1)
        chunk.motionBlocking = readHeightmap();
    }
    if (heightmapFlags & 0x04) {  // OCEAN_FLOOR (bit 2)
        chunk.oceanFloor = readHeightmap();
    }
    if (heightmapFlags & 0x08) {  // MOTION_BLOCKING_NO_LEAVES (bit 3)
        chunk.motionBlockingNoLeaves = readHeightmap();
    }
    
    // ========================================================================
    // 3. Sections - 新格式
    //    每个 Section: 8 bytes 头部 + 8192 blocks + 4096 light + 128 LOD
    // ========================================================================
    for (uint8_t i = 0; i < sectionCount; ++i) {
        if (offset + 8 > data.size()) break;
        
        TestSection section;
        
        // Section Header (8 bytes)
        // [0] sectionY
        // [1] flags
        // [2] state
        // [3] reserved
        // [4-7] dataFlags
        section.sectionY = static_cast<int8_t>(data[offset]);
        section.flags = data[offset + 1];
        // data[offset + 2] = state
        // data[offset + 3] = reserved
        uint32_t dataFlags;
        std::memcpy(&dataFlags, data.data() + offset + 4, 4);
        offset += 8;
        
        // Block Data (8192 bytes)
        if (dataFlags & 0x01) {
            section.blocks.resize(4096);
            if (offset + SECTION_BLOCK_DATA_SIZE <= data.size()) {
                std::memcpy(section.blocks.data(), data.data() + offset, SECTION_BLOCK_DATA_SIZE);
                offset += SECTION_BLOCK_DATA_SIZE;
            }
        } else {
            section.blocks.resize(4096, 0);
        }
        
        // Light Data (4096 bytes): blockLight(2048) + skyLight(2048)
        if (dataFlags & 0x02) {
            section.blockLight.resize(SECTION_BLOCK_LIGHT_SIZE);
            section.skyLight.resize(SECTION_SKY_LIGHT_SIZE);
            if (offset + SECTION_BLOCK_LIGHT_SIZE + SECTION_SKY_LIGHT_SIZE <= data.size()) {
                std::memcpy(section.blockLight.data(), data.data() + offset, SECTION_BLOCK_LIGHT_SIZE);
                offset += SECTION_BLOCK_LIGHT_SIZE;
                std::memcpy(section.skyLight.data(), data.data() + offset, SECTION_SKY_LIGHT_SIZE);
                offset += SECTION_SKY_LIGHT_SIZE;
            }
        } else {
            section.blockLight.resize(SECTION_BLOCK_LIGHT_SIZE, 0);
            section.skyLight.resize(SECTION_SKY_LIGHT_SIZE, 0);
        }
        
        // LOD Header (128 bytes) - 注意是完整的 128 字节，不是 12 字节
        if (offset + 128 <= data.size()) {
            std::memcpy(&section.lod, data.data() + offset, sizeof(LODHeader));
            offset += 128;  // 跳过完整的 128 字节
        }
        
        chunk.sections.push_back(std::move(section));
    }
    
    return true;
}

bool TestRegionLoader::parseSection(const uint8_t* data, size_t& offset, TestSection& section) {
    // 此函数已弃用，解析逻辑现在在 parseChunk 中
    return false;
}

// ============================================================================
// TestLightEnvironment 实现
// ============================================================================

bool TestLightEnvironment::setup(const std::string& regionPath, const std::string& registryPath) {
    if (!registryPath.empty()) {
        if (!loader.loadRegistry(registryPath)) {
            return false;
        }
    }
    
    return loader.loadRegion(regionPath);
}

uint16_t TestLightEnvironment::getBlock(int32_t cx, int32_t cz, int x, int y, int z) const {
    const TestChunk* chunk = loader.getChunk(cx, cz);
    if (!chunk) return 0;
    return chunk->getBlock(x, y, z);
}

int TestLightEnvironment::getBlockLight(int32_t cx, int32_t cz, int x, int y, int z) const {
    const TestChunk* chunk = loader.getChunk(cx, cz);
    if (!chunk) return 0;
    return chunk->getBlockLight(x, y, z);
}

int TestLightEnvironment::getSkyLight(int32_t cx, int32_t cz, int x, int y, int z) const {
    const TestChunk* chunk = loader.getChunk(cx, cz);
    if (!chunk) return 15;
    return chunk->getSkyLight(x, y, z);
}

int TestLightEnvironment::getEmission(uint16_t blockId) const {
    return loader.getRegistry().getEmission(blockId);
}

int TestLightEnvironment::getOpacity(uint16_t blockId) const {
    return loader.getRegistry().getOpacity(blockId);
}

std::vector<TestLightEnvironment::LightSource> TestLightEnvironment::findAllLightSources() const {
    std::vector<LightSource> sources;
    
    if (!loader.isRegistryLoaded()) return sources;
    
    for (const auto& chunk : loader.getChunks()) {
        for (const auto& section : chunk.sections) {
            for (int y = 0; y < 16; y++) {
                for (int z = 0; z < 16; z++) {
                    for (int x = 0; x < 16; x++) {
                        uint16_t blockId = section.getBlock(x, y, z);
                        int emission = loader.getRegistry().getEmission(blockId);
                        if (emission > 0) {
                            LightSource src;
                            src.cx = chunk.chunkX;
                            src.cz = chunk.chunkZ;
                            src.x = x;
                            src.y = section.sectionY * 16 + y;
                            src.z = z;
                            src.blockId = blockId;
                            src.emission = emission;
                            sources.push_back(src);
                        }
                    }
                }
            }
        }
    }
    
    return sources;
}

bool TestLightEnvironment::verifyBlockLightPropagation(const LightSource& source, int radius) const {
    // 验证光源位置的光照值
    int lightAtSource = getBlockLight(source.cx, source.cz, 
                                       source.x, source.y, source.z);
    
    // 光源位置应该有光
    if (lightAtSource < source.emission) {
        return false;
    }
    
    // TODO: 验证光照衰减
    // 这需要更复杂的实现来处理跨区块访问
    
    return true;
}

} // namespace test
} // namespace crust
