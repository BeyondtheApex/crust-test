package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.LevelChunkCore;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.chunk.LevelChunk;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

/**
 * LevelChunk Mixin - 服务端区块拦截（BlockEntity）
 * 
 * 业务逻辑委托给 LevelChunkCore。
 */
@Mixin(LevelChunk.class)
public abstract class LevelChunkMixin {
    
    @Shadow @Final Level level;
    
    @Unique
    private final LevelChunkCore ba_crust$core = new LevelChunkCore();
    
    @Unique
    private boolean ba_crust$coreInitialized = false;
    
    @Unique
    private void ba_crust$ensureCoreInit() {
        if (!ba_crust$coreInitialized) {
            ba_crust$coreInitialized = true;
            ba_crust$core.setLevel(level);
        }
    }
    
    @Inject(method = "setBlockEntity", at = @At("HEAD"))
    private void onSetBlockEntity(BlockEntity blockEntity, CallbackInfo ci) {
        ba_crust$ensureCoreInit();
        ba_crust$core.setBlockEntity(blockEntity);
    }
    
    @Inject(method = "removeBlockEntity", at = @At("HEAD"))
    private void onRemoveBlockEntity(BlockPos pos, CallbackInfo ci) {
        ba_crust$ensureCoreInit();
        ba_crust$core.removeBlockEntity(pos);
    }
}
