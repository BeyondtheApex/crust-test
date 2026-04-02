/**
 * NetworkPalette.cpp - 调色板网络编解码实现
 */

#include "io/NetworkPalette.h"
#include <algorithm>
#include <unordered_map>
#include <cstring>

namespace crust {
namespace io {

// ============================================================================
// CodecProfile 单例
// ============================================================================

CodecProfile& CodecProfile::instance() {
    static CodecProfile profile;
    return profile;
}

// ============================================================================
// ContainerStrategy 静态实例
// ============================================================================

const ContainerStrategy ContainerStrategy::SECTION_STATES = {
    4096,   // size
    4,      // minLinearBits (LINEAR palette uses minimum 4 bits for block states)
    4,      // maxLinearBits (LINEAR palette uses maximum 4 bits for block states)
    5,      // minBitsForHashmap (5+ uses hashmap)
    15      // globalPaletteBits (direct block state IDs)
};

const ContainerStrategy ContainerStrategy::SECTION_BIOMES = {
    64,     // size (4x4x4)
    1,      // minLinearBits (LINEAR palette uses actual bits for biomes)
    3,      // maxLinearBits (LINEAR palette max 3 bits, then jumps to GLOBAL)
    99,     // minBitsForHashmap (biomes skip HASHMAP, go directly LINEAR->GLOBAL)
    6       // globalPaletteBits (direct biome IDs)
};

int ContainerStrategy::calculateBitsForSerialization(int paletteSize) const {
    if (paletteSize <= 1) return 0;
    
    // 计算需要的最小位数
    int bits = 0;
    int n = paletteSize - 1;
    while (n > 0) {
        bits++;
        n >>= 1;
    }
    
    // 应用策略规则
    // 对于 SECTION_STATES: bits 1-4 → 4, bits 5-8 → hashmap, bits 9+ → 15
    // 对于 SECTION_BIOMES: bits 1-3 → 原值, bits 4+ → 6 (直接 GLOBAL)
    
    if (bits <= maxLinearBits) {
        // LINEAR 调色板，使用 [minLinearBits, maxLinearBits] 范围内的值
        return std::max(minLinearBits, bits);
    } else if (bits < minBitsForHashmap) {
        // 超过 maxLinearBits 但还没到 HASHMAP，直接跳到 GLOBAL
        // 这主要是为了处理 biome (maxLinearBits=3, minBitsForHashmap=99)
        return globalPaletteBits;
    } else if (bits <= 8) {
        // HASHMAP 调色板，使用原始位宽
        return bits;
    } else {
        // 全局调色板
        return globalPaletteBits;
    }
}

PaletteType ContainerStrategy::getPaletteType(int bits) const {
    if (bits == 0) return PaletteType::SINGLE_VALUE;
    if (bits < minBitsForHashmap) return PaletteType::LINEAR;
    if (bits <= 8) return PaletteType::HASHMAP;
    return PaletteType::GLOBAL;
}

// ============================================================================
// ByteBuffer 实现
// ============================================================================

bool ByteBuffer::writeByte(uint8_t value) {
    if (position_ >= capacity_) return false;
    data_[position_++] = value;
    return true;
}

bool ByteBuffer::readByte(uint8_t& value) {
    if (position_ >= capacity_) return false;
    value = data_[position_++];
    return true;
}

bool ByteBuffer::writeShort(int16_t value) {
    if (position_ + 2 > capacity_) return false;
    // Big endian (网络字节序)
    data_[position_++] = static_cast<uint8_t>((value >> 8) & 0xFF);
    data_[position_++] = static_cast<uint8_t>(value & 0xFF);
    return true;
}

bool ByteBuffer::readShort(int16_t& value) {
    if (position_ + 2 > capacity_) return false;
    value = static_cast<int16_t>(
        (static_cast<uint16_t>(data_[position_]) << 8) |
        static_cast<uint16_t>(data_[position_ + 1])
    );
    position_ += 2;
    return true;
}

bool ByteBuffer::writeInt(int32_t value) {
    if (position_ + 4 > capacity_) return false;
    data_[position_++] = static_cast<uint8_t>((value >> 24) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 16) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 8) & 0xFF);
    data_[position_++] = static_cast<uint8_t>(value & 0xFF);
    return true;
}

bool ByteBuffer::readInt(int32_t& value) {
    if (position_ + 4 > capacity_) return false;
    value = (static_cast<int32_t>(data_[position_]) << 24) |
            (static_cast<int32_t>(data_[position_ + 1]) << 16) |
            (static_cast<int32_t>(data_[position_ + 2]) << 8) |
            static_cast<int32_t>(data_[position_ + 3]);
    position_ += 4;
    return true;
}

bool ByteBuffer::writeLong(int64_t value) {
    if (position_ + 8 > capacity_) return false;
    data_[position_++] = static_cast<uint8_t>((value >> 56) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 48) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 40) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 32) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 24) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 16) & 0xFF);
    data_[position_++] = static_cast<uint8_t>((value >> 8) & 0xFF);
    data_[position_++] = static_cast<uint8_t>(value & 0xFF);
    return true;
}

