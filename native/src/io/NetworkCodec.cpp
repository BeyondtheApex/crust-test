#include "crust_api.h"
#include "io/VarInt.h"
#include "io/NetworkPalette.h"
#include "io/SectionDirectCodec.h"
#include "memory/SectionPool.h"

using namespace crust;
using namespace crust::io;

// 光照编解码常量
static constexpr int LIGHT_DATA_SIZE = 2048;

// ============================================================================
// Section 直接编解码 (使用 C++ Section 数据，通过 Java 安全句柄)
// ============================================================================

extern "C" int32_t crust_encodeSectionDirect(
    uint8_t* outputBuffer,
    int32_t outputBufferSize,
    uint32_t sectionHandle
) {
        if (!outputBuffer) return -10;
        
        Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
        if (!section) return -20;  // 句柄无效
        
        ByteBuffer buffer(outputBuffer, outputBufferSize);
        int result = SectionDirectCodec::encode(buffer, section);
        if (result < 0) return -30 + result;  // 编码失败，返回 -31 等
        return result;
}

extern "C" int32_t crust_decodeSectionDirect(
    const uint8_t* inputBuffer,
    int32_t inputBufferSize,
    uint32_t sectionHandle
) {
        if (!inputBuffer) {
            return -1;
        }
        
        Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
        if (!section) {
            return -2;
        }
        
        // 确保 Section 已 inflate
        SectionData* data = section->ensureInflated();
        if (!data) {
            return -6;
        }
        
        ByteBuffer buffer(const_cast<uint8_t*>(inputBuffer), inputBufferSize);
    return SectionDirectCodec::decode(buffer, section);
}

extern "C" int32_t crust_calculateSectionEncodedSizeDirect(uint32_t sectionHandle) {
        Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
        if (!section) {
            return -1;
        }
        
        return SectionDirectCodec::calculateEncodedSize(section);
}

// ============================================================================
// Section 网络编码 (使用指针)
// ============================================================================

extern "C" int32_t crust_calculateEncodedSizeByPtr(void* sectionPtr) {
    if (!sectionPtr) return -1;
    
    Section* section = static_cast<Section*>(sectionPtr);
    return SectionDirectCodec::calculateEncodedSize(section);
}

extern "C" int32_t crust_encodeSectionByPtr(
    void* sectionPtr,
    uint8_t* outputBuffer,
    int32_t outputBufferSize
) {
    if (!sectionPtr || !outputBuffer) return -10;
    
    Section* section = static_cast<Section*>(sectionPtr);
    ByteBuffer buffer(outputBuffer, outputBufferSize);
    int result = SectionDirectCodec::encode(buffer, section);
    if (result < 0) return -30 + result;
    return result;
}

// ============================================================================
// 光照数据直接访问
// ============================================================================

extern "C" const uint8_t* crust_getBlockLightDataDirect(uint32_t sectionHandle) {
    Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
    if (!section) return nullptr;
    
    SectionData* data = section->getSectionData();
    return LightDirectCodec::getBlockLightData(data);
}

extern "C" const uint8_t* crust_getSkyLightDataDirect(uint32_t sectionHandle) {
    Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
    if (!section) return nullptr;
    
    SectionData* data = section->getSectionData();
    return LightDirectCodec::getSkyLightData(data);
}

extern "C" void crust_setBlockLightDataDirect(uint32_t sectionHandle, const uint8_t* lightData) {
    if (!lightData) return;
    
    Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
    if (!section) return;
    
    SectionData* data = section->ensureInflated();
    LightDirectCodec::setBlockLightData(data, lightData);
}

extern "C" void crust_setSkyLightDataDirect(uint32_t sectionHandle, const uint8_t* lightData) {
    if (!lightData) return;
    
    Section* section = SectionPool::getInstance().getByJavaHandle(static_cast<int>(sectionHandle));
    if (!section) return;
    
    SectionData* data = section->ensureInflated();
    LightDirectCodec::setSkyLightData(data, lightData);
}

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
