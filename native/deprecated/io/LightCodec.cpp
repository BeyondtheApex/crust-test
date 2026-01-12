#include "io/LightCodec.h"

namespace crust {
namespace io {

// ============================================================================
// BitSet 读写
// ============================================================================

bool LightCodec::writeBitSet(ByteBuffer& buffer, const uint64_t* data, int longCount) {
    if (!buffer.writeVarInt(longCount)) return false;
    
    for (int i = 0; i < longCount; ++i) {
        if (!buffer.writeLong(static_cast<int64_t>(data[i]))) return false;
    }
    return true;
}

bool LightCodec::readBitSet(ByteBuffer& buffer, uint64_t* data, int maxLongCount, int& actualLongCount) {
    int32_t count;
    if (!buffer.readVarInt(count)) return false;
    
    actualLongCount = count;
    if (count > maxLongCount) return false;
    
    for (int i = 0; i < count; ++i) {
        int64_t value;
        if (!buffer.readLong(value)) return false;
        data[i] = static_cast<uint64_t>(value);
    }
    return true;
}

// ============================================================================
// 光照列表读写
// ============================================================================

bool LightCodec::writeLightList(ByteBuffer& buffer, const uint8_t* const* data, int count) {
    if (!buffer.writeVarInt(count)) return false;
    
    for (int i = 0; i < count; ++i) {
        // 写入长度 (固定2048)
        if (!buffer.writeVarInt(LIGHT_DATA_SIZE)) return false;
        // 写入数据
        if (!buffer.writeBytes(data[i], LIGHT_DATA_SIZE)) return false;
    }
    return true;
}

bool LightCodec::readLightList(ByteBuffer& buffer, uint8_t** data, int maxCount, int& actualCount) {
    int32_t count;
    if (!buffer.readVarInt(count)) return false;
    
    actualCount = count;
    if (count > maxCount) return false;
    
    for (int i = 0; i < count; ++i) {
        int32_t length;
        if (!buffer.readVarInt(length)) return false;
        if (length != LIGHT_DATA_SIZE) return false;
        
        if (!buffer.readBytes(data[i], LIGHT_DATA_SIZE)) return false;
    }
    return true;
}

// ============================================================================
// 编码/解码
// ============================================================================

int LightCodec::encode(ByteBuffer& buffer,
                       int sectionCount,
                       const uint64_t* skyLightMask, int skyMaskLongCount,
                       const uint64_t* blockLightMask, int blockMaskLongCount,
                       const uint64_t* emptySkyLightMask, int emptySkyMaskLongCount,
                       const uint64_t* emptyBlockLightMask, int emptyBlockMaskLongCount,
                       const uint8_t* const* skyLightData, int skyLightCount,
                       const uint8_t* const* blockLightData, int blockLightCount) {
    size_t startPos = buffer.getPosition();
    
    // 写入4个BitSet
    if (!writeBitSet(buffer, skyLightMask, skyMaskLongCount)) return -1;
    if (!writeBitSet(buffer, blockLightMask, blockMaskLongCount)) return -1;
    if (!writeBitSet(buffer, emptySkyLightMask, emptySkyMaskLongCount)) return -1;
    if (!writeBitSet(buffer, emptyBlockLightMask, emptyBlockMaskLongCount)) return -1;
    
    // 写入光照数据列表
    if (!writeLightList(buffer, skyLightData, skyLightCount)) return -1;
    if (!writeLightList(buffer, blockLightData, blockLightCount)) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int LightCodec::decode(ByteBuffer& buffer,
                       uint64_t* skyLightMask, int& skyMaskLongCount,
                       uint64_t* blockLightMask, int& blockMaskLongCount,
                       uint64_t* emptySkyLightMask, int& emptySkyMaskLongCount,
                       uint64_t* emptyBlockLightMask, int& emptyBlockMaskLongCount,
                       uint8_t** skyLightData, int maxSkyLight, int& skyLightCount,
                       uint8_t** blockLightData, int maxBlockLight, int& blockLightCount) {
    size_t startPos = buffer.getPosition();
    
    // 假设最大 4 个 long (256 sections)
    const int maxMaskLongs = 4;
    
    // 读取4个BitSet
    if (!readBitSet(buffer, skyLightMask, maxMaskLongs, skyMaskLongCount)) return -1;
    if (!readBitSet(buffer, blockLightMask, maxMaskLongs, blockMaskLongCount)) return -1;
    if (!readBitSet(buffer, emptySkyLightMask, maxMaskLongs, emptySkyMaskLongCount)) return -1;
    if (!readBitSet(buffer, emptyBlockLightMask, maxMaskLongs, emptyBlockMaskLongCount)) return -1;
    
    // 读取光照数据列表
    if (!readLightList(buffer, skyLightData, maxSkyLight, skyLightCount)) return -1;
    if (!readLightList(buffer, blockLightData, maxBlockLight, blockLightCount)) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

// ============================================================================
// Section 光照编解码 (nibble array)
// ============================================================================

void LightCodec::encodeSectionLight(uint8_t* output, const uint8_t* lightValues) {
    for (int i = 0; i < LIGHT_DATA_SIZE; ++i) {
        uint8_t low = lightValues[i * 2] & 0x0F;
        uint8_t high = lightValues[i * 2 + 1] & 0x0F;
        output[i] = low | (high << 4);
    }
}

void LightCodec::decodeSectionLight(uint8_t* lightValues, const uint8_t* input) {
    for (int i = 0; i < LIGHT_DATA_SIZE; ++i) {
        lightValues[i * 2] = input[i] & 0x0F;
        lightValues[i * 2 + 1] = (input[i] >> 4) & 0x0F;
    }
}

uint8_t LightCodec::getLight(const uint8_t* data, int x, int y, int z) {
    // Minecraft 使用 (y << 8) | (z << 4) | x 的索引顺序
    int index = (y << 8) | (z << 4) | x;
    int byteIndex = index >> 1;
    
    if (index & 1) {
        return (data[byteIndex] >> 4) & 0x0F;
    } else {
        return data[byteIndex] & 0x0F;
    }
}

void LightCodec::setLight(uint8_t* data, int x, int y, int z, uint8_t value) {
    int index = (y << 8) | (z << 4) | x;
    int byteIndex = index >> 1;
    
    if (index & 1) {
        data[byteIndex] = (data[byteIndex] & 0x0F) | ((value & 0x0F) << 4);
    } else {
        data[byteIndex] = (data[byteIndex] & 0xF0) | (value & 0x0F);
    }
}

} // namespace io
} // namespace crust
