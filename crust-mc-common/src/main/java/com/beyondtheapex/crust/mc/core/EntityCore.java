package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.mc.native_bridge.CrustContainerProxy;
import com.beyondtheapex.crust.bridge.native_bridge.CrustEntity;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.core.SectionPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.Container;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.Level;

import java.lang.foreign.MemorySegment;
import java.util.UUID;

/**
 * EntityCore - Entity 生命周期管理的核心业务逻辑 (Column-based)
 * 
 * 处理：
 * 1. Entity 添加到世界 → 注册到 C++ EntityRegistry
 * 2. Entity 移除 → 从 C++ EntityRegistry 注销
 * 3. Entity Section 转移 → 调用 moveEntityByHandle
 * 4. Container 绑定 → 调用 setContainerByHandle
 * 
 * Mixin 只负责事件拦截，业务逻辑全部委托给此类。
 */
public class EntityCore {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(EntityCore.class);

    
    // ========================================================================
    // 工具方法
    // ========================================================================
    
    /**
     * 获取 Entity 的世界 ID
     * @return worldId，失败返回 -1
     */
    public static int getWorldIdForEntity(Entity entity) {
        Level level = entity.level();
        if (level == null || level.isClientSide()) return -1;
        if (!(level instanceof ServerLevel serverLevel)) return -1;
        return CrustWorldManager.getWorldId(serverLevel);
    }
    
    /**
     * 获取 Entity 位置对应的 ChunkColumn 指针
     * @return columnPtr，失败返回 null
     */
    public static MemorySegment getColumnPtrForEntity(Entity entity) {
        Level level = entity.level();
        if (level == null || level.isClientSide()) return null;
        if (!(level instanceof ServerLevel serverLevel)) return null;
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) return null;
        
        int chunkX = SectionPos.blockToSectionCoord(entity.getX());
        int chunkZ = SectionPos.blockToSectionCoord(entity.getZ());
        
