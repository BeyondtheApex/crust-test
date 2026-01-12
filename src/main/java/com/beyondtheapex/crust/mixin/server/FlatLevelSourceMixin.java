package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.FlatLevelSourceCore;
import net.minecraft.world.level.StructureManager;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.levelgen.FlatLevelSource;
import net.minecraft.world.level.levelgen.RandomState;
import net.minecraft.world.level.levelgen.blending.Blender;
import net.minecraft.world.level.levelgen.flat.FlatLevelGeneratorSettings;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.util.concurrent.CompletableFuture;

/**
 * FlatLevelSource Mixin - 服务端超平坦生成拦截
 * 
 * 业务逻辑委托给 FlatLevelSourceCore。
 */
@Mixin(FlatLevelSource.class)
public abstract class FlatLevelSourceMixin {
    
    @Shadow @Final private FlatLevelGeneratorSettings settings;
    
    @Inject(method = "fillFromNoise", at = @At("HEAD"), cancellable = true)
    private void onFillFromNoise(Blender blender, RandomState randomState, 
                                  StructureManager structureManager, ChunkAccess chunk,
                                  CallbackInfoReturnable<CompletableFuture<ChunkAccess>> cir) {
        
        if (FlatLevelSourceCore.generateChunk(settings, structureManager, chunk)) {
            cir.setReturnValue(CompletableFuture.completedFuture(chunk));
        }
    }
}
