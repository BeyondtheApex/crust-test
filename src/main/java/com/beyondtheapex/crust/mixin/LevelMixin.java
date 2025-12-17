package com.beyondtheapex.crust.mixin;

import net.minecraft.world.level.Level;
import org.spongepowered.asm.mixin.Mixin;

/**
 * LevelMixin - 世界级别拦截
 * 
 * 注意：getBlockState 和 setBlock 的实际数据操作由底层的 
 * LevelChunkSectionMixin 处理。此 Mixin 保留用于：
 * - 世界级别的事件处理
 * - 可能的未来扩展
 * 
 * 设计原则：
 * - C++ 核心是唯一的数据源
 * - 所有数据访问最终都通过 LevelChunkSection 层
 * - 不在此层做数据拦截，避免重复处理
 */
@Mixin(Level.class)
public abstract class LevelMixin {
    // 数据操作已移至 LevelChunkSectionMixin
    // 此类保留用于世界级别的其他拦截需求
}
