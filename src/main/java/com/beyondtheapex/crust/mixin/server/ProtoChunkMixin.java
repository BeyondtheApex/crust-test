package com.beyondtheapex.crust.mixin.server;

import net.minecraft.world.level.chunk.ProtoChunk;
import org.spongepowered.asm.mixin.Mixin;

/**
 * ProtoChunkMixin - 原型区块拦截（占位）
 * 
 * 数据操作由 LevelChunkSectionMixin 处理，此 Mixin 保留用于未来扩展。
 */
@Mixin(ProtoChunk.class)
public abstract class ProtoChunkMixin {
    // 保留用于生成阶段的其他拦截需求
}
