package com.beyondtheapex.crust.mc.api;

import net.minecraft.world.level.chunk.ChunkAccess;

import java.lang.foreign.MemorySegment;

/**
 * Crust Heightmap 桥接接口
 *
 * <p>由 HeightmapTransform ASM 注入到 {@code Heightmap} 类上。
 * 提供访问 chunk 引用、native 类型索引和缓存的 native 内存段。</p>
 */
public interface ICrustHeightmap {

    /**
     * 获取此高度图所属的 ChunkAccess
     */
    ChunkAccess ba_crust$getChunk();

    /**
     * 获取 native 高度图类型索引 (0-3)
     * <pre>
     *   0 = WORLD_SURFACE
     *   1 = MOTION_BLOCKING
     *   2 = OCEAN_FLOOR
     *   3 = MOTION_BLOCKING_NO_LEAVES
     * </pre>
     * @return native 类型索引, -1 表示未初始化
     */
    int ba_crust$getNativeType();

    /**
     * 获取缓存的 native 高度图内存段 (2048B, 4种类型×256×int16_t)
     * @return MemorySegment, null 表示尚未缓存
     */
    MemorySegment ba_crust$getHeightmapSegment();

    /**
     * 设置缓存的 native 高度图内存段
     */
    void ba_crust$setHeightmapSegment(MemorySegment segment);
}
