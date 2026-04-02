package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustBlockEntity;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.mc.native_bridge.CrustContainerProxy;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.core.BlockPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.Container;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;

import java.lang.foreign.MemorySegment;

/**
 * BlockEntityCore - BlockEntity 生命周期管理的核心业务逻辑 (Column-based)
 * 
 * 处理：
 * 1. BlockEntity 设置到世界 → 注册到 C++ BlockEntityRegistry
 * 2. BlockEntity 移除 → 从 C++ BlockEntityRegistry 注销
 * 3. Container 绑定 → 调用 setContainerByHandle
 * 
 * 注意：BlockEntity 不会移动（位置固定），所以没有 Section 转移逻辑。
 * 
 * Mixin 只负责事件拦截，业务逻辑全部委托给此类。
 */
public class BlockEntityCore {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(BlockEntityCore.class);

    
    // ========================================================================
    // 工具方法
    // ========================================================================
    
    /**
     * 获取 BlockEntity 的世界 ID
     * @return worldId，失败返回 -1
     */
    public static int getWorldIdForBlockEntity(BlockEntity blockEntity) {
        Level level = blockEntity.getLevel();
        if (level == null || level.isClientSide()) return -1;
        if (!(level instanceof ServerLevel serverLevel)) return -1;
        return CrustWorldManager.getWorldId(serverLevel);
    }
    
    /**
     * 获取 BlockEntity 位置对应的 ChunkColumn 指针
     * @return columnPtr，失败返回 null
     */
    public static MemorySegment getColumnPtrForBlockEntity(BlockEntity blockEntity) {
        Level level = blockEntity.getLevel();
        if (level == null || level.isClientSide()) return null;
        if (!(level instanceof ServerLevel serverLevel)) return null;
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) return null;
        
        BlockPos pos = blockEntity.getBlockPos();
        if (pos == null) return null;
        
        int chunkX = pos.getX() >> 4;
        int chunkZ = pos.getZ() >> 4;
        