bool ByteBuffer::readLong(int64_t& value) {
    if (position_ + 8 > capacity_) return false;
    value = (static_cast<int64_t>(data_[position_]) << 56) |
            (static_cast<int64_t>(data_[position_ + 1]) << 48) |
            (static_cast<int64_t>(data_[position_ + 2]) << 40) |
            (static_cast<int64_t>(data_[position_ + 3]) << 32) |
            (static_cast<int64_t>(data_[position_ + 4]) << 24) |
            (static_cast<int64_t>(data_[position_ + 5]) << 16) |
            (static_cast<int64_t>(data_[position_ + 6]) << 8) |
            static_cast<int64_t>(data_[position_ + 7]);
    position_ += 8;
    return true;
}

bool ByteBuffer::writeVarInt(int32_t value) {
    int written = VarInt::write(data_ + position_, capacity_ - position_, value);
    if (written < 0) return false;
    position_ += written;
    return true;
}

bool ByteBuffer::readVarInt(int32_t& value) {
    int read = VarInt::read(data_ + position_, capacity_ - position_, value);
    if (read < 0) return false;
    position_ += read;
    return true;
}

bool ByteBuffer::writeLongArray(const int64_t* data, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!writeLong(data[i])) return false;
    }
    return true;
}

bool ByteBuffer::readLongArray(int64_t* data, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (!readLong(data[i])) return false;
    }
    return true;
}

bool ByteBuffer::writeBytes(const uint8_t* data, size_t count) {
    if (position_ + count > capacity_) return false;
    std::memcpy(data_ + position_, data, count);
    position_ += count;
    return true;
}

bool ByteBuffer::readBytes(uint8_t* data, size_t count) {
    if (position_ + count > capacity_) return false;
    std::memcpy(data, data_ + position_, count);
    position_ += count;
    return true;
}

// ============================================================================
// PalettedContainerCodec 实现
// ============================================================================

int PalettedContainerCodec::buildPalette(const int32_t* values, int size,
                                          std::vector<int32_t>& palette,
                                          std::vector<int32_t>& indices) {
    palette.clear();
    indices.resize(size);
    
    std::unordered_map<int32_t, int32_t> valueToIndex;
    
    for (int i = 0; i < size; ++i) {
        int32_t value = values[i];
        auto it = valueToIndex.find(value);
        
        if (it == valueToIndex.end()) {
            int32_t index = static_cast<int32_t>(palette.size());
            palette.push_back(value);
            valueToIndex[value] = index;
            indices[i] = index;
        } else {
            indices[i] = it->second;
        }
    }
    
    return static_cast<int>(palette.size());
}

