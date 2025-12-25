/**
 * VarInt.cpp - Minecraft 变长整数编解码实现
 */

#include "io/VarInt.h"

namespace crust {
namespace io {

// ============================================================================
// VarInt (32-bit)
// ============================================================================

int VarInt::read(const uint8_t* data, size_t size, int32_t& outValue) {
    int32_t value = 0;
    int position = 0;
    size_t bytesRead = 0;
    
    while (bytesRead < size) {
        uint8_t currentByte = data[bytesRead++];
        value |= static_cast<int32_t>(currentByte & SEGMENT_BITS) << position;
        
        if ((currentByte & CONTINUE_BIT) == 0) {
            outValue = value;
            return static_cast<int>(bytesRead);
        }
        
        position += 7;
        if (position >= 32) {
            // VarInt 太长
            return -1;
        }
    }
    
    // 数据不足
    return -1;
}

int VarInt::write(uint8_t* data, size_t size, int32_t value) {
    uint32_t uvalue = static_cast<uint32_t>(value);
    size_t bytesWritten = 0;
    
    while (true) {
        if (bytesWritten >= size) {
            return -1; // 缓冲区不足
        }
        
        if ((uvalue & ~static_cast<uint32_t>(SEGMENT_BITS)) == 0) {
            data[bytesWritten++] = static_cast<uint8_t>(uvalue);
            return static_cast<int>(bytesWritten);
        }
        
        data[bytesWritten++] = static_cast<uint8_t>((uvalue & SEGMENT_BITS) | CONTINUE_BIT);
        uvalue >>= 7;
    }
}

int VarInt::getByteSize(int32_t value) {
    uint32_t uvalue = static_cast<uint32_t>(value);
    int size = 0;
    do {
        size++;
        uvalue >>= 7;
    } while (uvalue != 0);
    return size;
}

// ============================================================================
// VarLong (64-bit)
// ============================================================================

int VarInt::readLong(const uint8_t* data, size_t size, int64_t& outValue) {
    int64_t value = 0;
    int position = 0;
    size_t bytesRead = 0;
    
    while (bytesRead < size) {
        uint8_t currentByte = data[bytesRead++];
        value |= static_cast<int64_t>(currentByte & SEGMENT_BITS) << position;
        
        if ((currentByte & CONTINUE_BIT) == 0) {
            outValue = value;
            return static_cast<int>(bytesRead);
        }
        
        position += 7;
        if (position >= 64) {
            // VarLong 太长
            return -1;
        }
    }
    
    // 数据不足
    return -1;
}

int VarInt::writeLong(uint8_t* data, size_t size, int64_t value) {
    uint64_t uvalue = static_cast<uint64_t>(value);
    size_t bytesWritten = 0;
    
    while (true) {
        if (bytesWritten >= size) {
            return -1; // 缓冲区不足
        }
        
        if ((uvalue & ~static_cast<uint64_t>(SEGMENT_BITS)) == 0) {
            data[bytesWritten++] = static_cast<uint8_t>(uvalue);
            return static_cast<int>(bytesWritten);
        }
        
        data[bytesWritten++] = static_cast<uint8_t>((uvalue & SEGMENT_BITS) | CONTINUE_BIT);
        uvalue >>= 7;
    }
}

int VarInt::getByteSizeLong(int64_t value) {
    uint64_t uvalue = static_cast<uint64_t>(value);
    int size = 0;
    do {
        size++;
        uvalue >>= 7;
    } while (uvalue != 0);
    return size;
}

} // namespace io
} // namespace crust
