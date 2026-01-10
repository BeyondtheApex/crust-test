package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;
import java.util.UUID;

/**
 * Crust Native Bridge - Entity API (Column-based)
 * 
 * 所有 API 使用 columnPtr (MemorySegment) + sectionY 代替 worldId + sx,sy,sz
 */
@SuppressWarnings("preview")
public class CrustEntity {
    
    /** 无效容器页 ID */
    public static final int INVALID_CONTAINER = 0xFFFFFFFF;
    
    /** 无效 Handle */
    public static final int INVALID_HANDLE = 0xFFFFFFFF;
    
    // ========================================================================
    // 基本 CRUD
    // ========================================================================
    
    /**
     * 获取 Section 内的实体数量
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static int getCount(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return 0;
        try {
            return CrustNative.crust_getEntityCount(columnPtr, sectionY);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 添加实体
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param uuid 实体 UUID
     * @param typeId 实体类型 ID
     * @param nbtData NBT 二进制数据
     * @return 成功返回 true
     */
    public static boolean addEntity(MemorySegment columnPtr, int sectionY,
                                     UUID uuid, int typeId,
                                     MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_addEntity(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean updateEntity(MemorySegment columnPtr, int sectionY,
                                        UUID uuid, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_updateEntity(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean removeEntity(MemorySegment columnPtr, int sectionY, UUID uuid) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_removeEntity(
                columnPtr, sectionY,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 检查实体是否存在
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean hasEntity(MemorySegment columnPtr, int sectionY, UUID uuid) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_hasEntity(
                columnPtr, sectionY,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取实体 NBT 数据
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return NBT MemorySegment，不存在返回 null
     */
    public static MemorySegment getEntityNbt(MemorySegment columnPtr, int sectionY, UUID uuid) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return null;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outSize = arena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getEntityNbt(
                columnPtr, sectionY,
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
    
    /**
     * 移动实体到另一个 Section
     * @param fromColumnPtr 源 ChunkColumn 指针
     * @param fromSectionY 源 Section Y
     * @param toColumnPtr 目标 ChunkColumn 指针
     * @param toSectionY 目标 Section Y
     */
    public static boolean moveEntity(MemorySegment fromColumnPtr, int fromSectionY,
                                      MemorySegment toColumnPtr, int toSectionY,
                                      UUID uuid) {
        if (NativeLoader.isNotInitialized()) return false;
        if (fromColumnPtr == null || fromColumnPtr.address() == 0) return false;
        if (toColumnPtr == null || toColumnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_moveEntity(
                fromColumnPtr, fromSectionY, toColumnPtr, toSectionY,
                uuid.getMostSignificantBits(), uuid.getLeastSignificantBits());
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] moveEntity failed: {}", e.getMessage());
            return false;
        }
    }
    
    // ========================================================================
    // 容器关联
    // ========================================================================
    
    /**
     * 设置实体的容器
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setContainer(MemorySegment columnPtr, int sectionY,
                                        UUID uuid, int containerPageId) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityContainer(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 容器页 ID，无容器返回 INVALID_CONTAINER
     */
    public static int getContainer(MemorySegment columnPtr, int sectionY, UUID uuid) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getEntityContainer(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setPosition(MemorySegment columnPtr, int sectionY,
                                       UUID uuid, float x, float y, float z) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityPosition(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setMotion(MemorySegment columnPtr, int sectionY,
                                     UUID uuid, float mx, float my, float mz) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityMotion(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setHealth(MemorySegment columnPtr, int sectionY,
                                     UUID uuid, float health) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityHealth(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setState(MemorySegment columnPtr, int sectionY,
                                    UUID uuid, boolean onGround, boolean fallFlying, short fire) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityState(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setBoundingBox(MemorySegment columnPtr, int sectionY,
                                          UUID uuid, int width, int height) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityBoundingBox(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setFlags(MemorySegment columnPtr, int sectionY,
                                    UUID uuid, int flags, int flags2) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setEntityFlags(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 可写 MemorySegment，失败返回 null
     */
    public static MemorySegment allocScratchpad(MemorySegment columnPtr, int sectionY, int size) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return null;
        try {
            MemorySegment ptr = CrustNative.crust_allocEntityScratchpad(columnPtr, sectionY, size);
            if (ptr.address() == 0) return null;
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] allocEntityScratchpad failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 提交暂存区为实体
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean commitEntity(MemorySegment columnPtr, int sectionY,
                                        UUID uuid, int typeId, int actualSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_commitEntity(
                columnPtr, sectionY,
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
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static void discardScratchpad(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return;
        try {
            CrustNative.crust_discardEntityScratchpad(columnPtr, sectionY);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] discardEntityScratchpad failed: {}", e.getMessage());
        }
    }
    
    /**
     * 清空 Section 的所有实体
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static void clearAll(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return;
        try {
            CrustNative.crust_clearEntities(columnPtr, sectionY);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] clearEntities failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // Chunk 级别操作
    // ========================================================================
    
    /**
     * 获取 Chunk 内实体总数
     * @param columnPtr ChunkColumn 指针
     */
    public static int getChunkEntityCount(MemorySegment columnPtr) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return 0;
        try {
            return CrustNative.crust_getChunkEntityCount(columnPtr);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getChunkEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    // ========================================================================
    // Handle-based API
    // ========================================================================
    
    /**
     * 添加实体并返回 handle（扩展版本）
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 成功返回 handle，失败返回 INVALID_HANDLE
     */
    public static int addEntityEx(MemorySegment columnPtr, int sectionY,
                                   long uuidHigh, long uuidLow, int typeId,
                                   MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_HANDLE;
        try {
            return CrustNative.crust_addEntityEx(
                columnPtr, sectionY,
                uuidHigh, uuidLow, (byte) typeId,
                nbtData != null ? nbtData : MemorySegment.NULL, nbtSize);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] addEntityEx failed: {}", e.getMessage());
            return INVALID_HANDLE;
        }
    }
    
    /**
     * 通过 handle 移除实体
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean removeEntityByHandle(MemorySegment columnPtr, int sectionY, int handle) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_removeEntityByHandle(columnPtr, sectionY, handle);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 移动实体到另一个 Section
     * @param fromColumnPtr 源 ChunkColumn 指针
     * @param fromSectionY 源 Section Y
     * @param toColumnPtr 目标 ChunkColumn 指针
     * @param toSectionY 目标 Section Y
     */
    public static boolean moveEntityByHandle(MemorySegment fromColumnPtr, int fromSectionY,
                                              MemorySegment toColumnPtr, int toSectionY,
                                              int handle) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        if (fromColumnPtr == null || fromColumnPtr.address() == 0) return false;
        if (toColumnPtr == null || toColumnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_moveEntityByHandle(
                fromColumnPtr, fromSectionY, toColumnPtr, toSectionY, handle);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] moveEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 设置实体容器
     * @param columnPtr ChunkColumn 指针
     */
    public static boolean setContainerByHandle(MemorySegment columnPtr, int handle, int containerPageId) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_setEntityContainerByHandle(columnPtr, handle, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setContainerByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 更新实体 NBT 数据
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean updateNbtByHandle(MemorySegment columnPtr, int sectionY,
                                             int handle, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_updateEntityByHandle(
                columnPtr, sectionY, handle, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateNbtByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 获取实体容器
     * @param columnPtr ChunkColumn 指针
     */
    public static int getContainerByHandle(MemorySegment columnPtr, int handle) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_CONTAINER;
        if (handle == INVALID_HANDLE) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getEntityContainerByHandle(columnPtr, handle);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getContainerByHandle failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
}
