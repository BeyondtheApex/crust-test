package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 生成器 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustGenerator {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustGenerator.class);

    /**
     * 设置超平坦生成器
     * @param worldId 世界 ID
     * @param layerBlockIds 每层的方块 ID（从下到上）
     * @param layerHeights 每层的厚度
     * @param baseY 生成起始 Y 坐标
     * @return 是否成功
     */
    public static boolean setFlatGenerator(int worldId, int[] layerBlockIds, int[] layerHeights, int baseY) {
        if (NativeLoader.isNotInitialized() || layerBlockIds == null || layerHeights == null) return false;
        if (layerBlockIds.length != layerHeights.length || layerBlockIds.length == 0) return false;
        
        try (Arena tempArena = Arena.ofConfined()) {
            int count = layerBlockIds.length;
            
            // 使用兼容层分配内存
            MemorySegment blockIdsSegment = FFMCompat.allocateShortArray(tempArena, count);
            MemorySegment heightsSegment = FFMCompat.allocateIntArray(tempArena, count);
            
            // 使用兼容层复制数据
            for (int i = 0; i < count; i++) {
                FFMCompat.setShortAt(blockIdsSegment, i, (short) layerBlockIds[i]);
                FFMCompat.setIntAt(heightsSegment, i, layerHeights[i]);
            }
            
            int result = CrustNative.crust_setFlatGenerator(worldId, blockIdsSegment, heightsSegment, count, baseY);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setFlatGenerator failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 生成 Section
     * @param worldId 世界 ID
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     * @param sectionY Section Y 索引
     * @param seed 世界种子
     * @return 生成的方块数量，失败返回 -1
     */
    public static int generateSection(int worldId, int chunkX, int chunkZ, int sectionY, long seed) {
        if (NativeLoader.isNotInitialized()) return -1;
        try {
            return CrustNative.crust_generateSection(worldId, chunkX, chunkZ, sectionY, seed);
        } catch (Throwable e) {
            LOGGER.error("[Crust] generateSection failed: {}", e.getMessage());
            return -1;
        }
    }

    /**
     * 生成整个区块
     * @param worldId 世界 ID
     * @param chunkX 区块 X 坐标
     * @param chunkZ 区块 Z 坐标
     * @param seed 世界种子
     * @param minSectionY 最小 Section Y
     * @param maxSectionY 最大 Section Y
     * @return 生成的方块数量，失败返回 -1
     */
    public static int generateChunk(int worldId, int chunkX, int chunkZ, long seed, int minSectionY, int maxSectionY) {
        if (NativeLoader.isNotInitialized()) return -1;
        try {
            return CrustNative.crust_generateChunk(worldId, chunkX, chunkZ, seed, minSectionY, maxSectionY);
        } catch (Throwable e) {
            LOGGER.error("[Crust] generateChunk failed: {}", e.getMessage());
            return -1;
        }
    }

    /**
     * 移除生成器
     */
    public static void removeGenerator(int worldId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_removeGenerator(worldId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] removeGenerator failed: {}", e.getMessage());
        }
    }
}
