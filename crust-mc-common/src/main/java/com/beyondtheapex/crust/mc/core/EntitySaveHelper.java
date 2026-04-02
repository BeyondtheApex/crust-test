package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.CrustEntity;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.nbt.NbtIo;
import net.minecraft.world.Container;
import net.minecraft.world.entity.Entity;

import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

/**
 * EntitySaveHelper - Entity NBT 保存辅助类 (Column-based)
 * 
 * 在 Entity 序列化时调用，将完整 NBT（除容器物品外）写入 C++ BlobStore
 * 
 * 设计原则：
 * 1. 保存完整 NBT，包括位置等所有数据
 * 2. 移除容器物品（Items 等）- ContainerStorage 负责
 * 3. 使用 handle 快速访问（O(1)）
 */
public class EntitySaveHelper {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(EntitySaveHelper.class);

    
    /**
     * 保存 Entity 的 NBT 到 C++（使用已序列化的 CompoundTag）
     * 
     * 由 EntityMixin.saveWithoutId 拦截调用
     * 
     * @param entity Java Entity 对象
     * @param nbt 已序列化的完整 NBT（saveWithoutId 的结果）
     * @param worldId 世界 ID（用于获取 columnPtr）
     * @param sx Section X 坐标（等于 chunkX）
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标（等于 chunkZ）
     * @param handle C++ handle
     * @return 成功返回 true
     */
    public static boolean saveEntityNbt(Entity entity, CompoundTag nbt,
                                         int worldId, int sx, int sy, int sz, int handle) {
        if (entity == null || nbt == null) return false;
        if (NativeLoader.isNotInitialized()) return false;
        if (worldId < 0 || handle == CrustEntity.INVALID_HANDLE) return false;
        
        // 只在服务端操作
        if (entity.level() == null || entity.level().isClientSide()) return false;
        
        // 获取 columnPtr
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, sx, sz);
        if (columnPtr == null) return false;
        
        try {
            // 1. 复制 NBT（避免修改原始数据）
            CompoundTag nbtCopy = nbt.copy();
            
            // 2. 移除容器物品（容器数据由 ContainerStorage 单独存储）
            if (entity instanceof Container) {
                removeContainerItems(nbtCopy);
            }
            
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
                
                return CrustEntity.updateNbtByHandle(columnPtr, sy, 
                    handle, nbtSegment, nbtBytes.length);
            }
        } catch (Throwable e) {
            LOGGER.error("[Crust] Failed to save Entity NBT: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 移除 NBT 中的容器物品
     * 
     * 只移除被 ContainerStorage 接管的物品列表，保留装备槽位
     * - Items: ContainerEntity（箱子矿车等）的物品
     * - 不移除 HandItems/ArmorItems: 这是 Mob 的装备槽位，不由 ContainerStorage 管理
     */
    private static void removeContainerItems(CompoundTag nbt) {
        // 只移除被 ContainerStorage 接管的物品
        nbt.remove("Items");
        // 注意：不移除 HandItems 和 ArmorItems
        // 这些是 Mob 的装备槽位，不由 ContainerStorage 管理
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
