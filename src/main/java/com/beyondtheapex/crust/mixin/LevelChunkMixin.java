package com.beyondtheapex.crust.mixin;

import net.minecraft.world.level.Level;
import net.minecraft.world.level.chunk.LevelChunk;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;

/**
 * LevelChunkMixin - 区块级别拦截
 * 
 * 注意：getBlockState 和 setBlockState 的实际数据操作由底层的 
 * LevelChunkSectionMixin 处理。此 Mixin 保留用于：
 * - 区块级别的事件处理
 * - 可能的未来扩展（如区块加载/卸载）
 * 
 * 设计原则：
 * - C++ 核心是唯一的数据源
 * - 所有数据访问最终都通过 LevelChunkSection 层
 * - 不在此层做数据拦截，避免重复处理
 */
@Mixin(LevelChunk.class)
public abstract class LevelChunkMixin {
    
    @Shadow @Final Level level;
    
    // 数据操作已移至 LevelChunkSectionMixin
    // 此类保留用于区块级别的其他拦截需求
}
