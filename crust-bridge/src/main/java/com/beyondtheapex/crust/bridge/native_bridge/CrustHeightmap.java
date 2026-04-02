package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 高度图系统 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustHeightmap {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustHeightmap.class);

    
    // 高度图类型常量 (从 generated/CrustNative 导出)
    public static final int HEIGHTMAP_WORLD_SURFACE = CrustNative.HEIGHTMAP_WORLD_SURFACE();
    public static final int HEIGHTMAP_MOTION_BLOCKING = CrustNative.HEIGHTMAP_MOTION_BLOCKING();
    public static final int HEIGHTMAP_OCEAN_FLOOR = CrustNative.HEIGHTMAP_OCEAN_FLOOR();
    public static final int HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES = CrustNative.HEIGHTMAP_MOTION_BLOCKING_NO_LEAVES();
    
    /**
     * 获取指定位置的高度
     * @param worldId 世界 ID
     * @param x 世界 X 坐标
     * @param z 世界 Z 坐标
     * @param type 高度图类型
     * @return 第一个不透明方块上方的 Y 坐标
     */
    public static int getHeight(int worldId, int x, int z, int type) {
        if (NativeLoader.isNotInitialized()) return -64;
        try {
            return CrustNative.crust_getHeight(worldId, x, z, type);
        } catch (Throwable e) {
            return -64;
        }
    }
    
    public static int getHeight(int worldId, int x, int z) {
        return getHeight(worldId, x, z, HEIGHTMAP_WORLD_SURFACE);
    }

    /**
     * 获取区块单个类型高度图的内存指针
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @return 内存地址 (256 × int16_t = 512 字节)，不存在返回 0
     */
    public static long getHeightmapPtr(int worldId, int chunkX, int chunkZ, int type) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            MemorySegment segment = CrustNative.crust_getHeightmapPtr(worldId, chunkX, chunkZ, type);
            return segment.address();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取区块全部高度图数据的内存指针
     * 
     * 返回指向整个高度图数据区的指针，包含所有 4 种高度图类型。
     * 可用于直接内存访问，避免每次读取都调用 API。
     * 
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @return 内存地址 (1024 × int16_t = 2048 字节)，不存在返回 0
     * 
     * 内存布局 (使用 CrustMemory.HEIGHTMAP_* 常量):
     *   [0x000-0x1FF] WORLD_SURFACE (256 × int16_t)
     *   [0x200-0x3FF] MOTION_BLOCKING (256 × int16_t)
     *   [0x400-0x5FF] OCEAN_FLOOR (256 × int16_t)
     *   [0x600-0x7FF] MOTION_BLOCKING_NO_LEAVES (256 × int16_t)
     * 
     * @see CrustMemory#fromHeightmapAddress(long) 创建可直接访问的 MemorySegment
     */
    public static long getHeightmapDataPtr(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            MemorySegment segment = CrustNative.crust_getHeightmapDataPtr(worldId, chunkX, chunkZ);
            return segment.address();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 更新单点高度 (setBlock 时由底层自动调用)
     */
    public static void updateHeight(int worldId, int x, int y, int z, short blockId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_updateHeight(worldId, x, y, z, blockId);
        } catch (Throwable e) {
            // ignore
        }
    }

    /**
     * 重新计算区块的所有高度图
     * 生成/装饰完成后调用
     */
    public static void recalculateHeightmap(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_recalculateHeightmap(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] recalculateHeightmap failed: {}", e.getMessage());
        }
    }

    /**
     * 设置区块高度图原始数据 (从存档加载)
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @param data 高度值数组 (256 个 short)
     */
    public static void setHeightmapData(int worldId, int chunkX, int chunkZ, int type, short[] data) {
        if (NativeLoader.isNotInitialized() || data == null || data.length != 256) return;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 256);
            for (int i = 0; i < 256; i++) {
                FFMCompat.setShortAt(dataSegment, i, data[i]);
            }
            CrustNative.crust_setHeightmapData(worldId, chunkX, chunkZ, type, dataSegment);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setHeightmapData failed: {}", e.getMessage());
        }
    }

    /**
     * 获取区块高度图原始数据 (保存存档)
     * @param worldId 世界 ID
     * @param chunkX 区块 X
     * @param chunkZ 区块 Z
     * @param type 高度图类型
     * @param outData 输出数组 (256 个 short)
     * @return 是否成功
     */
    public static boolean getHeightmapData(int worldId, int chunkX, int chunkZ, int type, short[] outData) {
        if (NativeLoader.isNotInitialized() || outData == null || outData.length != 256) return false;
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 256);
            int result = CrustNative.crust_getHeightmapData(worldId, chunkX, chunkZ, type, dataSegment);
            if (result == 0) return false;
            
            for (int i = 0; i < 256; i++) {
                outData[i] = FFMCompat.getShortAt(dataSegment, i);
            }
            return true;
        } catch (Throwable e) {
            LOGGER.error("[Crust] getHeightmapData failed: {}", e.getMessage());
            return false;
        }
    }
}
