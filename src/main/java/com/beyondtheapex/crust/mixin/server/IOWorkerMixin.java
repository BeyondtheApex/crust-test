package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.Crust;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.nbt.StreamTagVisitor;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.storage.IOWorker;
import net.minecraft.world.level.chunk.storage.RegionFileStorage;
import net.minecraft.world.level.chunk.storage.RegionStorageInfo;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import javax.annotation.Nullable;
import java.nio.file.Path;
import java.util.Optional;
import java.util.concurrent.CompletableFuture;

/**
 * IOWorker Mixin - 禁用原版区块 I/O 系统
 * 
 * <p>Crust 使用 C++ LMDB 存储，所有 I/O 在 C++ 端完成。
 * 这个 Mixin 让原版 IOWorker 变成 no-op：</p>
 * <ul>
 *   <li>loadAsync() 返回 Optional.empty() - 让游戏生成新区块</li>
 *   <li>store() 返回已完成的 Future - 不存储任何数据</li>
 *   <li>scanChunk() 返回 RESULT.STOP - 跳过扫描</li>
 * </ul>
 * 
 * <p>原版系统仍然存在（RegionFileStorage 等），但不做任何实际 I/O。
 * 这是最简单的禁用方式，避免复杂的替换逻辑。</p>
 */
@Mixin(IOWorker.class)
public abstract class IOWorkerMixin {
    
    @Shadow @Final private RegionFileStorage storage;
    
    /** 是否是 region 类型（地形数据）的 IOWorker */
    @Unique
    private boolean ba_crust$isRegionWorker = false;
    
    /**
     * 在构造函数末尾检查类型
     */
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(RegionStorageInfo info, Path folder, boolean sync, CallbackInfo ci) {
        // 只禁用 "region" 类型（地形数据）
        // entities 和 poi 使用原版 IO
        ba_crust$isRegionWorker = "region".equals(info.type());
        
        if (ba_crust$isRegionWorker && Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] IOWorker for region type detected, I/O will be disabled");
        }
    }
    
    /**
     * 禁用区块加载 - 始终返回空
     * 
     * <p>返回 Optional.empty() 让游戏认为区块不存在，触发生成。
     * 实际的数据加载在 C++ Section inflate 时完成。</p>
     */
    @Inject(method = "loadAsync", at = @At("HEAD"), cancellable = true)
    private void onLoadAsync(ChunkPos chunkPos, CallbackInfoReturnable<CompletableFuture<Optional<CompoundTag>>> cir) {
        if (!ba_crust$isRegionWorker) {
            return;  // 让原版处理 entities/poi
        }
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] IOWorker.loadAsync DISABLED at [{},{}]", 
                chunkPos.x, chunkPos.z);
        }
        
        // 返回空，让游戏生成新区块
        // 实际数据通过 C++ Section inflate 从 LMDB 加载
        cir.setReturnValue(CompletableFuture.completedFuture(Optional.empty()));
    }
    
    /**
     * 禁用区块存储 - 立即完成
     * 
     * <p>返回已完成的 Future，不做任何存储。
     * 实际存储通过 C++ 的 GlobalDirtyTracker 和 saveDirtySections 完成。</p>
     */
    @Inject(method = "store", at = @At("HEAD"), cancellable = true)
    private void onStore(ChunkPos chunkPos, @Nullable CompoundTag chunkData, 
                          CallbackInfoReturnable<CompletableFuture<Void>> cir) {
        if (!ba_crust$isRegionWorker) {
            return;  // 让原版处理 entities/poi
        }
        
        if (Crust.DEBUG) {
            Crust.LOGGER.debug("[Crust] IOWorker.store DISABLED at [{},{}]", 
                chunkPos.x, chunkPos.z);
        }
        
        // 立即返回完成，不存储任何数据
        cir.setReturnValue(CompletableFuture.completedFuture(null));
    }
    
    /**
     * 禁用区块扫描 - 跳过
     */
    @Inject(method = "scanChunk", at = @At("HEAD"), cancellable = true)
    private void onScanChunk(ChunkPos chunkPos, StreamTagVisitor visitor, 
                              CallbackInfoReturnable<CompletableFuture<Void>> cir) {
        if (!ba_crust$isRegionWorker) {
            return;
        }
        
        // 返回完成的 Future
        cir.setReturnValue(CompletableFuture.completedFuture(null));
    }
    
    /**
     * 禁用旧区块检测 - 始终返回 false
     */
    @Inject(method = "isOldChunkAround", at = @At("HEAD"), cancellable = true)
    private void onIsOldChunkAround(ChunkPos chunkPos, int radius, 
                                     CallbackInfoReturnable<Boolean> cir) {
        if (!ba_crust$isRegionWorker) {
            return;
        }
        
        cir.setReturnValue(false);
    }
}
