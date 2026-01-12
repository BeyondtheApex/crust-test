package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.HeightmapCore;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.levelgen.Heightmap;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * Heightmap Mixin - 服务端高度图拦截
 * 
 * 业务逻辑委托给 HeightmapCore。
 */
@Mixin(Heightmap.class)
public abstract class HeightmapMixin {
    
    @Shadow @Final private ChunkAccess chunk;
    
    @Unique
    private final HeightmapCore ba_crust$core = new HeightmapCore();
    
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(ChunkAccess chunk, Heightmap.Types type, CallbackInfo ci) {
        ba_crust$core.init(chunk, type);
    }
    
    @Inject(method = "getFirstAvailable(II)I", at = @At("HEAD"), cancellable = true)
    private void onGetFirstAvailable(int x, int z, CallbackInfoReturnable<Integer> cir) {
        Integer result = ba_crust$core.getFirstAvailable(x, z);
        if (result != null) cir.setReturnValue(result);
    }
    
    @Inject(method = "update", at = @At("HEAD"), cancellable = true)
    private void onUpdate(int x, int y, int z, BlockState state, CallbackInfoReturnable<Boolean> cir) {
        Boolean result = ba_crust$core.update(x, y, z, state);
        if (result != null) cir.setReturnValue(result);
    }
    
    @Inject(method = "setHeight", at = @At("HEAD"), cancellable = true)
    private void onSetHeight(int x, int z, int value, CallbackInfo ci) {
        if (ba_crust$core.setHeight(x, z, value)) {
            ci.cancel();
        }
    }
}
