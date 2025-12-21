package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import com.beyondtheapex.crust.native_bridge.DirectNbtSerializer;
import com.beyondtheapex.crust.native_bridge.DirectNbtDeserializer;
import net.minecraft.core.BlockPos;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;

import java.lang.foreign.MemorySegment;

/**
 * LevelChunkMixin - 区块级别拦截（含 BlockEntity）
 * 
 * BlockEntity 存储策略：
 * - 物理存储：分散到各个 Section（C++ SectionComplexData）
 * - 逻辑视图：运行时聚合为 Chunk 级别的 Map
 * - NBT 透传：C++ 只存储二进制，不解析
 * - 零拷贝：Java 直接写入 C++ 内存
 */
@Mixin(LevelChunk.class)
public abstract class LevelChunkMixin {
    
    // level 字段定义在 LevelChunk 中
    @Shadow @Final Level level;
    
    // 注意: chunkPos, blockEntities, getSections(), getMinBuildHeight() 定义在父类 ChunkAccess 中
    // 不能在 LevelChunk Mixin 中 @Shadow
    @Shadow public abstract BlockState getBlockState(BlockPos pos);
    
    @Unique
    private boolean ba_crust$initialized = false;
    
    @Unique
    private int ba_crust$worldId = -1;
    
    /**
     * 拦截 setBlockEntity - 存储到 C++ Section
     */
    @Inject(method = "setBlockEntity", at = @At("HEAD"))
    private void onSetBlockEntity(BlockEntity blockEntity, CallbackInfo ci) {
        if (level.isClientSide()) return;
        
        ba_crust$ensureInit();
        if (ba_crust$worldId < 0) return;
        
        BlockPos pos = blockEntity.getBlockPos();
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        // 序列化 BlockEntity 到 NBT
        CompoundTag nbt = blockEntity.saveWithFullMetadata(level.registryAccess());
        
        // 估算大小并分配暂存区
        int estimatedSize = DirectNbtSerializer.estimateSize(nbt);
        int bufferSize = Math.max(estimatedSize * 2, 4096);  // 留余量
        
        MemorySegment scratchpad = CrustNative.allocBlockEntityScratchpad(
            ba_crust$worldId, sx, sy, sz, bufferSize);
        
        if (scratchpad == null) {
            Crust.LOGGER.warn("[Crust] Failed to allocate scratchpad for BlockEntity at {}", pos);
            return;
        }
        
        try {
            // 零拷贝序列化
            DirectNbtSerializer serializer = new DirectNbtSerializer(scratchpad);
            int actualSize = serializer.serialize(nbt);
            
            // 提交到 C++
            boolean success = CrustNative.commitBlockEntity(
                ba_crust$worldId, sx, sy, sz, localX, localY, localZ, actualSize);
            
            if (!success) {
                Crust.LOGGER.warn("[Crust] Failed to commit BlockEntity at {}", pos);
            }
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error serializing BlockEntity at {}: {}", pos, e.getMessage());
            CrustNative.discardBlockEntityScratchpad(ba_crust$worldId, sx, sy, sz);
        }
    }
    
    /**
     * 拦截 removeBlockEntity - 从 C++ Section 移除
     */
    @Inject(method = "removeBlockEntity", at = @At("HEAD"))
    private void onRemoveBlockEntity(BlockPos pos, CallbackInfo ci) {
        if (level.isClientSide()) return;
        
        ba_crust$ensureInit();
        if (ba_crust$worldId < 0) return;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        CrustNative.removeBlockEntity(ba_crust$worldId, sx, sy, sz, localX, localY, localZ);
    }
    
    /**
     * 从 C++ 加载 BlockEntity（如果存在）
     */
    @Unique
    private BlockEntity ba_crust$loadBlockEntityFromNative(BlockPos pos) {
        if (ba_crust$worldId < 0) return null;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        MemorySegment nbtData = CrustNative.getBlockEntityNbt(
            ba_crust$worldId, sx, sy, sz, localX, localY, localZ);
        
        if (nbtData == null) return null;
        
        try {
            // 反序列化 NBT
            CompoundTag nbt = DirectNbtDeserializer.fromMemorySegment(nbtData);
            
            // 从 NBT 创建 BlockEntity
            BlockState state = getBlockState(pos);
            return BlockEntity.loadStatic(pos, state, nbt, level.registryAccess());
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error loading BlockEntity from native at {}: {}", pos, e.getMessage());
            return null;
        }
    }
    
    @Unique
    private void ba_crust$ensureInit() {
        if (ba_crust$initialized) return;
        ba_crust$initialized = true;
        ba_crust$worldId = CrustWorldManager.getWorldId(level);
    }
}