int PalettedContainerCodec::encode(ByteBuffer& buffer, const int32_t* values,
                                    const ContainerStrategy& strategy) {
    size_t startPos = buffer.getPosition();
    
    // 构建调色板
    std::vector<int32_t> palette;
    std::vector<int32_t> indices;
    int paletteSize = buildPalette(values, strategy.size, palette, indices);
    
    // 计算位宽
    int bits = strategy.calculateBitsForSerialization(paletteSize);
    PaletteType paletteType = strategy.getPaletteType(bits);
    
    // 写入位宽
    if (!buffer.writeByte(static_cast<uint8_t>(bits))) return -1;
    
    // 写入调色板
    if (paletteType == PaletteType::SINGLE_VALUE) {
        // 单值调色板：只写一个 VarInt
        if (!buffer.writeVarInt(palette.empty() ? 0 : palette[0])) return -1;
    } else if (paletteType == PaletteType::LINEAR || paletteType == PaletteType::HASHMAP) {
        // 线性/哈希调色板：写入大小和所有条目
        if (!buffer.writeVarInt(paletteSize)) return -1;
        for (int i = 0; i < paletteSize; ++i) {
            if (!buffer.writeVarInt(palette[i])) return -1;
        }
    }
    // GLOBAL 调色板不写入任何调色板数据
    
    // 写入位存储
    const bool writeLenPrefix = CodecProfile::instance().writeDataArrayLength;
    if (bits == 0) {
        // 单值不需要位存储
        if (writeLenPrefix) {
            if (!buffer.writeVarInt(0)) return -1;
        }
        // 1.21.11+: ZeroBitStorage 不写任何数据
    } else {
        // 创建位存储并填充
        BitStorage storage(bits, strategy.size);
        
        if (paletteType == PaletteType::GLOBAL) {
            // 全局调色板：直接使用原始值
            storage.fill(values);
        } else {
            // 使用调色板索引
            storage.fill(indices.data());
        }
        
        // 写入 long 数组
        if (writeLenPrefix) {
            if (!buffer.writeVarInt(static_cast<int32_t>(storage.getDataSize()))) return -1;
        }
        if (!buffer.writeLongArray(storage.getData(), storage.getDataSize())) return -1;
    }
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int PalettedContainerCodec::decode(ByteBuffer& buffer, int32_t* values,
                                    const ContainerStrategy& strategy) {
    size_t startPos = buffer.getPosition();
    
    // 读取位宽
    uint8_t bits;
    if (!buffer.readByte(bits)) return -1;
    
    // 验证位宽有效性：对于方块应该是 0, 4-15；对于 biome 应该是 0, 1-6
    // 最大允许 15（全局调色板位宽）
    if (bits > 15) {
        return -1;  // 无效位宽
    }
    
    PaletteType paletteType = strategy.getPaletteType(bits);
    std::vector<int32_t> palette;
    
    // 读取调色板
    if (paletteType == PaletteType::SINGLE_VALUE) {
        // 单值调色板
        int32_t value;
        if (!buffer.readVarInt(value)) return -1;
        palette.push_back(value);
    } else if (paletteType == PaletteType::LINEAR || paletteType == PaletteType::HASHMAP) {
        // 线性/哈希调色板
        int32_t paletteSize;
        if (!buffer.readVarInt(paletteSize)) return -1;
        
        // 验证调色板大小合理性
        if (paletteSize < 0 || paletteSize > 4096) {
            return -1;
        }
        
        palette.resize(paletteSize);
        for (int i = 0; i < paletteSize; ++i) {
            if (!buffer.readVarInt(palette[i])) return -1;
        }
    }
    // GLOBAL 调色板不读取调色板数据
    
    // 读取位存储
    const bool readLenPrefix = CodecProfile::instance().writeDataArrayLength;
    if (bits == 0) {
        // 跳过可能的长度前缀
        if (readLenPrefix) {
            int32_t zeroDummy;
            if (!buffer.readVarInt(zeroDummy)) return -1;
        }
        // 单值：填充所有位置
        int32_t value = palette.empty() ? 0 : palette[0];
        for (int i = 0; i < strategy.size; ++i) {
            values[i] = value;
        }
    } else {
        // 验证位宽在 BitStorage 允许的范围内
        if (bits < 1 || bits > 32) {
            return -1;
        }
        
        // 计算预期的数据大小
        int valuesPerLong = 64 / bits;
        size_t expectedDataSize = (strategy.size + valuesPerLong - 1) / valuesPerLong;
        
        int32_t dataSize;
        if (readLenPrefix) {
            if (!buffer.readVarInt(dataSize)) return -1;
            if (dataSize < 0 || static_cast<size_t>(dataSize) != expectedDataSize) {
                return -1;
            }
        } else {
            dataSize = static_cast<int32_t>(expectedDataSize);
        }
        
        // 读取 long 数组
        std::vector<int64_t> data(dataSize);
        if (!buffer.readLongArray(data.data(), dataSize)) return -1;
        
        // 创建位存储并提取
        BitStorage storage(bits, strategy.size, data.data(), dataSize);
        
        if (paletteType == PaletteType::GLOBAL) {
            // 全局调色板：直接提取值
            storage.extract(values);
        } else {
            // 使用调色板转换
            std::vector<int32_t> indices(strategy.size);
            storage.extract(indices.data());
            
            for (int i = 0; i < strategy.size; ++i) {
                int32_t index = indices[i];
                values[i] = (index >= 0 && index < static_cast<int32_t>(palette.size())) 
                          ? palette[index] : 0;
            }
        }
    }
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int PalettedContainerCodec::calculateEncodedSize(const int32_t* values,
                                                  const ContainerStrategy& strategy) {
    // 构建调色板
    std::vector<int32_t> palette;
    std::vector<int32_t> indices;
    int paletteSize = buildPalette(values, strategy.size, palette, indices);
    
    // 计算位宽
    int bits = strategy.calculateBitsForSerialization(paletteSize);
    PaletteType paletteType = strategy.getPaletteType(bits);
    
    int size = 1; // bits 字节
    
    // 调色板大小
    if (paletteType == PaletteType::SINGLE_VALUE) {
        size += VarInt::getByteSize(palette.empty() ? 0 : palette[0]);
    } else if (paletteType == PaletteType::LINEAR || paletteType == PaletteType::HASHMAP) {
        size += VarInt::getByteSize(paletteSize);
        for (int i = 0; i < paletteSize; ++i) {
            size += VarInt::getByteSize(palette[i]);
        }
    }
    
    // 位存储大小
    const bool writeLenPrefix = CodecProfile::instance().writeDataArrayLength;
    if (bits == 0) {
        if (writeLenPrefix) {
            size += VarInt::getByteSize(0);
        }
    } else {
        size_t dataSize = BitStorage::calculateDataSize(bits, strategy.size);
        if (writeLenPrefix) {
            size += VarInt::getByteSize(static_cast<int32_t>(dataSize));
        }
        size += static_cast<int>(dataSize * 8);
    }
    
    return size;
}

} // namespace io
} // namespace crust
