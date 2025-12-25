package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.*;
import net.minecraft.core.BlockPos;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;

import java.lang.foreign.MemorySegment;

/**
 * LevelChunkCore - 区块级别操作的核心业务逻辑
 */
public class LevelChunkCore {
    
    private int worldId = -1;
    private boolean initialized = false;
    private Level level;
    
    public void setLevel(Level level) {
        this.level = level;
    }
    
    private void ensureInit() {
        if (initialized) return;
        initialized = true;
        worldId = CrustWorldManager.getWorldId(level);
    }
    
    public boolean shouldProcess() {
        if (level == null || level.isClientSide()) return false;
        ensureInit();
        return worldId >= 0;
    }
    
    /**
     * 设置 BlockEntity 到 C++ Section
     */
    public void setBlockEntity(BlockEntity blockEntity) {
        if (!shouldProcess()) return;
        
        BlockPos pos = blockEntity.getBlockPos();
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        CompoundTag nbt = blockEntity.saveWithFullMetadata(level.registryAccess());
        int estimatedSize = DirectNbtSerializer.estimateSize(nbt);
        int bufferSize = Math.max(estimatedSize * 2, 4096);
        
        MemorySegment scratchpad = CrustBlockEntity.allocBlockEntityScratchpad(
            worldId, sx, sy, sz, bufferSize);
        
        if (scratchpad == null) {
            Crust.LOGGER.warn("[Crust] Failed to allocate scratchpad for BlockEntity at {}", pos);
            return;
        }
        
        try {
            DirectNbtSerializer serializer = new DirectNbtSerializer(scratchpad);
            int actualSize = serializer.serialize(nbt);
            
            boolean success = CrustBlockEntity.commitBlockEntity(
                worldId, sx, sy, sz, localX, localY, localZ, actualSize);
            
            if (!success) {
                Crust.LOGGER.warn("[Crust] Failed to commit BlockEntity at {}", pos);
            }
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error serializing BlockEntity at {}: {}", pos, e.getMessage());
            CrustBlockEntity.discardBlockEntityScratchpad(worldId, sx, sy, sz);
        }
    }
    
    /**
     * 从 C++ Section 移除 BlockEntity
     */
    public void removeBlockEntity(BlockPos pos) {
        if (!shouldProcess()) return;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        CrustBlockEntity.removeBlockEntity(worldId, sx, sy, sz, localX, localY, localZ);
    }
    
    /**
     * 从 C++ 加载 BlockEntity
     */
    public BlockEntity loadBlockEntityFromNative(BlockPos pos, BlockState state) {
        if (worldId < 0) return null;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        MemorySegment nbtData = CrustBlockEntity.getBlockEntityNbt(
            worldId, sx, sy, sz, localX, localY, localZ);
        
        if (nbtData == null) return null;
        
        try {
            CompoundTag nbt = DirectNbtDeserializer.fromMemorySegment(nbtData);
            return BlockEntity.loadStatic(pos, state, nbt, level.registryAccess());
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error loading BlockEntity at {}: {}", pos, e.getMessage());
            return null;
        }
    }
}
