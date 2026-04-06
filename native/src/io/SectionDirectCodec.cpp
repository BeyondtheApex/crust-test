#include "io/SectionDirectCodec.h"
#include "io/VarInt.h"
#include "memory/SectionDataPool.h"
#include "Logger.h"
#include <cstring>
#include <vector>
#include <unordered_map>

namespace crust {
namespace io {

// ============================================================================
// SectionDirectCodec 实现
// ============================================================================

int SectionDirectCodec::encode(ByteBuffer& buffer, Section* section, SectionDataPool& pool) {
    if (!section) return -1;
    
    // 确保 Section 已 inflate
    SectionData* data = section->ensureInflated(pool);
    if (!data) return -1;
    
    return encodeData(buffer, data);
}

int SectionDirectCodec::encodeData(ByteBuffer& buffer, const SectionData* data) {
    if (!data) return -1;
    
    size_t startPos = buffer.getPosition();
    
    // 1. 计算非空方块数量
    int16_t nonEmptyCount = 0;
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        if (data->blocks[i] != 0) {  // 0 = 空气
            ++nonEmptyCount;
        }
    }
    
    // 2. 写入 nonEmptyBlockCount (big-endian short)
    if (!buffer.writeShort(nonEmptyCount)) return -1;
    
    // 3. 编码方块状态 (uint16_t → int32_t，直接转换)
    std::vector<int32_t> networkBlocks(SECTION_VOLUME);
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        networkBlocks[i] = static_cast<int32_t>(data->blocks[i]);
    }
    
    int blockBytes = PalettedContainerCodec::encode(
        buffer, networkBlocks.data(), ContainerStrategy::SECTION_STATES);
    if (blockBytes < 0) return -1;
    
    // 4. 编码生物群系
    int biomeBytes = encodeBiomes(buffer, data->header);
    if (biomeBytes < 0) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int SectionDirectCodec::encodeBiomes(ByteBuffer& buffer, const SectionHeader& header) {
    size_t startPos = buffer.getPosition();
    
    // 将本地 biome 数据转换为网络格式
    std::vector<int32_t> networkBiomes(BIOME_SAMPLE_COUNT);
    
    if (header.hasSingleBiome()) {
        // 单一 biome 优化
        int32_t biomeId = static_cast<int32_t>(header.dominant_biome_id);
        for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
            networkBiomes[i] = biomeId;
        }
    } else {
        // 多 biome：通过调色板查询
        for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
            uint8_t paletteIndex = header.biome_indices[i];
            uint16_t localBiomeId = (paletteIndex < header.biome_palette_size) 
                                  ? header.biome_palette[paletteIndex]
                                  : header.dominant_biome_id;
            networkBiomes[i] = static_cast<int32_t>(localBiomeId);
        }
    }
    
    int biomeBytes = PalettedContainerCodec::encode(
        buffer, networkBiomes.data(), ContainerStrategy::SECTION_BIOMES);
    if (biomeBytes < 0) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int SectionDirectCodec::decode(ByteBuffer& buffer, Section* section, SectionDataPool& pool) {
    if (!section) return -1;
    
    // 确保 Section 已 inflate
    SectionData* data = section->ensureInflated(pool);
    if (!data) return -1;
    
    return decodeData(buffer, data);
}

int SectionDirectCodec::decodeData(ByteBuffer& buffer, SectionData* data) {
    if (!data) return -1;
    
    size_t startPos = buffer.getPosition();
    
    // 1. 读取 nonEmptyBlockCount (忽略，我们自己计算)
    int16_t nonEmptyCount;
    if (!buffer.readShort(nonEmptyCount)) return -1;
    
    // 2. 解码方块状态
    std::vector<int32_t> networkBlocks(SECTION_VOLUME);
    int blockBytes = PalettedContainerCodec::decode(
        buffer, networkBlocks.data(), ContainerStrategy::SECTION_STATES);
    if (blockBytes < 0) return -1;
    
    // 转换为本地 uint16_t（直接截断，ID 本身 < 65536）
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        data->blocks[i] = static_cast<uint16_t>(networkBlocks[i]);
    }
    
    // 3. 解码生物群系
    int biomeBytes = decodeBiomes(buffer, data->header);
    if (biomeBytes < 0) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int SectionDirectCodec::decodeBiomes(ByteBuffer& buffer, SectionHeader& header) {
    size_t startPos = buffer.getPosition();
    
    // 解码网络 biome 数据
    std::vector<int32_t> networkBiomes(BIOME_SAMPLE_COUNT);
    int biomeBytes = PalettedContainerCodec::decode(
        buffer, networkBiomes.data(), ContainerStrategy::SECTION_BIOMES);
    if (biomeBytes < 0) return -1;
    
    // 构建本地调色板
    std::unordered_map<uint16_t, uint8_t> localToIndex;
    header.biome_palette_size = 0;
    
    for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
        uint16_t localBiomeId = static_cast<uint16_t>(networkBiomes[i]);
        
        auto it = localToIndex.find(localBiomeId);
        if (it == localToIndex.end()) {
            if (header.biome_palette_size < BIOME_PALETTE_MAX_SIZE) {
                uint8_t index = static_cast<uint8_t>(header.biome_palette_size);
                header.biome_palette[index] = localBiomeId;
                localToIndex[localBiomeId] = index;
                header.biome_indices[i] = index;
                ++header.biome_palette_size;
            } else {
                // 调色板满了，使用第一个
                header.biome_indices[i] = 0;
            }
        } else {
            header.biome_indices[i] = it->second;
        }
    }
    
    // 设置主导 biome
    if (header.biome_palette_size > 0) {
        header.dominant_biome_id = header.biome_palette[0];
    }
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

