/**
 * NetworkPalette.h - 调色板网络编解码
 * 
 * 与 Minecraft PalettedContainer 网络格式完全兼容
 * 支持四种调色板策略：
 * - SINGLE_VALUE: 0 bits, 只有一种值
 * - LINEAR: 1-4 bits, 线性调色板
 * - HASHMAP: 5-8 bits, 哈希调色板  
 * - GLOBAL: 9-15 bits, 全局调色板（直接使用 registry ID）
 */

#ifndef CRUST_NETWORKPALETTE_H
#define CRUST_NETWORKPALETTE_H

#include "io/VarInt.h"
#include "io/BitStorage.h"
#include <cstdint>
#include <cstddef>
#include <vector>

namespace crust {
namespace io {

/**
 * 编解码配置 (Codec Profile)
 * 
 * 不同 Minecraft 版本的网络格式可能有差异，此结构体存储
 * 启动时从 Java 探测到的编码参数，供编解码器使用。
 * 
 * 设计原则：一次设置，零成本访问。所有字段在启动时写入，
 * 运行时只读 — 无锁、无分支预测惩罚（稳态后）。
 */
struct CodecProfile {
    /**
     * 写入 bit storage 前是否需要 VarInt 长度前缀
     * - true:  1.21.1 格式 (writeVarInt(dataSize) + writeLongArray)
     * - false: 1.21.11+ 格式 (writeFixedSizeLongArray, 无长度前缀)
     */
    bool writeDataArrayLength = true;
    
    // 全局单例，启动时设置
    static CodecProfile& instance();
};

/**
 * 调色板类型
 */
enum class PaletteType {
    SINGLE_VALUE,   // 0 bits - 单值
    LINEAR,         // 1-4 bits - 线性数组
    HASHMAP,        // 5-8 bits - 哈希表（网络格式与LINEAR相同）
    GLOBAL          // 9+ bits - 全局注册表
};

/**
 * 容器策略（决定不同调色板大小使用的位宽）
 * 
 * SECTION_STATES (方块):
 *   - bits 0: SINGLE_VALUE
 *   - bits 1-4: LINEAR (强制使用 4 bits)
 *   - bits 5-8: HASHMAP
 *   - bits 9+: GLOBAL (15 bits)
 * 
 * SECTION_BIOMES (生物群系):
 *   - bits 0: SINGLE_VALUE
 *   - bits 1-3: LINEAR (保持原值)
 *   - bits 4+: GLOBAL (6 bits) - 没有 HASHMAP
 */
struct ContainerStrategy {
    int size;               // 容器大小 (4096 for blocks, 64 for biomes)
    int minLinearBits;      // 线性调色板的最小位宽 (SECTION_STATES: 4, SECTION_BIOMES: 1)
    int maxLinearBits;      // 线性调色板的最大位宽 (SECTION_STATES: 4, SECTION_BIOMES: 3)
    int minBitsForHashmap;  // 切换到 HASHMAP 的最小位宽 (SECTION_STATES: 5, SECTION_BIOMES: 99)
    int globalPaletteBits;  // 全局调色板的位宽
    
    // 方块策略 (4096 values, linear 4 bits, hashmap 5-8 bits, global 15 bits)
    static const ContainerStrategy SECTION_STATES;
    
    // 生物群系策略 (64 values, linear 1-3 bits, global 6 bits, no hashmap)  
    static const ContainerStrategy SECTION_BIOMES;
    
    /**
     * 根据调色板大小计算序列化位宽
     */
    int calculateBitsForSerialization(int paletteSize) const;
    
    /**
     * 根据位宽确定调色板类型
     */
    PaletteType getPaletteType(int bits) const;
};

/**
 * 缓冲区读写器
 * 封装对 byte 数组的读写操作
 */
class ByteBuffer {
public:
    ByteBuffer(uint8_t* data, size_t capacity)
        : data_(data), capacity_(capacity), position_(0) {}
    
    ByteBuffer(const uint8_t* data, size_t size)
        : data_(const_cast<uint8_t*>(data)), capacity_(size), position_(0) {}
    
    // 基本类型读写
    bool writeByte(uint8_t value);
    bool readByte(uint8_t& value);
    
    bool writeShort(int16_t value);
    bool readShort(int16_t& value);
    
    bool writeInt(int32_t value);
    bool readInt(int32_t& value);
    
    bool writeLong(int64_t value);
    bool readLong(int64_t& value);
    
    // VarInt 读写
    bool writeVarInt(int32_t value);
    bool readVarInt(int32_t& value);
    
    // Long 数组读写
    bool writeLongArray(const int64_t* data, size_t count);
    bool readLongArray(int64_t* data, size_t count);
    
    // 字节数组读写
    bool writeBytes(const uint8_t* data, size_t count);
    bool readBytes(uint8_t* data, size_t count);
    
    // 位置管理
    size_t getPosition() const { return position_; }
    size_t getRemaining() const { return capacity_ - position_; }
    void setPosition(size_t pos) { position_ = pos; }
    void reset() { position_ = 0; }
    
    uint8_t* getData() { return data_; }
    const uint8_t* getData() const { return data_; }
    
private:
    uint8_t* data_;
    size_t capacity_;
    size_t position_;
};

/**
 * PalettedContainer 编解码器
 */
class PalettedContainerCodec {
public:
    /**
     * 编码 PalettedContainer 到网络格式
     * 
     * @param buffer 输出缓冲区
     * @param values 值数组 (4096 个方块 ID 或 64 个 biome ID)
     * @param strategy 容器策略
     * @return 写入的字节数，失败返回 -1
     */
    static int encode(ByteBuffer& buffer, const int32_t* values, 
                      const ContainerStrategy& strategy);
    
    /**
     * 解码网络格式到 PalettedContainer
     * 
     * @param buffer 输入缓冲区
     * @param values 输出值数组
     * @param strategy 容器策略
     * @return 读取的字节数，失败返回 -1
     */
    static int decode(ByteBuffer& buffer, int32_t* values,
                      const ContainerStrategy& strategy);
    
    /**
     * 计算编码后的大小（用于预分配）
     */
    static int calculateEncodedSize(const int32_t* values, 
                                    const ContainerStrategy& strategy);
    
private:
    /**
     * 构建调色板
     * @return 调色板大小
     */
    static int buildPalette(const int32_t* values, int size,
                            std::vector<int32_t>& palette,
                            std::vector<int32_t>& indices);
};

} // namespace io
} // namespace crust

#endif // CRUST_NETWORKPALETTE_H
