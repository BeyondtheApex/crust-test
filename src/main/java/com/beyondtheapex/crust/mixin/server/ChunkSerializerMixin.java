package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.ChunkSerializerCore;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.storage.ChunkSerializer;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * ChunkSerializer Mixin - 服务端区块加载拦截
 * 
 * 业务逻辑委托给 ChunkSerializerCore。
 */
@Mixin(ChunkSerializer.class)
public abstract class ChunkSerializerMixin {
    
    @Inject(method = "read", at = @At("HEAD"), cancellable = true)
    private static void onRead(ServerLevel level, 
                               net.minecraft.world.entity.ai.village.poi.PoiManager poiManager,
                               net.minecraft.world.level.chunk.storage.RegionStorageInfo regionStorageInfo,
                               ChunkPos pos, 
                               CompoundTag tag, 
                               CallbackInfoReturnable<ProtoChunk> cir) {
        
        ProtoChunk result = ChunkSerializerCore.createChunkFromCore(level, pos);
        if (result != null) {
            cir.setReturnValue(result);
        }
    }
}
