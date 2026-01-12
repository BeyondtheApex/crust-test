/**
 * VarInt.h - Minecraft 变长整数编解码
 * 
 * 与 Java 的 VarInt/VarLong 格式完全兼容
 * 使用 7-bit 编码，每字节最高位为续传标志
 */

#ifndef CRUST_VARINT_H
#define CRUST_VARINT_H

#include <cstdint>
#include <cstddef>

namespace crust {
namespace io {

/**
 * Minecraft VarInt/VarLong 编解码器
 * 
 * VarInt: 1-5 字节，编码 32 位有符号整数
 * VarLong: 1-10 字节，编码 64 位有符号整数
 */
class VarInt {
public:
    // ========================================================================
    // VarInt (32-bit)
    // ========================================================================
    
    /**
     * 读取 VarInt
     * @param data 输入缓冲区
     * @param size 缓冲区大小
     * @param outValue 输出值
     * @return 读取的字节数，失败返回 -1
     */
    static int read(const uint8_t* data, size_t size, int32_t& outValue);
    
    /**
     * 写入 VarInt
     * @param data 输出缓冲区
     * @param size 缓冲区大小
     * @param value 要写入的值
     * @return 写入的字节数，失败返回 -1
     */
    static int write(uint8_t* data, size_t size, int32_t value);
    
    /**
     * 计算 VarInt 编码后的字节数
     */
    static int getByteSize(int32_t value);
    
    // ========================================================================
    // VarLong (64-bit)
    // ========================================================================
    
    /**
     * 读取 VarLong
     * @param data 输入缓冲区
     * @param size 缓冲区大小
     * @param outValue 输出值
     * @return 读取的字节数，失败返回 -1
     */
    static int readLong(const uint8_t* data, size_t size, int64_t& outValue);
    
    /**
     * 写入 VarLong
     * @param data 输出缓冲区
     * @param size 缓冲区大小
     * @param value 要写入的值
     * @return 写入的字节数，失败返回 -1
     */
    static int writeLong(uint8_t* data, size_t size, int64_t value);
    
    /**
     * 计算 VarLong 编码后的字节数
     */
    static int getByteSizeLong(int64_t value);
    
    // ========================================================================
    // 常量
    // ========================================================================
    
    static constexpr int MAX_VARINT_SIZE = 5;
    static constexpr int MAX_VARLONG_SIZE = 10;
    static constexpr uint8_t SEGMENT_BITS = 0x7F;
    static constexpr uint8_t CONTINUE_BIT = 0x80;
};

} // namespace io
} // namespace crust

#endif // CRUST_VARINT_H
