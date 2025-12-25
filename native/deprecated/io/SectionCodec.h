#pragma once

#include "io/NetworkPalette.h"
#include <cstdint>

namespace crust {
namespace io {

/**
 * LevelChunkSection 网络编解码器
 * 
 * 格式 (与 Minecraft LevelChunkSection.write 一致):
 *   - short: nonEmptyBlockCount (非空方块数量)
 *   - PalettedContainer: states (方块状态)
 *   - PalettedContainer: biomes (生物群系)
 */
class SectionCodec {
public:
    // 16x16x16 = 4096 方块
    static constexpr int BLOCKS_PER_SECTION = 4096;
    // 4x4x4 = 64 生物群系
    static constexpr int BIOMES_PER_SECTION = 64;
    
    /**
     * 编码区段数据到字节缓冲区
     * 
     * @param buffer 输出缓冲区
     * @param nonEmptyBlockCount 非空方块数量
     * @param blockStates 4096个方块状态ID
     * @param biomes 64个生物群系ID
     * @return 写入的字节数，失败返回-1
     */
    static int encode(ByteBuffer& buffer,
                      int16_t nonEmptyBlockCount,
                      const int32_t* blockStates,
                      const int32_t* biomes);
    
    /**
     * 从字节缓冲区解码区段数据
     * 
     * @param buffer 输入缓冲区
     * @param nonEmptyBlockCount 输出: 非空方块数量
     * @param blockStates 输出: 4096个方块状态ID
     * @param biomes 输出: 64个生物群系ID
     * @return 读取的字节数，失败返回-1
     */
    static int decode(ByteBuffer& buffer,
                      int16_t& nonEmptyBlockCount,
                      int32_t* blockStates,
                      int32_t* biomes);
    
    /**
     * 计算编码后的大小（用于预分配缓冲区）
     * 
     * @param blockStates 4096个方块状态ID
     * @param biomes 64个生物群系ID
     * @return 编码后的字节数
     */
    static int calculateEncodedSize(const int32_t* blockStates,
                                    const int32_t* biomes);
    
    /**
     * 计算非空方块数量
     * 
     * @param blockStates 4096个方块状态ID
     * @param airStateId 空气的状态ID (通常为0)
     * @return 非空方块数量
     */
    static int16_t countNonEmptyBlocks(const int32_t* blockStates, int32_t airStateId = 0);
};

} // namespace io
} // namespace crust
