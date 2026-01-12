package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.api.ICrustChunk;
import com.beyondtheapex.crust.core.ChunkSectionBinder;
import com.beyondtheapex.crust.core.LevelChunkCore;
import net.minecraft.core.BlockPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import net.minecraft.world.level.chunk.LevelChunk;

/**
 * LevelChunk Mixin - 服务端区块拦截
 * 
 * 职责：
 * 1. 实现 ICrustChunk 接口，管理 Java Chunk 与 C++ ChunkColumn 的绑定
 * 2. BlockEntity 操作委托给 LevelChunkCore
 * 3. 在 setLoaded(false) 时触发 C++ 侧的保存和卸载
 * 
 * 生命周期：
 * - 绑定：由 ChunkAccessMixin.onInit() 在构造时绑定 sections
 * - 释放：由 setLoaded(false) 在区块卸载时触发 C++ 保存
 */
@Mixin(LevelChunk.class)
public abstract class LevelChunkMixin implements ICrustChunk {
    
    @Shadow @Final Level level;
    
    @Unique
    private final LevelChunkCore ba_crust$core = new LevelChunkCore();
    
    @Unique
    private boolean ba_crust$coreInitialized = false;
    
    // Chunk 绑定状态
    @Unique
    private int ba_crust$worldId = -1;
    
    @Unique
    private int ba_crust$chunkX;
    
    @Unique
    private int ba_crust$chunkZ;
    
    @Unique
    private boolean ba_crust$bound = false;
    
    // ========================================================================
    // ICrustChunk 接口实现
    // ========================================================================
    
    @Override
    public int ba_crust$getWorldId() {
        return ba_crust$worldId;
    }
    
    @Override
    public int ba_crust$getChunkX() {
        return ba_crust$chunkX;
    }
    
    @Override
    public int ba_crust$getChunkZ() {
        return ba_crust$chunkZ;
    }
    
    @Override
    public boolean ba_crust$isBound() {
        return ba_crust$bound;
    }
    
    @Override
    public void ba_crust$bind(int worldId, int chunkX, int chunkZ) {
        if (ba_crust$bound) {
            return; // 已绑定，跳过
        }
        
        this.ba_crust$worldId = worldId;
        this.ba_crust$chunkX = chunkX;
        this.ba_crust$chunkZ = chunkZ;
        this.ba_crust$bound = true;
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Chunk [{}, {}] bound (worldId={})", chunkX, chunkZ, worldId);
        }
    }
    
    @Override
    public void ba_crust$release() {
        if (!ba_crust$bound) {
            return; // 未绑定，跳过
        }
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] Chunk [{}, {}] released (Java state cleared, worldId={})", 
                ba_crust$chunkX, ba_crust$chunkZ, ba_crust$worldId);
        }
        
        this.ba_crust$bound = false;
        this.ba_crust$worldId = -1;
    }
    
    // ========================================================================
    // LevelChunkCore 初始化
    // ========================================================================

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
    
    // ========================================================================
    // Chunk 卸载钩子
    // ========================================================================
    
    /**
     * 拦截 setLoaded(false)，触发 C++ 侧保存和卸载
     * 
     * <p>ChunkMap.scheduleUnload() 在卸载区块前调用 setLoaded(false)。
     * 这是最佳的卸载钩子点，此时区块还未被保存（save() 在之后调用）。</p>
     */
    @Inject(method = "setLoaded", at = @At("HEAD"))
    private void ba_crust$onSetLoaded(boolean loaded, CallbackInfo ci) {
        LevelChunk self = (LevelChunk)(Object)this;
        
        // setLoaded(true): 确保绑定
        if (loaded) {
            if (!ba_crust$bound && level instanceof net.minecraft.server.level.ServerLevel) {
                int worldId = CrustWorldManager.getWorldId(level);
                if (worldId >= 0) {
                    ba_crust$bind(worldId, self.getPos().x, self.getPos().z);
                }
            }
            return; // setLoaded(true) 处理完毕
        }
        
        // setLoaded(false): 保存并卸载
        if (ba_crust$bound) {
            ChunkPos chunkPos = new ChunkPos(ba_crust$chunkX, ba_crust$chunkZ);
            ChunkSectionBinder.saveAndUnloadOnDispose(level, chunkPos);
            ba_crust$release();
        }
    }
}
