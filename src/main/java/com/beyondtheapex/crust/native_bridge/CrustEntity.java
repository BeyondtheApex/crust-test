package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;
import java.util.UUID;

/**
 * Crust Native Bridge - Entity API
 * 
 * 提供实体存储的完整操作
 * 包括 CRUD、NBT、容器关联和物理属性
 */
@SuppressWarnings("preview")
public class CrustEntity {
    
    /** 无效容器页 ID */
    public static final int INVALID_CONTAINER = 0xFFFFFFFF;
    
    // ========================================================================
    // 基本 CRUD
    // ========================================================================
    
    /**
     * 获取 Section 内的实体数量
     */
    public static int getCount(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getEntityCount(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 添加实体
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param uuid 实体 UUID
     * @param typeId 实体类型 ID
     * @param nbtData NBT 二进制数据
     * @return 成功返回 true
     */
    public static boolean addEntity(int worldId, int sx, int sy, int sz,
                                     UUID uuid, int typeId,
                                     MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_addEntity(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                (byte) typeId, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] addEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 更新实体 NBT
     */
    public static boolean updateEntity(int worldId, int sx, int sy, int sz,
                                        UUID uuid, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_updateEntity(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 移除实体
     */
    public static boolean removeEntity(int worldId, int sx, int sy, int sz, UUID uuid) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_removeEntity(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查实体是否存在
     */
    public static boolean hasEntity(int worldId, int sx, int sy, int sz, UUID uuid) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_hasEntity(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取实体 NBT 数据
     * @return NBT MemorySegment，不存在返回 null
     */
    public static MemorySegment getEntityNbt(int worldId, int sx, int sy, int sz, UUID uuid) {
        if (NativeLoader.isNotInitialized()) return null;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outSize = arena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getEntityNbt(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                outSize);
            if (ptr.address() == 0) return null;
            int size = outSize.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getEntityNbt failed: {}", e.getMessage());
            return null;
        }
    }
    
    // ========================================================================
    // 容器关联
    // ========================================================================
    
    /**
     * 设置实体的容器
     */
    public static boolean setContainer(int worldId, int sx, int sy, int sz,
                                        UUID uuid, int containerPageId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityContainer(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                containerPageId);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityContainer failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取实体的容器
     * @return 容器页 ID，无容器返回 INVALID_CONTAINER
     */
    public static int getContainer(int worldId, int sx, int sy, int sz, UUID uuid) {
        if (NativeLoader.isNotInitialized()) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getEntityContainer(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getEntityContainer failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
    
    // ========================================================================
    // 物理属性
    // ========================================================================
    
    /**
     * 设置实体位置 (相对于 Section 原点)
     */
    public static boolean setPosition(int worldId, int sx, int sy, int sz,
                                       UUID uuid, float x, float y, float z) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityPosition(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                x, y, z);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityPosition failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置实体速度
     */
    public static boolean setMotion(int worldId, int sx, int sy, int sz,
                                     UUID uuid, float mx, float my, float mz) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityMotion(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                mx, my, mz);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityMotion failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置实体生命值
     */
    public static boolean setHealth(int worldId, int sx, int sy, int sz,
                                     UUID uuid, float health) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityHealth(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                health);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityHealth failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置实体状态
     * @param onGround 是否在地面
     * @param fallFlying 是否鞘翅飞行
     * @param fire 燃烧时间 (tick)
     */
    public static boolean setState(int worldId, int sx, int sy, int sz,
                                    UUID uuid, boolean onGround, boolean fallFlying, short fire) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityState(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                (byte) (onGround ? 1 : 0), (byte) (fallFlying ? 1 : 0), fire);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityState failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置实体碰撞箱
     * @param width 宽度 (×0.05m)
     * @param height 高度 (×0.05m)
     */
    public static boolean setBoundingBox(int worldId, int sx, int sy, int sz,
                                          UUID uuid, int width, int height) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityBoundingBox(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                (byte) width, (byte) height);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityBoundingBox failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置实体标志位
     */
    public static boolean setFlags(int worldId, int sx, int sy, int sz,
                                    UUID uuid, int flags, int flags2) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setEntityFlags(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                (byte) flags, (byte) flags2);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setEntityFlags failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // Scratchpad API (零拷贝写入)
    // ========================================================================
    
    /**
     * 分配暂存区
     * @return 可写 MemorySegment，失败返回 null
     */
    public static MemorySegment allocScratchpad(int worldId, int sx, int sy, int sz, int size) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_allocEntityScratchpad(worldId, sx, sy, sz, size);
            if (ptr.address() == 0) return null;
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] allocEntityScratchpad failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 提交暂存区为实体
     */
    public static boolean commitEntity(int worldId, int sx, int sy, int sz,
                                        UUID uuid, int typeId, int actualSize) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_commitEntity(
                worldId, sx, sy, sz,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits(),
                (byte) typeId, actualSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] commitEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 放弃暂存区
     */
    public static void discardScratchpad(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_discardEntityScratchpad(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] discardEntityScratchpad failed: {}", e.getMessage());
        }
    }
    
    /**
     * 清空 Section 的所有实体
     */
    public static void clearAll(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_clearEntities(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] clearEntities failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // Chunk 级别操作
    // ========================================================================
    
    /**
     * 获取 Chunk 内实体总数
     */
    public static int getChunkEntityCount(int worldId, int cx, int cz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getChunkEntityCount(worldId, cx, cz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getChunkEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    // ========================================================================
    // Handle-based API (基于 Section)
    // ========================================================================
    
    /** 无效 Handle */
    public static final int INVALID_HANDLE = 0xFFFFFFFF;
    
    /**
     * 添加实体并返回 handle（扩展版本）
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param uuidHigh UUID 高 64 位
     * @param uuidLow UUID 低 64 位
     * @param typeId 实体类型 ID
     * @param nbtData NBT 二进制数据（可为 null）
     * @param nbtSize NBT 数据大小
     * @return 成功返回 handle，失败返回 INVALID_HANDLE
     */
    public static int addEntityEx(int worldId, int sx, int sy, int sz,
                                   long uuidHigh, long uuidLow, int typeId,
                                   MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return INVALID_HANDLE;
        try {
            return CrustNative.crust_addEntityEx(
                worldId, sx, sy, sz,
                uuidHigh, uuidLow, (byte) typeId,
                nbtData != null ? nbtData : MemorySegment.NULL, nbtSize);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] addEntityEx failed: {}", e.getMessage());
            return INVALID_HANDLE;
        }
    }
    
    /**
     * 通过 handle 移除实体
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param handle 实体 handle
     * @return 成功返回 true
     */
    public static boolean removeEntityByHandle(int worldId, int sx, int sy, int sz, int handle) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_removeEntityByHandle(worldId, sx, sy, sz, handle);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 移动实体到另一个 Section
     * 
     * @param worldId 世界 ID
     * @param fromSx, fromSy, fromSz 源 Section 坐标
     * @param toSx, toSy, toSz 目标 Section 坐标
     * @param handle 实体 handle
     * @return 成功返回 true
     */
    public static boolean moveEntityByHandle(int worldId,
                                              int fromSx, int fromSy, int fromSz,
                                              int toSx, int toSy, int toSz,
                                              int handle) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_moveEntityByHandle(
                worldId, fromSx, fromSy, fromSz, toSx, toSy, toSz, handle);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] moveEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 设置实体容器
     */
    public static boolean setContainerByHandle(int handle, int containerPageId) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_setEntityContainerByHandle(handle, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setContainerByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 更新实体 NBT 数据
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param handle 实体 handle
     * @param nbtData NBT 二进制数据
     * @param nbtSize NBT 数据大小
     * @return 成功返回 true
     */
    public static boolean updateNbtByHandle(int worldId, int sx, int sy, int sz,
                                             int handle, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_updateEntityByHandle(
                worldId, sx, sy, sz, handle, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateNbtByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 获取实体容器
     */
    public static int getContainerByHandle(int handle) {
        if (NativeLoader.isNotInitialized()) return INVALID_CONTAINER;
        if (handle == INVALID_HANDLE) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getEntityContainerByHandle(handle);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getContainerByHandle failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
}