        return CrustChunk.getOrCreateColumnSegment(worldId, chunkX, chunkZ);
    }
    
    // ========================================================================
    // BlockEntity 生命周期管理
    // ========================================================================
    
    /**
     * BlockEntity 设置到世界时调用
     * 注册到 C++ BlockEntityRegistry
     * 
     * @param blockEntity Java BlockEntity 对象
     * @param level Level 对象
     * @return C++ handle，失败返回 INVALID_HANDLE
     */
    public static int onBlockEntitySetLevel(BlockEntity blockEntity, Level level) {
        if (level == null || level.isClientSide()) return CrustBlockEntity.INVALID_HANDLE;
        if (NativeLoader.isNotInitialized()) return CrustBlockEntity.INVALID_HANDLE;
        if (!(level instanceof ServerLevel serverLevel)) return CrustBlockEntity.INVALID_HANDLE;
        
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) return CrustBlockEntity.INVALID_HANDLE;
        
        BlockPos pos = blockEntity.getBlockPos();
        if (pos == null) return CrustBlockEntity.INVALID_HANDLE;
        
        // 获取 Column 指针
        int chunkX = pos.getX() >> 4;
        int chunkZ = pos.getZ() >> 4;
        MemorySegment columnPtr = CrustChunk.getOrCreateColumnSegment(worldId, chunkX, chunkZ);
        if (columnPtr == null) return CrustBlockEntity.INVALID_HANDLE;
        
        // 计算 Section Y 和本地坐标
        int sectionY = pos.getY() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        // 调用 C++ API 注册（暂不传 NBT，存档时再序列化）
        int handle = CrustBlockEntity.setBlockEntityEx(
            columnPtr, sectionY, localX, localY, localZ,
            null, 0
        );
        
        if (handle != CrustBlockEntity.INVALID_HANDLE) {
            // 如果 BlockEntity 有容器，绑定容器
            if (blockEntity instanceof Container container) {
                bindContainer(blockEntity, handle, container);
            }
        }
        
        return handle;
    }
    
    /**
     * BlockEntity 移除时调用
     * 从 C++ BlockEntityRegistry 注销
     * 
     * @param blockEntity BlockEntity 对象
     * @param handle C++ handle
     */
    public static void onBlockEntityRemoved(BlockEntity blockEntity, int handle) {
        if (handle == CrustBlockEntity.INVALID_HANDLE) return;
        if (NativeLoader.isNotInitialized()) return;
        
        MemorySegment columnPtr = getColumnPtrForBlockEntity(blockEntity);
        if (columnPtr == null) return;
        
        BlockPos pos = blockEntity.getBlockPos();
        int sectionY = pos.getY() >> 4;
        
        try {
            CrustBlockEntity.removeBlockEntityByHandle(columnPtr, sectionY, handle);
        } catch (Throwable e) {
            LOGGER.error("[Crust] Error removing BlockEntity: {}", e.getMessage());
        }
    }
    
    /**
     * BlockEntity 移除时调用（使用缓存的坐标）
     * 当 BlockEntity 已经从世界移除时使用
     */
    public static void onBlockEntityRemovedCached(int worldId, int sectionX, int sectionY, int sectionZ, int handle) {
        if (handle == CrustBlockEntity.INVALID_HANDLE) return;
        if (NativeLoader.isNotInitialized()) return;
        if (worldId < 0) return;
        
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, sectionX, sectionZ);
        if (columnPtr == null) return;
        
        try {
            CrustBlockEntity.removeBlockEntityByHandle(columnPtr, sectionY, handle);
        } catch (Throwable e) {
            LOGGER.error("[Crust] Error removing BlockEntity: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 容器绑定
    // ========================================================================
    
    /**
     * 绑定 BlockEntity 容器到 C++
     * 
     * 注意：BlockEntity 容器由 BaseContainerBlockEntityMixin 单独处理，
     * 这里只负责将现有 proxy 的 pageId 绑定到 handle。
     * 
     * @param blockEntity BlockEntity 对象
     * @param handle C++ BlockEntity handle
     * @param container Java Container
     */
    private static void bindContainer(BlockEntity blockEntity, int handle, Container container) {
        if (container.getContainerSize() <= 0) return;
        
        // 获取 Column 指针
        MemorySegment columnPtr = getColumnPtrForBlockEntity(blockEntity);
        if (columnPtr == null) return;
        
        // 检查是否已有容器代理（由 BaseContainerBlockEntityMixin 创建）
        if (blockEntity instanceof CrustContainerAccess access) {
            CrustContainerProxy existingProxy = access.ba_crust$getContainerProxy();
            if (existingProxy != null) {
                // 已有代理，绑定 pageId 到 handle
                CrustBlockEntity.setContainerByHandle(columnPtr, handle, existingProxy.getPageId());
                return;
            }
        }
        
        // 如果没有代理，创建新的
        int worldId = getWorldIdForBlockEntity(blockEntity);
        if (worldId < 0) return;
        
        BlockPos pos = blockEntity.getBlockPos();
        int ownerId = pos != null ? pos.hashCode() : 0;
        CrustContainerProxy proxy = CrustContainerProxy.create(worldId, container.getContainerSize(), ownerId);
        if (proxy == null) {
            LOGGER.warn("[Crust] Failed to create container proxy for BlockEntity at {}", pos);
            return;
        }
        
        // 同步现有物品到 C++
        for (int i = 0; i < container.getContainerSize(); i++) {
            ItemStack stack = container.getItem(i);
            if (!stack.isEmpty()) {
                proxy.set(i, stack);
            }
        }
        
        // 绑定 pageId 到 BlockEntity handle
        CrustBlockEntity.setContainerByHandle(columnPtr, handle, proxy.getPageId());
        
        // 设置代理到 BlockEntity
        if (blockEntity instanceof CrustContainerAccess access) {
            access.ba_crust$setContainerProxy(proxy);
        }
    }
    
    /**
     * 通过 handle 设置 BlockEntity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static boolean setContainerByHandle(MemorySegment columnPtr, int handle, int containerPageId) {
        if (handle == CrustBlockEntity.INVALID_HANDLE) return false;
        return CrustBlockEntity.setContainerByHandle(columnPtr, handle, containerPageId);
    }
    
    /**
     * 通过 handle 获取 BlockEntity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static int getContainerByHandle(MemorySegment columnPtr, int handle) {
        if (handle == CrustBlockEntity.INVALID_HANDLE) return CrustBlockEntity.INVALID_CONTAINER;
        return CrustBlockEntity.getContainerByHandle(columnPtr, handle);
    }
}
