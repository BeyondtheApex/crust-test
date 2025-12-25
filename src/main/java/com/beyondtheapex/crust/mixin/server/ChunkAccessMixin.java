package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.core.ChunkAccessCore;
import net.minecraft.core.Registry;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.UpgradeData;
import net.minecraft.world.level.levelgen.blending.BlendingData;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * ChunkAccess Mixin - 服务端 Section 绑定
 * 
 * 在 Section 数组创建时，为每个 Section 绑定 C++ 核心。
 * 业务逻辑委托给 ChunkAccessCore。
 */
@Mixin(ChunkAccess.class)
public abstract class ChunkAccessMixin {
    
    @Shadow @Final protected ChunkPos chunkPos;
    @Shadow @Final protected LevelChunkSection[] sections;
    @Shadow @Final protected LevelHeightAccessor levelHeightAccessor;
    
    /**
     * 在构造函数末尾绑定所有 Section
     */
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(ChunkPos chunkPos, UpgradeData upgradeData, 
                       LevelHeightAccessor levelHeightAccessor, 
                       Registry<Biome> biomeRegistry, long inhabitedTime, 
                       LevelChunkSection[] sections, BlendingData blendingData,
                       CallbackInfo ci) {
        
        ChunkAccessCore.bindSections(
            this.sections, 
            chunkPos, 
            levelHeightAccessor, 
            biomeRegistry
        );
    }
}
