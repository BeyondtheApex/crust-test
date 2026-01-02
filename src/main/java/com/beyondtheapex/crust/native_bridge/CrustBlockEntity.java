package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - BlockEntity API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustBlockEntity {
    /**
     * 获取 Section 内的 BlockEntity 数量
     */
    public static int getBlockEntityCount(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getBlockEntityCount(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockEntityCount failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 分配暂存区供直接写入 NBT
     * @return 可写的 MemorySegment，失败返回 null
     */
    public static MemorySegment allocBlockEntityScratchpad(int worldId, int sx, int sy, int sz, int size) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_allocBlockEntityScratchpad(worldId, sx, sy, sz, size);
            if (ptr.address() == 0) return null;
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] allocBlockEntityScratchpad failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 提交暂存区为 BlockEntity
     */
    public static boolean commitBlockEntity(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ, int actualSize) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_commitBlockEntity(worldId, sx, sy, sz, localX, localY, localZ, actualSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] commitBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 直接设置 BlockEntity NBT 数据
     */
    public static boolean setBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ,
                                             MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setBlockEntityNbt(worldId, sx, sy, sz, 
                localX, localY, localZ, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockEntityNbt failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 获取 BlockEntity NBT 数据
     * @return NBT 数据的 MemorySegment，不存在返回 null
     */
    public static MemorySegment getBlockEntityNbt(int worldId, int sx, int sy, int sz,
                                                   int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized()) return null;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment sizePtr = tempArena.allocate(ValueLayout.JAVA_INT);
            MemorySegment ptr = CrustNative.crust_getBlockEntityNbt(
                worldId, sx, sy, sz, localX, localY, localZ, sizePtr);
            if (ptr.address() == 0) return null;
            int size = sizePtr.get(ValueLayout.JAVA_INT, 0);
            return ptr.reinterpret(size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockEntityNbt failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 移除 BlockEntity
     */
    public static boolean removeBlockEntity(int worldId, int sx, int sy, int sz,
                                             int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_removeBlockEntity(worldId, sx, sy, sz, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 检查是否存在 BlockEntity
     */
    public static boolean hasBlockEntity(int worldId, int sx, int sy, int sz,
                                          int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_hasBlockEntity(worldId, sx, sy, sz, localX, localY, localZ);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasBlockEntity failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 放弃暂存区
     */
    public static void discardBlockEntityScratchpad(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_discardBlockEntityScratchpad(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] discardBlockEntityScratchpad failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // 容器关联 API
    // ========================================================================
    
    /** 无效容器页 ID */
    public static final int INVALID_CONTAINER = 0xFFFFFFFF;
    
    /**
     * 设置 BlockEntity 的容器
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param localX, localY, localZ 本地坐标 (0-15)
     * @param containerPageId 容器页 ID
     * @return 成功返回 true
     */
    public static boolean setContainer(int worldId, int sx, int sy, int sz,
                                        int localX, int localY, int localZ,
                                        int containerPageId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setBlockEntityContainer(
                worldId, sx, sy, sz, localX, localY, localZ, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockEntityContainer failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 获取 BlockEntity 的容器
     * 
     * @return 容器页 ID，无容器返回 INVALID_CONTAINER
     */
    public static int getContainer(int worldId, int sx, int sy, int sz,
                                    int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized()) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getBlockEntityContainer(
                worldId, sx, sy, sz, localX, localY, localZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockEntityContainer failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
    
    // ========================================================================
    // Handle-based API (基于 Section)
    // ========================================================================
    
    /** 无效 Handle */
    public static final int INVALID_HANDLE = 0xFFFFFFFF;
    
    /**
     * 设置 BlockEntity 并返回 handle（扩展版本）
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param localX, localY, localZ 本地坐标 (0-15)
     * @param nbtData NBT 二进制数据（可为 null）
     * @param nbtSize NBT 数据大小
     * @return 成功返回 handle，失败返回 INVALID_HANDLE
     */
    public static int setBlockEntityEx(int worldId, int sx, int sy, int sz,
                                        int localX, int localY, int localZ,
                                        MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return INVALID_HANDLE;
        try {
            return CrustNative.crust_setBlockEntityEx(
                worldId, sx, sy, sz, localX, localY, localZ,
                nbtData != null ? nbtData : MemorySegment.NULL, nbtSize);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockEntityEx failed: {}", e.getMessage());
            return INVALID_HANDLE;
        }
    }
    
    /**
     * 通过 handle 移除 BlockEntity
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param handle BlockEntity handle
     * @return 成功返回 true
     */
    public static boolean removeBlockEntityByHandle(int worldId, int sx, int sy, int sz, int handle) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_removeBlockEntityByHandle(worldId, sx, sy, sz, handle);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] removeBlockEntityByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 设置 BlockEntity 容器
     */
    public static boolean setContainerByHandle(int handle, int containerPageId) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_setBlockEntityContainerByHandle(handle, containerPageId);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setContainerByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 更新 BlockEntity NBT 数据
     * 
     * @param worldId 世界 ID
     * @param sx, sy, sz Section 坐标
     * @param handle BlockEntity handle
     * @param nbtData NBT 二进制数据
     * @param nbtSize NBT 数据大小
     * @return 成功返回 true
     */
    public static boolean updateNbtByHandle(int worldId, int sx, int sy, int sz,
                                             int handle, MemorySegment nbtData, int nbtSize) {
        if (NativeLoader.isNotInitialized()) return false;
        if (handle == INVALID_HANDLE) return false;
        try {
            int result = CrustNative.crust_updateBlockEntityByHandle(
                worldId, sx, sy, sz, handle, nbtData, nbtSize);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateNbtByHandle failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 handle 获取 BlockEntity 容器
     */
    public static int getContainerByHandle(int handle) {
        if (NativeLoader.isNotInitialized()) return INVALID_CONTAINER;
        if (handle == INVALID_HANDLE) return INVALID_CONTAINER;
        try {
            return CrustNative.crust_getBlockEntityContainerByHandle(handle);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getContainerByHandle failed: {}", e.getMessage());
            return INVALID_CONTAINER;
        }
    }
}
