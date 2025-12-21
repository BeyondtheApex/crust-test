/**
 * Crust Native Core - 主头文件
 * 
 * 定义核心类型、常量和导出宏
 */

#ifndef CRUST_CORE_H
#define CRUST_CORE_H

#include <cstdint>
#include <cstddef>

// ============================================================================
// 平台导出宏
// ============================================================================

#ifdef _WIN32
    #ifdef CRUST_EXPORTS
        #define CRUST_API __declspec(dllexport)
    #else
        #define CRUST_API __declspec(dllimport)
    #endif
#else
    #define CRUST_API __attribute__((visibility("default")))
#endif

// C 接口导出宏（用于 FFM 调用）
#ifdef __cplusplus
    #define CRUST_EXTERN extern "C" CRUST_API
#else
    #define CRUST_EXTERN CRUST_API
#endif

// ============================================================================
// 性能优化宏
// ============================================================================

// 强制内联（用于热路径关键函数）
#if defined(_MSC_VER)
    #define FORCE_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
    #define FORCE_INLINE __attribute__((always_inline)) inline
#else
    #define FORCE_INLINE inline
#endif

// ============================================================================
// 核心常量
// ============================================================================

namespace crust {

// Section 尺寸
constexpr int SECTION_SIZE = 16;
constexpr int SECTION_VOLUME = SECTION_SIZE * SECTION_SIZE * SECTION_SIZE; // 4096

// 生物群系分辨率 (4x4x4 每个 Section)
constexpr int BIOME_SIZE = 4;
constexpr int BIOME_VOLUME = BIOME_SIZE * BIOME_SIZE * BIOME_SIZE; // 64

// 坐标打包位数 (支持无限高度)
// X: 21位 (-1048576 ~ 1048575 Section = -16M ~ 16M blocks)
// Y: 22位 (-2097152 ~ 2097151 Section = -33M ~ 33M blocks)  
// Z: 21位 (-1048576 ~ 1048575 Section = -16M ~ 16M blocks)
constexpr int COORD_BITS_X = 21;
constexpr int COORD_BITS_Y = 22;
constexpr int COORD_BITS_Z = 21;

// 空气方块 ID
constexpr uint16_t AIR_BLOCK_ID = 0;

// 最大调色板大小 (超过此值使用全局 ID)
constexpr int MAX_PALETTE_SIZE = 256;

// ============================================================================
// 透明度状态
// ============================================================================

enum class Transparency : uint8_t {
    FULL_AIR = 0,      // 全是空气（完全透明）
    PARTIAL = 1,       // 部分透明
    FULL_SOLID = 2     // 完全不透明
};

// ============================================================================
// 坐标打包/解包工具
// ============================================================================

/**
 * 将 Section 坐标打包为 64 位整数
 * @param sx Section X 坐标
 * @param sy Section Y 坐标
 * @param sz Section Z 坐标
 * @return 打包后的 64 位位置键
 */
FORCE_INLINE int64_t packSectionPos(int sx, int sy, int sz) {
    // 将坐标转换为无符号偏移
    uint64_t ux = static_cast<uint64_t>(sx + (1 << (COORD_BITS_X - 1)));
    uint64_t uy = static_cast<uint64_t>(sy + (1 << (COORD_BITS_Y - 1)));
    uint64_t uz = static_cast<uint64_t>(sz + (1 << (COORD_BITS_Z - 1)));
    
    // 打包: X(21) | Y(22) | Z(21)
    return static_cast<int64_t>((ux << (COORD_BITS_Y + COORD_BITS_Z)) | 
                                 (uy << COORD_BITS_Z) | 
                                 uz);
}

/**
 * 从 64 位整数解包 Section 坐标
 */
FORCE_INLINE void unpackSectionPos(int64_t packed, int& sx, int& sy, int& sz) {
    uint64_t u = static_cast<uint64_t>(packed);
    
    sz = static_cast<int>((u & ((1ULL << COORD_BITS_Z) - 1)) - (1 << (COORD_BITS_Z - 1)));
    u >>= COORD_BITS_Z;
    
    sy = static_cast<int>((u & ((1ULL << COORD_BITS_Y) - 1)) - (1 << (COORD_BITS_Y - 1)));
    u >>= COORD_BITS_Y;
    
    sx = static_cast<int>((u & ((1ULL << COORD_BITS_X) - 1)) - (1 << (COORD_BITS_X - 1)));
}

/**
 * 将 Section 坐标打包为 Minecraft/Java 格式的 64 位整数
 * 格式: X(22 bits) << 42 | Z(22 bits) << 20 | Y(20 bits) << 0
 * 与 net.minecraft.core.SectionPos.asLong() 兼容
 */
inline int64_t packSectionPosMinecraft(int sx, int sy, int sz) {
    int64_t result = 0;
    result |= (static_cast<int64_t>(sx) & 0x3FFFFFL) << 42;  // X: 22 bits at position 42
    result |= (static_cast<int64_t>(sy) & 0xFFFFFL) << 0;    // Y: 20 bits at position 0
    result |= (static_cast<int64_t>(sz) & 0x3FFFFFL) << 20;  // Z: 22 bits at position 20
    return result;
}

/**
 * 将内部打包格式转换为 Minecraft 格式
 */
inline int64_t convertToMinecraftFormat(int64_t internalPacked) {
    int sx, sy, sz;
    unpackSectionPos(internalPacked, sx, sy, sz);
    return packSectionPosMinecraft(sx, sy, sz);
}

/**
 * 计算 Section 内局部坐标的索引
 * @param x 局部 X (0-15)
 * @param y 局部 Y (0-15)
 * @param z 局部 Z (0-15)
 * @return 索引 (0-4095)
 */
inline int blockIndex(int x, int y, int z) {
    return (y << 8) | (z << 4) | x;
}

/**
 * 从索引解包局部坐标
 */
inline void indexToCoords(int index, int& x, int& y, int& z) {
    x = index & 0xF;
    z = (index >> 4) & 0xF;
    y = (index >> 8) & 0xF;
}

} // namespace crust

#endif // CRUST_CORE_H