        return CrustChunk.getOrCreateColumnSegment(worldId, chunkX, chunkZ);
    }
    
    // ========================================================================
    // Entity 生命周期管理
    // ========================================================================
    
    /**
     * Entity 添加到世界时调用
     * 注册到 C++ EntityRegistry
     * 
     * @param entity Java Entity 对象
     * @return C++ handle，失败返回 INVALID_HANDLE
     */
    public static int onEntityAddedToLevel(Entity entity) {
        Level level = entity.level();
        if (level == null || level.isClientSide()) return CrustEntity.INVALID_HANDLE;
        if (NativeLoader.isNotInitialized()) return CrustEntity.INVALID_HANDLE;
        if (!(level instanceof ServerLevel serverLevel)) return CrustEntity.INVALID_HANDLE;
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) return CrustEntity.INVALID_HANDLE;
        
        // 计算 Section 坐标（使用原版方法确保负坐标正确）
        int sx = SectionPos.blockToSectionCoord(entity.getX());
        int sectionY = SectionPos.blockToSectionCoord(entity.getY());
        int sz = SectionPos.blockToSectionCoord(entity.getZ());
        
        // 获取 Column 指针
        MemorySegment columnPtr = CrustChunk.getOrCreateColumnSegment(worldId, sx, sz);
        if (columnPtr == null) return CrustEntity.INVALID_HANDLE;
        
        // 获取 UUID
        UUID uuid = entity.getUUID();
        long uuidHigh = uuid.getMostSignificantBits();
        long uuidLow = uuid.getLeastSignificantBits();
        
        // 获取类型 ID
        int typeId = BuiltInRegistries.ENTITY_TYPE.getId(entity.getType());
        
        // 调用 C++ API 注册（暂不传 NBT，存档时再序列化）
        int handle = CrustEntity.addEntityEx(
            columnPtr, sectionY,
            uuidHigh, uuidLow, typeId,
            null, 0
        );
        
        if (handle != CrustEntity.INVALID_HANDLE) {
            // 如果 Entity 有容器，绑定容器
            if (entity instanceof Container container) {
                bindContainer(entity, handle, container);
            }
        }
        
        return handle;
    }
    
    /**
     * Entity 移除时调用（使用缓存的坐标）
     * 从 C++ EntityRegistry 注销
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标（sx=chunkX, sz=chunkZ）
     * @param handle C++ handle
     */
    public static void onEntityRemoved(int worldId, int sx, int sy, int sz, int handle) {
        if (handle == CrustEntity.INVALID_HANDLE) return;
        if (NativeLoader.isNotInitialized()) return;
        if (worldId < 0) return;
        
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, sx, sz);
        if (columnPtr == null) return;
        
        try {
            CrustEntity.removeEntityByHandle(columnPtr, sy, handle);
        } catch (Throwable e) {
            LOGGER.error("[Crust] Error removing entity: {}", e.getMessage());
        }
    }
    
    /**
     * Entity Section 转移时调用
     * 调用 C++ moveEntityByHandle
     * 
     * @param worldId 世界 ID
     * @param fromSx, fromSy, fromSz 源 Section 坐标
     * @param toSx, toSy, toSz 目标 Section 坐标
     * @param handle C++ handle
     * @return 成功返回 true
     */
    public static boolean onEntitySectionChanged(int worldId,
                                                  int fromSx, int fromSy, int fromSz,
                                                  int toSx, int toSy, int toSz,
                                                  int handle) {
        if (handle == CrustEntity.INVALID_HANDLE) return false;
        if (NativeLoader.isNotInitialized()) return false;
        if (worldId < 0) return false;
        
        // 相同 Section 无需移动
        if (fromSx == toSx && fromSy == toSy && fromSz == toSz) return true;
        
        // 获取源和目标 Column 指针
        MemorySegment fromColumnPtr = CrustChunk.getColumnSegment(worldId, fromSx, fromSz);
        MemorySegment toColumnPtr = CrustChunk.getOrCreateColumnSegment(worldId, toSx, toSz);
        
        if (fromColumnPtr == null || toColumnPtr == null) return false;
        
        try {
            return CrustEntity.moveEntityByHandle(
                fromColumnPtr, fromSy, toColumnPtr, toSy, handle);
        } catch (Throwable e) {
            LOGGER.error("[Crust] Error moving entity: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 容器绑定
    // ========================================================================
    
    /**
     * 绑定 Entity 容器到 C++
     * 
     * @param entity 带容器的 Entity
     * @param handle C++ Entity handle
     * @param container Java Container
     */
    private static void bindContainer(Entity entity, int handle, Container container) {
        if (container.getContainerSize() <= 0) return;
        
        // 获取 Column 指针
        MemorySegment columnPtr = getColumnPtrForEntity(entity);
        if (columnPtr == null) return;
        
        // 检查是否已有容器代理
        if (entity instanceof CrustContainerAccess access) {
            CrustContainerProxy existingProxy = access.ba_crust$getContainerProxy();
            if (existingProxy != null) {
                // 已有代理，直接绑定 pageId 到 handle
                CrustEntity.setContainerByHandle(columnPtr, handle, existingProxy.getPageId());
                return;
            }
        }
        
        // 创建新的容器代理
        int worldId = getWorldIdForEntity(entity);
        if (worldId < 0) return;
        
        int ownerId = entity.getUUID().hashCode();
        CrustContainerProxy proxy = CrustContainerProxy.create(worldId, container.getContainerSize(), ownerId);
        if (proxy == null) {
            LOGGER.warn("[Crust] Failed to create container proxy for Entity {}", entity.getUUID());
            return;
        }
        
        // 同步现有物品到 C++
        for (int i = 0; i < container.getContainerSize(); i++) {
            ItemStack stack = container.getItem(i);
            if (!stack.isEmpty()) {
                proxy.set(i, stack);
            }
        }
        
        // 绑定 pageId 到 Entity handle
        CrustEntity.setContainerByHandle(columnPtr, handle, proxy.getPageId());
        
        // 设置代理到 Entity
        if (entity instanceof CrustContainerAccess access) {
            access.ba_crust$setContainerProxy(proxy);
        }
    }
    
    /**
     * 通过 handle 设置 Entity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static boolean setContainerByHandle(MemorySegment columnPtr, int handle, int containerPageId) {
        if (handle == CrustEntity.INVALID_HANDLE) return false;
        return CrustEntity.setContainerByHandle(columnPtr, handle, containerPageId);
    }
    
    /**
     * 通过 handle 获取 Entity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static int getContainerByHandle(MemorySegment columnPtr, int handle) {
        if (handle == CrustEntity.INVALID_HANDLE) return CrustEntity.INVALID_CONTAINER;
        return CrustEntity.getContainerByHandle(columnPtr, handle);
    }
}
