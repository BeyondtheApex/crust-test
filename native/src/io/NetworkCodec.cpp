#include "crust_api.h"
#include "io/VarInt.h"
#include "io/NetworkPalette.h"
#include "io/SectionDirectCodec.h"

using namespace crust;
using namespace crust::io;

// 光照编解码常量
static constexpr int LIGHT_DATA_SIZE = 2048;

// ============================================================================
// 注意：独立的 Section 编码 API (crust_encodeSectionByPtr/crust_calculateEncodedSizeByPtr) 已移除。
// Section 的编码现在通过 ChunkColumn 进行，以确保正确的 Per-World 池隔离。
// ============================================================================

// ============================================================================
// Section 通用编解码 (使用外部数组，兼容旧接口)
// ============================================================================

extern "C" int32_t crust_encodeSectionNetwork(
    uint8_t* outputBuffer,
    int32_t outputBufferSize,
    int16_t nonEmptyBlockCount,
    const int32_t* blockStates,
    const int32_t* biomes
) {
        if (!outputBuffer || !blockStates || !biomes) return -1;
        
        ByteBuffer buffer(outputBuffer, outputBufferSize);
        size_t startPos = buffer.getPosition();
        
        // 写入 nonEmptyBlockCount
        if (!buffer.writeShort(nonEmptyBlockCount)) return -1;
        
        // 编码方块
        int blockBytes = PalettedContainerCodec::encode(
            buffer, blockStates, ContainerStrategy::SECTION_STATES);
        if (blockBytes < 0) return -1;
        
        // 编码生物群系
        int biomeBytes = PalettedContainerCodec::encode(
            buffer, biomes, ContainerStrategy::SECTION_BIOMES);
        if (biomeBytes < 0) return -1;
        
        return static_cast<int32_t>(buffer.getPosition() - startPos);
}

extern "C" int32_t crust_decodeSectionNetwork(
    const uint8_t* inputBuffer,
    int32_t inputBufferSize,
    int16_t* nonEmptyBlockCount,
    int32_t* blockStates,
    int32_t* biomes
) {
        if (!inputBuffer || !nonEmptyBlockCount || !blockStates || !biomes) return -1;
        
        ByteBuffer buffer(const_cast<uint8_t*>(inputBuffer), inputBufferSize);
        size_t startPos = buffer.getPosition();
        
        // 读取 nonEmptyBlockCount
        if (!buffer.readShort(*nonEmptyBlockCount)) return -1;
        
        // 解码方块
        int blockBytes = PalettedContainerCodec::decode(
            buffer, blockStates, ContainerStrategy::SECTION_STATES);
        if (blockBytes < 0) return -1;
        
        // 解码生物群系
        int biomeBytes = PalettedContainerCodec::decode(
            buffer, biomes, ContainerStrategy::SECTION_BIOMES);
        if (biomeBytes < 0) return -1;
        
        return static_cast<int32_t>(buffer.getPosition() - startPos);
}

extern "C" int32_t crust_calculateSectionEncodedSize(
    const int32_t* blockStates,
    const int32_t* biomes
) {
        if (!blockStates || !biomes) return -1;
        
        int size = 2; // nonEmptyBlockCount (short)
        size += PalettedContainerCodec::calculateEncodedSize(
            blockStates, ContainerStrategy::SECTION_STATES);
        size += PalettedContainerCodec::calculateEncodedSize(
            biomes, ContainerStrategy::SECTION_BIOMES);
        return size;
}

// ============================================================================
// Light 编解码 (内联实现，不依赖 LightCodec)
// ============================================================================

extern "C" void crust_encodeSectionLight(
    uint8_t* output,
    const uint8_t* lightValues
) {
    if (!output || !lightValues) return;
    // 4096个光照值 (0-15) -> 2048字节 nibble array
    for (int i = 0; i < LIGHT_DATA_SIZE; ++i) {
        uint8_t low = lightValues[i * 2] & 0x0F;
        uint8_t high = lightValues[i * 2 + 1] & 0x0F;
        output[i] = low | (high << 4);
    }
}

