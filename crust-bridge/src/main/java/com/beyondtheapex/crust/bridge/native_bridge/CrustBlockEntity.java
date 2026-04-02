package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - BlockEntity API (Column-based)
 * 
 * 所有 API 使用 columnPtr (MemorySegment) + sectionY 代替 worldId + sx,sy,sz
 */
@SuppressWarnings("preview")
public class CrustBlockEntity {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustBlockEntity.class);

    
    /** 无效容器页 ID */
    public static final int INVALID_CONTAINER = 0xFFFFFFFF;
    
    /** 无效 Handle */
    public static final int INVALID_HANDLE = 0xFFFFFFFF;
    
    /**
     * 获取 Section 内的 BlockEntity 数量
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static int getBlockEntityCount(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return 0;
        try {
            return CrustNative.crust_getBlockEntityCount(columnPtr, sectionY);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getBlockEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 分配暂存区供直接写入 NBT
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 可写的 MemorySegment，失败返回 null
     */
    public static MemorySegment allocBlockEntityScratchpad(MemorySegment columnPtr, int sectionY, int size) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return null;
        try {
            MemorySegment ptr = CrustNative.crust_allocBlockEntityScratchpad(columnPtr, sectionY, size);
            if (ptr.address() == 0) return null;
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            LOGGER.error("[Crust] allocBlockEntityScratchpad failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 提交暂存区为 BlockEntity
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean commitBlockEntity(MemorySegment columnPtr, int sectionY,
                                             int localX, int localY, int localZ, int actualSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_commitBlockEntity(columnPtr, sectionY, localX, localY, localZ, actualSize);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] commitBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 直接设置 BlockEntity NBT 数据
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean setBlockEntityNbt(MemorySegment columnPtr, int sectionY,
                                             int localX, int localY, int localZ,
                                             MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setBlockEntityNbt(columnPtr, sectionY, 
                localX, localY, localZ, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockEntityNbt failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 获取 BlockEntity NBT 数据
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return NBT 数据的 MemorySegment，不存在返回 null
     */
    public static MemorySegment getBlockEntityNbt(MemorySegment columnPtr, int sectionY,
                                                   int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return null;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment sizePtr = tempArena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getBlockEntityNbt(
                columnPtr, sectionY, localX, localY, localZ, sizePtr);
            if (ptr.address() == 0) return null;
            int size = sizePtr.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getBlockEntityNbt failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 移除 BlockEntity
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean removeBlockEntity(MemorySegment columnPtr, int sectionY,
                                             int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_removeBlockEntity(columnPtr, sectionY, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] removeBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 检查是否存在 BlockEntity
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean hasBlockEntity(MemorySegment columnPtr, int sectionY,
                                          int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_hasBlockEntity(columnPtr, sectionY, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] hasBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 放弃暂存区
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static void discardBlockEntityScratchpad(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return;
        try {
            CrustNative.crust_discardBlockEntityScratchpad(columnPtr, sectionY);
        } catch (Throwable e) {
            LOGGER.error("[Crust] discardBlockEntityScratchpad failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 容器关联 API
    // ========================================================================
    
    /**
     * 设置 BlockEntity 的容器
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param localX, localY, localZ 本地坐标 (0-15)
     * @param containerPageId 容器页 ID
     * @return 成功返回 true
     */
    public static boolean setContainer(MemorySegment columnPtr, int sectionY,
                                        int localX, int localY, int localZ,
                                        int containerPageId) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        try {
            int result = CrustNative.crust_setBlockEntityContainer(
                columnPtr, sectionY, localX, localY, localZ, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockEntityContainer failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取 BlockEntity 的容器
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 容器页 ID，无容器返回 INVALID_CONTAINER
     */
    public static int getContainer(MemorySegment columnPtr, int sectionY,
                                    int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getBlockEntityContainer(
                columnPtr, sectionY, localX, localY, localZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getBlockEntityContainer failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
    
    // ========================================================================
    // Handle-based API
    // ========================================================================
    
    /**
     * 设置 BlockEntity 并返回 handle（扩展版本）
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @return 成功返回 handle，失败返回 INVALID_HANDLE
     */
    public static int setBlockEntityEx(MemorySegment columnPtr, int sectionY,
                                        int localX, int localY, int localZ,
                                        MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_HANDLE;
        try {
            return CrustNative.crust_setBlockEntityEx(
                columnPtr, sectionY, localX, localY, localZ,
                nbtData != null ? nbtData : MemorySegment.NULL, nbtSize);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockEntityEx failed: {}", e.getMessage());
            return INVALID_HANDLE;
        }
    }
    
    /**
     * 通过 handle 移除 BlockEntity
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param handle BlockEntity handle
     * @return 成功返回 true
     */
    public static boolean removeBlockEntityByHandle(MemorySegment columnPtr, int sectionY, int handle) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_removeBlockEntityByHandle(columnPtr, sectionY, handle);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] removeBlockEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 设置 BlockEntity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static boolean setContainerByHandle(MemorySegment columnPtr, int handle, int containerPageId) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_setBlockEntityContainerByHandle(columnPtr, handle, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setContainerByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 更新 BlockEntity NBT 数据
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     */
    public static boolean updateNbtByHandle(MemorySegment columnPtr, int sectionY,
                                             int handle, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_updateBlockEntityByHandle(
                columnPtr, sectionY, handle, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] updateNbtByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 获取 BlockEntity 容器
     * @param columnPtr ChunkColumn 指针
     */
    public static int getContainerByHandle(MemorySegment columnPtr, int handle) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || columnPtr.address() == 0) return INVALID_CONTAINER;
        if (handle == INVALID_HANDLE) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getBlockEntityContainerByHandle(columnPtr, handle);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getContainerByHandle failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
}
