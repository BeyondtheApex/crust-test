package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustBlockEntity;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.core.BlockPos;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.nbt.NbtIo;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

/**
 * BlockEntitySaveHelper - BlockEntity NBT 保存辅助类 (Column-based)
 * 
 * 在 BlockEntity 序列化时调用，将完整 NBT（除容器物品外）写入 C++ BlobStore
 * 
 * 设计原则：
 * 1. 保存完整 NBT，包括位置等所有数据
 * 2. 移除容器物品（Items 等）- ContainerStorage 负责
 * 3. 使用 handle 快速访问（O(1)）
 */
public class BlockEntitySaveHelper {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(BlockEntitySaveHelper.class);

    
    /**
     * 保存 BlockEntity 的 NBT 到 C++（使用已序列化的 CompoundTag）
     * 
     * 由 BlockEntityMixin.saveWithFullMetadata 拦截调用
     * 
     * @param blockEntity Java BlockEntity 对象
     * @param nbt 已序列化的完整 NBT（saveWithFullMetadata 的结果）
     * @param worldId 世界 ID（用于获取 columnPtr）
     * @param sx Section X 坐标（等于 chunkX）
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标（等于 chunkZ）
     * @param handle C++ handle
     * @return 成功返回 true
     */
    public static boolean saveBlockEntityNbt(BlockEntity blockEntity, CompoundTag nbt,
                                              int worldId, int sx, int sy, int sz, int handle) {
        if (blockEntity == null || nbt == null) return false;
        if (NativeLoader.isNotInitialized()) return false;
        if (worldId < 0 || handle == CrustBlockEntity.INVALID_HANDLE) return false;
        
        Level level = blockEntity.getLevel();
        if (level == null || level.isClientSide()) return false;
        
        // 获取 columnPtr
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, sx, sz);
        if (columnPtr == null) return false;
        
        try {
            // 1. 复制 NBT（避免修改原始数据）
            CompoundTag nbtCopy = nbt.copy();
            
            // 2. 移除容器物品组件（容器数据由 ContainerStorage 单独存储）
            // TODO: MC 1.21.11 changed removeComponentsFromTag to take ValueOutput instead of CompoundTag
            // blockEntity.removeComponentsFromTag(nbtCopy);
            
            // 3. 序列化 NBT 到字节数组
            byte[] nbtBytes = serializeNbt(nbtCopy);
            if (nbtBytes == null || nbtBytes.length == 0) {
                return false;
            }
            
            // 4. 写入 C++
            try (Arena arena = Arena.ofConfined()) {
                MemorySegment nbtSegment = arena.allocate(nbtBytes.length);
                MemorySegment.copy(nbtBytes, 0, nbtSegment, 
                    java.lang.foreign.ValueLayout.JAVA_BYTE, 0, nbtBytes.length);
                
                return CrustBlockEntity.updateNbtByHandle(columnPtr, sy, 
                    handle, nbtSegment, nbtBytes.length);
            }
        } catch (Throwable e) {
            LOGGER.error("[Crust] Failed to save BlockEntity NBT at {}: {}", 
                blockEntity.getBlockPos(), e.getMessage());
            return false;
        }
    }
    
    /**
     * 序列化 CompoundTag 到字节数组
     */
    private static byte[] serializeNbt(CompoundTag nbt) {
        try {
            ByteArrayOutputStream baos = new ByteArrayOutputStream();
            NbtIo.write(nbt, new DataOutputStream(baos));
            return baos.toByteArray();
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to serialize NBT: {}", e.getMessage());
            return null;
        }
    }
}
