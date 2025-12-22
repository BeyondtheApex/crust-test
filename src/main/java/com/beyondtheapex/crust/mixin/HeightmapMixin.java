package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.ProtoChunk;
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
 * HeightmapMixin - 将游戏高度图访问重定向到 C++ 核心
 * 
 * 策略：
 * 1. 在构造函数中捕获 Heightmap.Types 类型
 * 2. getFirstAvailable() - 从 C++ 读取高度
 * 3. update() - 增量更新时返回正确的变化状态
 * 
 * 这样游戏和 mod 以为是在操作原版数据，实际上是我们的 C++ 核心维护的
 */
@Mixin(Heightmap.class)
public abstract class HeightmapMixin {
    
    @Shadow @Final private ChunkAccess chunk;
    
    // 原版 Heightmap 不存储 type 字段，我们需要自己添加
    @Unique
    private Heightmap.Types ba_crust$type;
    
    // ========================================================================
    // 构造函数注入 - 捕获类型
    // ========================================================================
    
    @Inject(method = "<init>", at = @At("RETURN"))
    private void onInit(ChunkAccess chunk, Heightmap.Types type, CallbackInfo ci) {
        this.ba_crust$type = type;
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 将 Heightmap.Types 转换为 C++ 类型常量
     */
    @Unique
    private int ba_crust$toCppType() {
        if (this.ba_crust$type == null) {
            return CrustNative.HEIGHTMAP_WORLD_SURFACE; // 默认
        }
        return switch (this.ba_crust$type) {
            case WORLD_SURFACE, WORLD_SURFACE_WG -> CrustNative.HEIGHTMAP_WORLD_SURFACE;
            case MOTION_BLOCKING -> CrustNative.HEIGHTMAP_MOTION_BLOCKING;
            case OCEAN_FLOOR, OCEAN_FLOOR_WG -> CrustNative.HEIGHTMAP_OCEAN_FLOOR;
            case MOTION_BLOCKING_NO_LEAVES -> CrustNative.HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES;
        };
    }
    
    /**
     * 获取当前区块的世界 ID
     */
    @Unique
    private int ba_crust$getWorldId() {
        // 从 chunk 获取 Level
        if (this.chunk instanceof LevelChunk levelChunk) {
            return CrustWorldManager.getWorldId(levelChunk.getLevel());
        } else if (this.chunk instanceof ProtoChunk) {
            // ProtoChunk 没有关联的 Level，使用线程上下文
            return CrustWorldManager.getCurrentThreadWorldId();
        }
        return -1;
    }
    
    /**
     * 检查是否应该使用 C++ 核心（仅检查基本条件）
     */
    @Unique
    private boolean ba_crust$shouldUseCpp() {
        if (!CrustNative.isInitialized()) {
            return false;
        }
        int worldId = ba_crust$getWorldId();
        return worldId >= 0;
    }
    
    /**
     * 检查 C++ 核心是否有该区块的数据
     */
    @Unique
    private boolean ba_crust$hasColumnData(int worldId, int chunkX, int chunkZ) {
        return CrustNative.hasColumn(worldId, chunkX, chunkZ);
    }
    
    // ========================================================================
    // 注入点
    // ========================================================================
    
    /**
     * 拦截 getFirstAvailable(int, int) - 从 C++ 读取高度
     * 
     * 原版行为: return this.data.get(index) + this.chunk.getMinBuildHeight();
     * Crust 行为: 直接从 C++ ChunkColumn 的高度图数组读取
     */
    @Inject(method = "getFirstAvailable(II)I", at = @At("HEAD"), cancellable = true)
    private void onGetFirstAvailable(int x, int z, CallbackInfoReturnable<Integer> cir) {
        if (!ba_crust$shouldUseCpp()) {
            return;
        }
        
        int worldId = ba_crust$getWorldId();
        int chunkX = this.chunk.getPos().x;
        int chunkZ = this.chunk.getPos().z;
        
        // 检查 C++ 核心是否有这个区块的数据
        // 如果没有，使用原版行为
        if (!ba_crust$hasColumnData(worldId, chunkX, chunkZ)) {
            return;
        }
        
        // 计算世界坐标
        int worldX = (chunkX << 4) | (x & 15);
        int worldZ = (chunkZ << 4) | (z & 15);
        
        int height = CrustNative.getHeight(worldId, worldX, worldZ, ba_crust$toCppType());
        
        // 安全检查：如果高度图值小于世界最小高度，返回最小高度
        // 这可能发生在区块刚创建、高度图尚未完全初始化时
        int minBuildHeight = this.chunk.getMinBuildHeight();
        if (height < minBuildHeight) {
            height = minBuildHeight;
        }
        
        cir.setReturnValue(height);
    }
    
    /**
     * 拦截 update(int, int, int, BlockState) - 增量更新高度图
     * 
     * 原版行为：复杂的扫描逻辑
     * Crust 行为：由 C++ 核心处理，只需通知变更
     * 
     * 注意：我们仍然需要返回正确的值来告知调用者高度图是否变化
     */
    @Inject(method = "update", at = @At("HEAD"), cancellable = true)
    private void onUpdate(int x, int y, int z, BlockState state, CallbackInfoReturnable<Boolean> cir) {
        if (!ba_crust$shouldUseCpp()) {
            return;
        }
        
        int worldId = ba_crust$getWorldId();
        int chunkX = this.chunk.getPos().x;
        int chunkZ = this.chunk.getPos().z;
        
        // 检查 C++ 核心是否有这个区块的数据
        if (!ba_crust$hasColumnData(worldId, chunkX, chunkZ)) {
            return;
        }
        
        // 获取更新前的高度
        int worldX = (chunkX << 4) | (x & 15);
        int worldZ = (chunkZ << 4) | (z & 15);
        int heightBefore = CrustNative.getHeight(worldId, worldX, worldZ, ba_crust$toCppType());
        
        // C++ 核心的 updateHeight 会在 setBlock 时被调用
        // 这里我们只需要读取更新后的值来判断是否变化
        // 由于 setBlock 已经触发了 C++ 更新，直接返回即可
        
        int heightAfter = CrustNative.getHeight(worldId, worldX, worldZ, ba_crust$toCppType());
        cir.setReturnValue(heightBefore != heightAfter);
    }
    
    // ========================================================================
    // setHeight 拦截 - 屏蔽 Java 高度图写入
    // ========================================================================
    
    /**
     * 拦截 setHeight - 屏蔽写入
     * 
     * 原版行为：this.data.set(index, value - minBuildHeight)
     * Crust 行为：什么都不做，C++ 核心在 setBlock 时已经更新了高度图
     * 
     * primeHeightmaps 会调用这个方法，但 C++ 高度图已经在地形生成时正确计算，
     * 装饰阶段的方块变更也会通过 setBlockState -> updateHeight 更新 C++。
     * 所以 Java 端的 setHeight 可以安全忽略。
     */
    @Inject(method = "setHeight", at = @At("HEAD"), cancellable = true)
    private void onSetHeight(int x, int z, int value, CallbackInfo ci) {
        if (!ba_crust$shouldUseCpp()) {
            return;
        }
        
        int worldId = ba_crust$getWorldId();
        int chunkX = this.chunk.getPos().x;
        int chunkZ = this.chunk.getPos().z;
        
        // 检查 C++ 核心是否有这个区块的数据
        if (!ba_crust$hasColumnData(worldId, chunkX, chunkZ)) {
            return;
        }
        
        // 屏蔽原版写入 - C++ 核心已经有正确的高度图
        ci.cancel();
    }
}