// ============================================================================
// Biome-only 编码 (用于 ClientboundChunksBiomesPacket)
// ============================================================================

int SectionDirectCodec::encodeBiomesOnly(ByteBuffer& buffer, Section* section, SectionDataPool& pool) {
    if (!section) return -1;
    
    SectionData* data = section->ensureInflated(pool);
    if (!data) return -1;
    
    return encodeBiomes(buffer, data->header);
}

int SectionDirectCodec::calculateBiomesEncodedSize(Section* section, SectionDataPool& pool) {
    if (!section) return -1;
    
    SectionData* data = section->ensureInflated(pool);
    if (!data) return -1;
    
    std::vector<int32_t> networkBiomes(BIOME_SAMPLE_COUNT);
    for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
        uint8_t paletteIndex = data->header.biome_indices[i];
        uint16_t localBiomeId = (paletteIndex < data->header.biome_palette_size)
                              ? data->header.biome_palette[paletteIndex]
                              : data->header.dominant_biome_id;
        networkBiomes[i] = static_cast<int32_t>(localBiomeId);
    }
    
    return PalettedContainerCodec::calculateEncodedSize(
        networkBiomes.data(), ContainerStrategy::SECTION_BIOMES);
}

int SectionDirectCodec::calculateEncodedSize(Section* section, SectionDataPool& pool) {
    if (!section) return -1;
    
    SectionData* data = section->ensureInflated(pool);
    if (!data) return -1;
    
    return calculateEncodedSizeData(data);
}

int SectionDirectCodec::calculateEncodedSizeData(const SectionData* data) {
    if (!data) return -1;
    
    int size = 2; // nonEmptyBlockCount (short)
    
    // 方块数据大小
    std::vector<int32_t> networkBlocks(SECTION_VOLUME);
    for (int i = 0; i < SECTION_VOLUME; ++i) {
        networkBlocks[i] = static_cast<int32_t>(data->blocks[i]);
    }
    size += PalettedContainerCodec::calculateEncodedSize(
        networkBlocks.data(), ContainerStrategy::SECTION_STATES);
    
    // Biome 数据大小
    std::vector<int32_t> networkBiomes(BIOME_SAMPLE_COUNT);
    for (int i = 0; i < BIOME_SAMPLE_COUNT; ++i) {
        uint8_t paletteIndex = data->header.biome_indices[i];
        uint16_t localBiomeId = (paletteIndex < data->header.biome_palette_size)
                              ? data->header.biome_palette[paletteIndex]
                              : data->header.dominant_biome_id;
        networkBiomes[i] = static_cast<int32_t>(localBiomeId);
    }
    size += PalettedContainerCodec::calculateEncodedSize(
        networkBiomes.data(), ContainerStrategy::SECTION_BIOMES);
    
    return size;
}

// ============================================================================
// LightDirectCodec 实现
// ============================================================================

const uint8_t* LightDirectCodec::getBlockLightData(const SectionData* data) {
    return data ? data->block_light : nullptr;
}

const uint8_t* LightDirectCodec::getSkyLightData(const SectionData* data) {
    return data ? data->sky_light : nullptr;
}

void LightDirectCodec::setBlockLightData(SectionData* data, const uint8_t* lightData) {
    if (data && lightData) {
        std::memcpy(data->block_light, lightData, SECTION_BLOCK_LIGHT_SIZE);
    }
}

void LightDirectCodec::setSkyLightData(SectionData* data, const uint8_t* lightData) {
    if (data && lightData) {
        std::memcpy(data->sky_light, lightData, SECTION_SKY_LIGHT_SIZE);
    }
}

} // namespace io
} // namespace crust
