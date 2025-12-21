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
    
    // 读取区块头部
    std::memcpy(&chunk.chunkX, data.data(), 4);
    std::memcpy(&chunk.chunkZ, data.data() + 4, 4);
    uint8_t sectionCount = data[8];
    
    size_t offset = 16;
    
    for (int i = 0; i < sectionCount && offset < data.size(); i++) {
        TestSection section;
        if (parseSection(data.data(), offset, section)) {
            chunk.sections.push_back(std::move(section));
        }
    }
    
    return true;
}

bool TestRegionLoader::parseSection(const uint8_t* data, size_t& offset, TestSection& section) {
    // Section 头部 (8 bytes)
    section.sectionY = static_cast<int8_t>(data[offset]);
    section.flags = data[offset + 1];
    section.state = data[offset + 2];
    // data[offset + 3] = reserved
    // data[offset + 4..7] = dataFlags (unused here)
    offset += 8;
    
    // 方块数据 (8192 bytes = 4096 * 16bit)
    section.blocks.resize(4096);
    std::memcpy(section.blocks.data(), data + offset, SECTION_BLOCK_DATA_SIZE);
    offset += SECTION_BLOCK_DATA_SIZE;
    
    // 光照数据
    section.blockLight.resize(SECTION_BLOCK_LIGHT_SIZE);
    std::memcpy(section.blockLight.data(), data + offset, SECTION_BLOCK_LIGHT_SIZE);
    offset += SECTION_BLOCK_LIGHT_SIZE;
    
    section.skyLight.resize(SECTION_SKY_LIGHT_SIZE);
    std::memcpy(section.skyLight.data(), data + offset, SECTION_SKY_LIGHT_SIZE);
    offset += SECTION_SKY_LIGHT_SIZE;
    
    // LOD Header (12 bytes)
    std::memcpy(&section.lod, data + offset, sizeof(LODHeader));
    offset += sizeof(LODHeader);
    
    return true;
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
