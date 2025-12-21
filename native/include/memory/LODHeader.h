/**
 * LODHeader - Section LOD 摘要数据结构
 * 
 * 这是 LOD 系统的核心。每个 Section 无论处于何种状态,
 * 都必须有一个 LODHeader (仅 12 字节)。
 * 
 * 设计目标:
 * 1. 极小内存占用 - 2048 Section/列 × 12B = 24KB
 * 2. 快速计数器访问 - Java 层无需加载完整数据
 * 3. 支持远距离渲染 - dominant_block + light 足够生成低精度网格
 * 4. 物理系统判断 - physics_mask 决定是否需要碰撞检测
 */

#ifndef CRUST_LOD_HEADER_H
#define CRUST_LOD_HEADER_H

#include <cstdint>

namespace crust {

/**
 * LOD Header 结构 (12 字节,紧凑对齐)
 * 
 * 内存布局 (为 FFM 访问优化):
 * Offset 0:  dominant_block_id (2 bytes)
 * Offset 2:  nonEmptyCount     (2 bytes)
 * Offset 4:  tickingCount      (2 bytes)
 * Offset 6:  fluidCount        (2 bytes)
 * Offset 8:  average_light     (1 byte)
 * Offset 9:  physics_mask      (1 byte)
 * Offset 10: roughness         (1 byte)
 * Offset 11: uniform_light     (1 byte)
 */
struct LODHeader {
    // ========================================================================
    // 方块数据摘要
    // ========================================================================
    
    /** 主导方块 ID (出现最多的方块,用于远距离渲染) */
    uint16_t dominant_block_id;
    
    /** 非空方块计数 [0-4096] (Java 用于判断是否需要渲染) */
    uint16_t nonEmptyCount;
    
    /** 需要 tick 的方块计数 (Java 用于游戏逻辑更新) */
    uint16_t tickingCount;
    
    /** 流体方块计数 (用于流体模拟) */
    uint16_t fluidCount;
    
    // ========================================================================
    // 渲染与物理摘要
    // ========================================================================
    
    /** 平均光照 [0-15] (用于远距离光照估算) */
    uint8_t average_light;
    
    /** 物理掩码 (位标志)
     * Bit 0: 是否包含固体方块
     * Bit 1: 是否包含流体
     * Bit 2: 是否包含透明方块
     * Bit 3-7: 保留
     */
    uint8_t physics_mask;
    
    /** 地形粗糙度 [0-255] (用于光照散射和 LOD 渲染质量判断) */
    uint8_t roughness;
    
    /** 统一光照 (用于 Uniform Section)
     * High 4 bits: Sky Light
     * Low 4 bits: Block Light
     */
    uint8_t uniform_light;
    
    // ========================================================================
    // 物理掩码常量
    // ========================================================================
    
    static constexpr uint8_t PHYSICS_SOLID       = 0x01;
    static constexpr uint8_t PHYSICS_FLUID       = 0x02;
    static constexpr uint8_t PHYSICS_TRANSPARENT = 0x04;
    
    // ========================================================================
    // 构造函数
    // ========================================================================
    
    /**
     * 默认构造 - 空气 Section
     */
    LODHeader() 
        : dominant_block_id(0)
        , nonEmptyCount(0)
        , tickingCount(0)
        , fluidCount(0)
        , average_light(15)
        , physics_mask(0)
        , roughness(0)
        , uniform_light(0)
    {}
    
    /**
     * 从单一方块创建 (用于 UNIFORM 状态)
     */
    static LODHeader createUniform(uint16_t blockId, bool isSolid, bool isTicking, bool isFluid) {
        LODHeader header;
        header.dominant_block_id = blockId;
        header.nonEmptyCount = (blockId == 0) ? 0 : 4096;
        header.tickingCount = isTicking ? 4096 : 0;
        header.fluidCount = isFluid ? 4096 : 0;
        header.average_light = (blockId == 0) ? 15 : 0;
        header.physics_mask = 0;
        if (isSolid) header.physics_mask |= PHYSICS_SOLID;
        if (isFluid) header.physics_mask |= PHYSICS_FLUID;
        header.roughness = (blockId == 0) ? 0 : 255;
        return header;
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /** 是否为空 Section (全空气) */
    bool isEmpty() const { return nonEmptyCount == 0; }
    
    /** 是否为满 Section (无空气) */
    bool isFull() const { return nonEmptyCount == 4096; }
    
    /** 是否包含固体方块 */
    bool hasSolid() const { return physics_mask & PHYSICS_SOLID; }
    
    /** 是否包含流体 */
    bool hasFluid() const { return physics_mask & PHYSICS_FLUID; }
    
    /** 是否需要游戏逻辑更新 */
    bool needsTick() const { return tickingCount > 0; }
    
    // ========================================================================
    // 统一光照访问
    // ========================================================================
    
    uint8_t getUniformSkyLight() const { return (uniform_light >> 4) & 0xF; }
    uint8_t getUniformBlockLight() const { return uniform_light & 0xF; }
    void setUniformSkyLight(uint8_t level) { uniform_light = (uniform_light & 0x0F) | ((level & 0xF) << 4); }
    void setUniformBlockLight(uint8_t level) { uniform_light = (uniform_light & 0xF0) | (level & 0xF); }
};

// 编译时检查大小
static_assert(sizeof(LODHeader) == 12, "LODHeader must be exactly 12 bytes");

// FFM 偏移量常量 (供 Java 使用)
namespace LODOffsets {
    constexpr size_t DOMINANT_BLOCK_ID = 0;
    constexpr size_t NON_EMPTY_COUNT   = 2;
    constexpr size_t TICKING_COUNT     = 4;
    constexpr size_t FLUID_COUNT       = 6;
    constexpr size_t AVERAGE_LIGHT     = 8;
    constexpr size_t PHYSICS_MASK      = 9;
    constexpr size_t ROUGHNESS         = 10;
    constexpr size_t UNIFORM_LIGHT     = 11;
}

} // namespace crust

#endif // CRUST_LOD_HEADER_H
