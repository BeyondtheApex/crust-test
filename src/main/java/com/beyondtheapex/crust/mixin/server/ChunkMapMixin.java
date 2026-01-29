package com.beyondtheapex.crust.mixin.server;

// TEMPORARILY DISABLED for MC 1.21.11 migration
// TODO: Re-enable after fixing API changes

/*
import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.CrustChunk;
import com.beyondtheapex.crust.native_bridge.CrustRegionManager;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.server.level.ChunkMap;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;
*/

/**
 * ChunkMap Mixin - 禁用原版区块保存
 * 
 * <p>对于 Crust 管理的 LevelChunk，禁用原版的 ChunkSerializer.write() 保存。
 * 实际的保存由 ServerChunkCacheMixin 在 save(flush) 时批量完成。</p>
 * 
 * <h2>设计理念</h2>
 * <ul>
 *   <li>不需要跟踪每个 Chunk 是否绑定（ICrustChunk）</li>
 *   <li>只需要检查 Section 是否绑定</li>
 *   <li>绑定的 Chunk → 禁用原版保存，返回 true</li>
 *   <li>未绑定的 Chunk → 走原版逻辑</li>
 * </ul>
 * 
 * TEMPORARILY DISABLED for MC 1.21.11 migration
 */
// @Mixin(ChunkMap.class)
public abstract class ChunkMapMixin {
    /*
    @Shadow @Final ServerLevel level;
    
    @Inject(method = "save", at = @At("HEAD"), cancellable = true)
    private void ba_crust$onSave(ChunkAccess chunk, CallbackInfoReturnable<Boolean> cir) {
        if (!NativeLoader.isInitialized()) {
            return;
        }
        
        if (!(chunk instanceof LevelChunk levelChunk)) {
            return;
        }
        
        boolean hasCrustSection = false;
        LevelChunkSection[] sections = levelChunk.getSections();
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                hasCrustSection = true;
                break;
            }
        }
        
        if (!hasCrustSection) {
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ChunkMap.save(): no Crust sections, using vanilla for {}", chunk.getPos());
            }
            return;
        }
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) {
            return;
        }
        
        CrustRegionManager manager = CrustWorldManager.getRegionManager(level);
        if (manager == null) {
            return;
        }
        
        chunk.setUnsaved(false);
        
        cir.setReturnValue(true);
    }
    
    @Inject(method = "scheduleUnload", at = @At("HEAD"))
    private void ba_crust$onScheduleUnload(long chunkPos, ChunkHolder chunkHolder, CallbackInfo ci) {
        if (!NativeLoader.isInitialized()) return;
        
        ChunkAccess chunk = chunkHolder.getLatestChunk();
        if (chunk == null) return;
        
        if (chunk instanceof LevelChunk) {
            return;
        }
        
        boolean hasCrustSection = false;
        LevelChunkSection[] sections = chunk.getSections();
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                hasCrustSection = true;
                crustSection.ba_crust$release();
            }
        }
        
        if (!hasCrustSection) return;
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) return;
        
        ChunkPos pos = chunk.getPos();
        
        CrustChunk.unloadChunk(worldId, pos.x, pos.z);
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] scheduleUnload: non-LevelChunk {} at [{},{}] - C++ unloaded (no save)",
                chunk.getClass().getSimpleName(), pos.x, pos.z);
        }
    }
    */
}
