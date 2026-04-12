/**
 * DataMatrixDebugLayer.h - 在导出文件中生成 Data Matrix 调试层
 *
 * 在 Y=-66 处为每个区块生成一层 16×16 的调试层:
 *   - 白色 16×16 背景 (相邻区块之间自动形成 1px 白色分隔)
 *   - 居中放置 14×14 Data Matrix，编码 chunkX + chunkZ (6 bytes packed)
 *   - 黑色模块 = blockId 1 (stone), 白色模块 = blockId 0 (air 或 white)
 *
 * 依赖: libdmtx
 */

#ifndef CRUST_GUI_DATA_MATRIX_DEBUG_LAYER_H
#define CRUST_GUI_DATA_MATRIX_DEBUG_LAYER_H

#include <cstdint>
#include <cstring>
#include <dmtx.h>

namespace crust {
namespace gui {

/**
 * 生成单个区块的 16×16 Data Matrix 调试图案
 *
 * @param cx      区块 X 坐标
 * @param cz      区块 Z 坐标
 * @param out16x16 输出 16×16 bool 数组 (row-major, [z][x])
 *                 true = 黑色模块 (实心方块), false = 白色/空
 * @return true 如果编码成功
 */
inline bool generateChunkDataMatrix(int32_t cx, int32_t cz, bool out16x16[16][16]) {
    // 初始化为全 false (白色背景)
    std::memset(out16x16, 0, sizeof(bool) * 16 * 16);

    // 打包 chunkX + chunkZ 为 6 bytes:
    // 每个坐标取 22-bit 二补码 (覆盖 MC chunk 坐标范围)，共 44 bits
    uint64_t packed = ((static_cast<uint64_t>(static_cast<uint32_t>(cx) & 0x3FFFFFu) << 22) |
                       (static_cast<uint64_t>(static_cast<uint32_t>(cz) & 0x3FFFFFu)));
    uint8_t payload[6];
    payload[0] = static_cast<uint8_t>((packed >> 0) & 0xFFu);
    payload[1] = static_cast<uint8_t>((packed >> 8) & 0xFFu);
    payload[2] = static_cast<uint8_t>((packed >> 16) & 0xFFu);
    payload[3] = static_cast<uint8_t>((packed >> 24) & 0xFFu);
    payload[4] = static_cast<uint8_t>((packed >> 32) & 0xFFu);
    payload[5] = static_cast<uint8_t>((packed >> 40) & 0xFFu);

    // 创建 Data Matrix 编码
    DmtxEncode* enc = dmtxEncodeCreate();
    if (!enc) return false;

    // 设置为 14×14 符号 (DmtxSymbol14x14)
    dmtxEncodeSetProp(enc, DmtxPropSizeRequest, DmtxSymbol14x14);
    dmtxEncodeSetProp(enc, DmtxPropModuleSize, 1);
    dmtxEncodeSetProp(enc, DmtxPropMarginSize, 0);
    dmtxEncodeSetProp(enc, DmtxPropScheme, DmtxSchemeBase256);

    // 编码数据
    int status = dmtxEncodeDataMatrix(enc, static_cast<int>(sizeof(payload)), payload);
    if (status == DmtxFail) {
        dmtxEncodeDestroy(&enc);
        return false;
    }

    // 从编码结果中提取模块矩阵（直接读模块状态，避免像素采样误差）
    int sizeIdx = enc->region.sizeIdx;
    if (sizeIdx < 0 || enc->message == nullptr) {
        dmtxEncodeDestroy(&enc);
        return false;
    }

    int symbolCols = dmtxGetSymbolAttribute(DmtxSymAttribSymbolCols, sizeIdx);
    int symbolRows = dmtxGetSymbolAttribute(DmtxSymAttribSymbolRows, sizeIdx);
    if (symbolCols <= 0 || symbolRows <= 0) {
        dmtxEncodeDestroy(&enc);
        return false;
    }

    // 将模块映射到 16×16 网格中 (居中放置 14×14)
    // 偏移: (16-14)/2 = 1 像素边距
    int offsetX = (16 - symbolCols) / 2;
    int offsetZ = (16 - symbolRows) / 2;

    for (int row = 0; row < symbolRows && row < 16; ++row) {
        for (int col = 0; col < symbolCols && col < 16; ++col) {
            int mod = dmtxSymbolModuleStatus(enc->message, sizeIdx, row, col);
            bool isDark = (mod & DmtxModuleOnRGB) != 0;

            int outX = offsetX + col;
            int outZ = offsetZ + row;
            if (outX >= 0 && outX < 16 && outZ >= 0 && outZ < 16) {
                out16x16[outZ][outX] = isDark;
            }
        }
    }

    dmtxEncodeDestroy(&enc);
    return true;
}

/** Data Matrix 调试层的 Y 坐标 (MC 世界坐标) */
static constexpr int DM_DEBUG_LAYER_Y = -66;

} // namespace gui
} // namespace crust

#endif // CRUST_GUI_DATA_MATRIX_DEBUG_LAYER_H
