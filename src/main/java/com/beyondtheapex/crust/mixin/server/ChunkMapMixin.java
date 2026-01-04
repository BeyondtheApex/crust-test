package com.beyondtheapex.crust.mixin.server;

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
 */
@Mixin(ChunkMap.class)
public abstract class ChunkMapMixin {
    
    @Shadow @Final ServerLevel level;
    
    /**
     * 拦截 ChunkMap.save()，对 Crust 管理的 Chunk 禁用原版保存
     */
    @Inject(method = "save", at = @At("HEAD"), cancellable = true)
    private void ba_crust$onSave(ChunkAccess chunk, CallbackInfoReturnable<Boolean> cir) {
        if (!NativeLoader.isInitialized()) {
            return; // 未初始化，走原版
        }
        
        // 只处理 LevelChunk（完整区块）
        if (!(chunk instanceof LevelChunk levelChunk)) {
            return; // ProtoChunk 等走原版
        }
        
        // 检查是否有 Crust 管理的 Section
        // 只要有一个 Section 绑定，就说明这个 Chunk 是 Crust 管理的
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
            return; // 没有 Crust Section，走原版
        }
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) {
            return; // 无效 worldId，走原版
        }
        
        CrustRegionManager manager = CrustWorldManager.getRegionManager(level);
        if (manager == null) {
            return; // 无 RegionManager，走原版
        }
        
        // Crust 管理的 Chunk：
        // 1. 数据保存由 ServerChunkCacheMixin 批量处理 (crust_saveDirtySections)
        // 2. 这里只需要禁用原版保存
        // 3. 清除 unsaved 标志
        
        // if (Crust.DEBUG) {
        //     Crust.LOGGER.debug("[Crust] ChunkMap.save(): Crust chunk {}, skipping vanilla save", chunk.getPos());
        // }
        
        // 清除 unsaved 标志（原版会做这个）
        chunk.setUnsaved(false);
        
        // 返回 true 表示"已保存"，取消原版保存
        cir.setReturnValue(true);
    }
    
    // ========================================================================
    // 处理 ProtoChunk 卸载（释放 C++ Section，避免内存泄漏）
    // ========================================================================
    
    /**
     * 拦截 scheduleUnload，处理非 LevelChunk 类型的卸载
     * 
     * <p>LevelChunk 的卸载由 LevelChunkMixin.setLoaded(false) 处理。
     * 但 ProtoChunk 等不会调用 setLoaded(false)，需要在这里处理。</p>
     * 
     * <p>注意：我们只做 unload（释放内存），不做 save。
     * ProtoChunk 的数据是部分生成的，不应该保存。
     * 如果原版决定保存（基于 ChunkStatus），那是原版的逻辑。</p>
     */
    @Inject(method = "scheduleUnload", at = @At("HEAD"))
    private void ba_crust$onScheduleUnload(long chunkPos, ChunkHolder chunkHolder, CallbackInfo ci) {
        if (!NativeLoader.isInitialized()) return;
        
        ChunkAccess chunk = chunkHolder.getLatestChunk();
        if (chunk == null) return;
        
        // LevelChunk 由 setLoaded(false) 处理，这里跳过
        if (chunk instanceof LevelChunk) {
            return;
        }
        
        // 对于 ProtoChunk 等非 LevelChunk 类型，检查是否有绑定的 Section
        boolean hasCrustSection = false;
        LevelChunkSection[] sections = chunk.getSections();
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection crustSection && crustSection.ba_crust$isBound()) {
                hasCrustSection = true;
                // 释放 Java 侧的绑定（清除指针引用）
                crustSection.ba_crust$release();
            }
        }
        
        if (!hasCrustSection) return;
        
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) return;
        
        ChunkPos pos = chunk.getPos();
        
        // 只 unload，不 save（ProtoChunk 数据不应持久化）
        CrustChunk.unloadChunk(worldId, pos.x, pos.z);
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] scheduleUnload: non-LevelChunk {} at [{},{}] - C++ unloaded (no save)",
                chunk.getClass().getSimpleName(), pos.x, pos.z);
        }
    }
}