extern "C" void crust_decodeSectionLight(
    uint8_t* lightValues,
    const uint8_t* input
) {
    if (!lightValues || !input) return;
    // 2048字节 nibble array -> 4096个光照值 (0-15)
    for (int i = 0; i < LIGHT_DATA_SIZE; ++i) {
        lightValues[i * 2] = input[i] & 0x0F;
        lightValues[i * 2 + 1] = (input[i] >> 4) & 0x0F;
    }
}

extern "C" uint8_t crust_getLight(const uint8_t* data, int32_t x, int32_t y, int32_t z) {
    if (!data) return 0;
    // Minecraft 使用 (y << 8) | (z << 4) | x 的索引顺序
    int index = (y << 8) | (z << 4) | x;
    int byteIndex = index >> 1;
    
    if (index & 1) {
        return (data[byteIndex] >> 4) & 0x0F;
    } else {
        return data[byteIndex] & 0x0F;
    }
}

extern "C" void crust_setLight(uint8_t* data, int32_t x, int32_t y, int32_t z, uint8_t value) {
    if (!data) return;
    int index = (y << 8) | (z << 4) | x;
    int byteIndex = index >> 1;
    
    if (index & 1) {
        data[byteIndex] = (data[byteIndex] & 0x0F) | ((value & 0x0F) << 4);
    } else {
        data[byteIndex] = (data[byteIndex] & 0xF0) | (value & 0x0F);
    }
}

// ============================================================================
// VarInt 工具函数
// ============================================================================

extern "C" int32_t crust_getVarIntSize(int32_t value) {
    return VarInt::getByteSize(value);
}

extern "C" int32_t crust_writeVarInt(uint8_t* buffer, int32_t bufferSize, int32_t value) {
    if (!buffer || bufferSize < 1) return -1;
    
    ByteBuffer buf(buffer, bufferSize);
    if (!buf.writeVarInt(value)) return -1;
    return static_cast<int32_t>(buf.getPosition());
}

extern "C" int32_t crust_readVarInt(const uint8_t* buffer, int32_t bufferSize, int32_t* value) {
    if (!buffer || !value || bufferSize < 1) return -1;
    
    ByteBuffer buf(const_cast<uint8_t*>(buffer), bufferSize);
    if (!buf.readVarInt(*value)) return -1;
    return static_cast<int32_t>(buf.getPosition());
}

// ============================================================================
// Column Section 编解码 API (通过 ChunkColumn 指针访问)
// ============================================================================

#include "world/ChunkColumn.h"
#include "world/World.h"

extern "C" int32_t crust_encodeColumnSection(
    void* columnPtr,
    int sectionY,
    uint8_t* outputBuffer,
    int32_t bufferSize
) {
    if (!columnPtr || !outputBuffer || bufferSize <= 0) return -1;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return -1;
    
    // 获取 SectionDataPool
    World* world = column->getWorld();
    if (!world) return -1;
    SectionDataPool& pool = world->getContext().getSectionDataPool();
    
    // 使用 SectionDirectCodec 编码
    ByteBuffer buffer(outputBuffer, bufferSize);
    int bytesWritten = SectionDirectCodec::encode(buffer, section, pool);
    
    return bytesWritten;
}

extern "C" int32_t crust_decodeColumnSection(
    void* columnPtr,
    int sectionY,
    const uint8_t* inputBuffer,
    int32_t bufferSize
) {
    if (!columnPtr || !inputBuffer || bufferSize <= 0) return -1;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return -1;
    
    // 获取 SectionDataPool
    World* world = column->getWorld();
    if (!world) return -1;
    SectionDataPool& pool = world->getContext().getSectionDataPool();
    
    // 使用 SectionDirectCodec 解码
    ByteBuffer buffer(const_cast<uint8_t*>(inputBuffer), bufferSize);
    int bytesRead = SectionDirectCodec::decode(buffer, section, pool);
    
    return bytesRead;
}

extern "C" int32_t crust_calculateColumnSectionEncodedSize(
    void* columnPtr,
    int sectionY
) {
    if (!columnPtr) return -1;
    
    ChunkColumn* column = static_cast<ChunkColumn*>(columnPtr);
    Section* section = column->getSection(sectionY);
    if (!section) return -1;
    
    // 获取 SectionDataPool
    World* world = column->getWorld();
    if (!world) return -1;
    SectionDataPool& pool = world->getContext().getSectionDataPool();
    
    return SectionDirectCodec::calculateEncodedSize(section, pool);
}
