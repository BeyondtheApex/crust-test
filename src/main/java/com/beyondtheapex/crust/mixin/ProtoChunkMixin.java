package com.beyondtheapex.crust.mixin;

import net.minecraft.world.level.chunk.ProtoChunk;
import org.spongepowered.asm.mixin.Mixin;

/**
 * ProtoChunkMixin - 原型区块拦截
 * 
 * ProtoChunk 是世界生成阶段使用的区块类型。
 * 
 * 注意：getBlockState 和 setBlockState 的实际数据操作由底层的 
 * LevelChunkSectionMixin 处理。此 Mixin 保留用于：
 * - 生成阶段特有的逻辑
 * - 可能的未来扩展
 * 
 * 设计原则：
 * - C++ 核心是唯一的数据源
 * - 所有数据访问最终都通过 LevelChunkSection 层
 * - ProtoChunk 内部的 Section 也会通过 ChunkAccessMixin 绑定到 C++ 核心
 */
@Mixin(ProtoChunk.class)
public abstract class ProtoChunkMixin {
    // 数据操作已移至 LevelChunkSectionMixin
    // 此类保留用于生成阶段的其他拦截需求
}
