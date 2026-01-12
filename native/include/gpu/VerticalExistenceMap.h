/**
 * @file VerticalExistenceMap.h
 * @brief 垂直存在性位图数据结构定义
 * 
 * 用于 GPU 预计算地形存在性信息，支持：
 * 1. 粗粒度存在性扫描 (每 16 方块采样)
 * 2. 精细表面采样 (表面带内每 4 方块采样)
 * 
 * 这些信息用于：
 * - Aquifer 系统确定地下水位
 * - 天空光系统判断上方遮挡
 * - Section 生成调度优化
 */

#ifndef CRUST_VERTICAL_EXISTENCE_MAP_H
#define CRUST_VERTICAL_EXISTENCE_MAP_H

#include "gpu/vertical_existence_config.h"
#include <cstdint>
#include <cstring>

namespace crust {
namespace gpu {

// ============================================================================
// 粗粒度存在性位图 (每 Chunk)
// ============================================================================

/**
 * @struct CoarseExistenceBitmap
 * @brief 粗粒度垂直存在性位图
 * 
 * 每个 XZ 列有 256 位 (4 个 uint64_t)，对应 256 个 Section。
 * 位 = 1 表示该 Section 高度有固体方块。
 * 
 * 内存布局:
 *   bitmap[localZ * 16 + localX][wordIndex]
 *   - localX, localZ: 0-15
 *   - wordIndex: 0-3 (每个 word 覆盖 64 个 Section)
 */
struct alignas(64) CoarseExistenceBitmap {
    /// 位图数据: 256 列 × 4 words = 8KB
    uint64_t data[256][COARSE_BITMAP_WORDS];
    
    /// 清空位图
    void clear() {
        std::memset(data, 0, sizeof(data));
    }
    
    /// 获取列索引
    static inline int columnIndex(int localX, int localZ) {
        return localZ * 16 + localX;
    }
    
    /// 设置位
    void setBit(int localX, int localZ, int sectionY) {
        int col = columnIndex(localX, localZ);
        int idx = sectionY + 128;  // 映射到 [0, 255]
        int word = idx / 64;
        int bit = idx % 64;
        data[col][word] |= (1ULL << bit);
    }
    
    /// 检查位
    bool getBit(int localX, int localZ, int sectionY) const {
        int col = columnIndex(localX, localZ);
        int idx = sectionY + 128;
        int word = idx / 64;
        int bit = idx % 64;
        return (data[col][word] >> bit) & 1;
    }
    
    /// 找最高存在 Section Y (使用 BSR 指令)
    int findHighestSection(int localX, int localZ) const {
        int col = columnIndex(localX, localZ);
        // 从高到低扫描
        for (int w = COARSE_BITMAP_WORDS - 1; w >= 0; w--) {
            uint64_t word = data[col][w];
            if (word != 0) {
#ifdef _MSC_VER
                unsigned long bitIdx;
                _BitScanReverse64(&bitIdx, word);
                return (w * 64 + bitIdx) - 128;
#else
                int bitIdx = 63 - __builtin_clzll(word);
                return (w * 64 + bitIdx) - 128;
#endif
            }
        }
        return WORLD_MIN_Y / SECTION_SIZE - 1;  // 无固体
    }
    
    /// 找最低存在 Section Y (使用 BSF 指令)
    int findLowestSection(int localX, int localZ) const {
        int col = columnIndex(localX, localZ);
        for (int w = 0; w < COARSE_BITMAP_WORDS; w++) {
            uint64_t word = data[col][w];
            if (word != 0) {
#ifdef _MSC_VER
                unsigned long bitIdx;
                _BitScanForward64(&bitIdx, word);
                return (w * 64 + bitIdx) - 128;
#else
                int bitIdx = __builtin_ctzll(word);
                return (w * 64 + bitIdx) - 128;
#endif
            }
        }
        return WORLD_MAX_Y / SECTION_SIZE + 1;  // 无固体
    }
};

// ============================================================================
// 精细表面数据 (每 Chunk)
// ============================================================================

/**
 * @struct FineSurfaceData
 * @brief 精细表面 Y 坐标数据
 * 
 * 在粗粒度表面附近进行精细采样后的结果。
 * 每个 XZ 列存储一个精确的表面 Y 坐标。
 */
struct alignas(64) FineSurfaceData {
    /// 精细表面 Y 坐标 (方块坐标)
    /// surfaceY[localZ * 16 + localX]
    int16_t surfaceY[256];
    
    /// 表面下方是否有流体 (用于 Aquifer)
    uint8_t hasFluidBelow[256];
    
    /// 清空数据
    void clear() {
        std::memset(surfaceY, 0, sizeof(surfaceY));
        std::memset(hasFluidBelow, 0, sizeof(hasFluidBelow));
    }
    
    /// 获取表面 Y
    int16_t getSurfaceY(int localX, int localZ) const {
        return surfaceY[localZ * 16 + localX];
    }
    
    /// 设置表面 Y
    void setSurfaceY(int localX, int localZ, int16_t y) {
        surfaceY[localZ * 16 + localX] = y;
    }
};

// ============================================================================
// 完整的垂直存在性数据 (每 Chunk)
// ============================================================================

/**
 * @struct VerticalExistenceData
 * @brief 完整的垂直存在性数据结构
 * 
 * 包含粗粒度位图和精细表面数据。
 * 总大小约 8.5KB per Chunk。
 */
struct alignas(64) VerticalExistenceData {
    /// 粗粒度存在性位图 (8KB)
    CoarseExistenceBitmap coarseBitmap;
    
    /// 精细表面数据 (~512 bytes)
    FineSurfaceData fineSurface;
    
    /// 是否已计算
    bool computed = false;
    
    /// 清空所有数据
    void clear() {
        coarseBitmap.clear();
        fineSurface.clear();
        computed = false;
    }
};

} // namespace gpu
} // namespace crust

#endif // CRUST_VERTICAL_EXISTENCE_MAP_H
