#pragma once

#include "io/NetworkPalette.h"
#include <cstdint>
#include <vector>
#include <bitset>

namespace crust {
namespace io {

/**
 * 光照数据网络编解码器
 * 
 * 格式 (与 Minecraft ClientboundLightUpdatePacketData 一致):
 *   - BitSet: skyLightMask (有天空光数据的区段)
 *   - BitSet: blockLightMask (有方块光数据的区段)
 *   - BitSet: emptySkyLightMask (空天空光区段)
 *   - BitSet: emptyBlockLightMask (空方块光区段)
 *   - List<byte[2048]>: skyLightData
 *   - List<byte[2048]>: blockLightData
 * 
 * 每个 Section 的光照数据是 2048 字节:
 *   16x16x16 = 4096 方块，每个方块 4 bits = 2048 bytes
 */
class LightCodec {
public:
    // 每个区段的光照数据大小
    static constexpr int LIGHT_DATA_SIZE = 2048;
    // 4 bits per block
    static constexpr int LIGHT_NIBBLE_BITS = 4;
    
    /**
     * 编码光照更新数据包
     * 
     * @param buffer 输出缓冲区
     * @param sectionCount 区段数量 (通常为 world height / 16 + 2)
     * @param skyLightMask 有天空光数据的区段位掩码
     * @param blockLightMask 有方块光数据的区段位掩码
     * @param emptySkyLightMask 空天空光区段位掩码
     * @param emptyBlockLightMask 空方块光区段位掩码
     * @param skyLightData 天空光数据数组 (每个2048字节)
     * @param skyLightCount skyLightData数组大小
     * @param blockLightData 方块光数据数组 (每个2048字节)
     * @param blockLightCount blockLightData数组大小
     * @return 写入的字节数，失败返回-1
     */
    static int encode(ByteBuffer& buffer,
                      int sectionCount,
                      const uint64_t* skyLightMask, int skyMaskLongCount,
                      const uint64_t* blockLightMask, int blockMaskLongCount,
                      const uint64_t* emptySkyLightMask, int emptySkyMaskLongCount,
                      const uint64_t* emptyBlockLightMask, int emptyBlockMaskLongCount,
                      const uint8_t* const* skyLightData, int skyLightCount,
                      const uint8_t* const* blockLightData, int blockLightCount);
    
    /**
     * 解码光照更新数据包
     * 
     * @param buffer 输入缓冲区
     * @param skyLightMask 输出: 天空光掩码 (调用者分配)
     * @param skyMaskLongCount skyLightMask 的 long 数量
     * @param blockLightMask 输出: 方块光掩码
     * @param blockMaskLongCount blockLightMask 的 long 数量
     * @param emptySkyLightMask 输出: 空天空光掩码
     * @param emptyBlockLightMask 输出: 空方块光掩码
     * @param skyLightData 输出: 天空光数据 (调用者提供指针数组)
     * @param maxSkyLight 最大天空光数组大小
     * @param skyLightCount 输出: 实际天空光数量
     * @param blockLightData 输出: 方块光数据
     * @param maxBlockLight 最大方块光数组大小
     * @param blockLightCount 输出: 实际方块光数量
     * @return 读取的字节数，失败返回-1
     */
    static int decode(ByteBuffer& buffer,
                      uint64_t* skyLightMask, int& skyMaskLongCount,
                      uint64_t* blockLightMask, int& blockMaskLongCount,
                      uint64_t* emptySkyLightMask, int& emptySkyMaskLongCount,
                      uint64_t* emptyBlockLightMask, int& emptyBlockMaskLongCount,
                      uint8_t** skyLightData, int maxSkyLight, int& skyLightCount,
                      uint8_t** blockLightData, int maxBlockLight, int& blockLightCount);
    
    /**
     * 编码单个区段的光照数据 (4096个光照值 -> 2048字节)
     * 
     * @param output 输出缓冲区 (2048字节)
     * @param lightValues 4096个光照值 (0-15)
     */
    static void encodeSectionLight(uint8_t* output, const uint8_t* lightValues);
    
    /**
     * 解码单个区段的光照数据 (2048字节 -> 4096个光照值)
     * 
     * @param lightValues 输出: 4096个光照值 (0-15)
     * @param input 输入缓冲区 (2048字节)
     */
    static void decodeSectionLight(uint8_t* lightValues, const uint8_t* input);
    
    /**
     * 获取指定位置的光照值
     * 
     * @param data 2048字节光照数据
     * @param x 0-15
     * @param y 0-15
     * @param z 0-15
     * @return 光照值 0-15
     */
    static uint8_t getLight(const uint8_t* data, int x, int y, int z);
    
    /**
     * 设置指定位置的光照值
     * 
     * @param data 2048字节光照数据
     * @param x 0-15
     * @param y 0-15
     * @param z 0-15
     * @param value 光照值 0-15
     */
    static void setLight(uint8_t* data, int x, int y, int z, uint8_t value);
    
private:
    /**
     * 写入 BitSet (Minecraft 格式)
     * 格式: VarInt(long数量) + long[]
     */
    static bool writeBitSet(ByteBuffer& buffer, const uint64_t* data, int longCount);
    
    /**
     * 读取 BitSet
     */
    static bool readBitSet(ByteBuffer& buffer, uint64_t* data, int maxLongCount, int& actualLongCount);
    
    /**
     * 写入光照数据列表
     * 格式: VarInt(数量) + [VarInt(2048) + byte[2048]]*
     */
    static bool writeLightList(ByteBuffer& buffer, const uint8_t* const* data, int count);
    
    /**
     * 读取光照数据列表
     */
    static bool readLightList(ByteBuffer& buffer, uint8_t** data, int maxCount, int& actualCount);
};

} // namespace io
} // namespace crust
