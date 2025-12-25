package com.beyondtheapex.crust.mixin.server;

import net.minecraft.world.level.Level;
import org.spongepowered.asm.mixin.Mixin;

/**
 * LevelMixin - 世界级别拦截（占位）
 * 
 * 数据操作由 LevelChunkSectionMixin 处理，此 Mixin 保留用于未来扩展。
 */
@Mixin(Level.class)
public abstract class LevelMixin {
    // 保留用于世界级别的其他拦截需求
}
