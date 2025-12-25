package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 方块操作 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustBlocks {
    public static int getBlock(int worldId, int x, int y, int z) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getBlock(worldId, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlock failed: {}", e.getMessage());
            return 0;
        }
    }

    public static void setBlock(int worldId, int x, int y, int z, int blockId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlock(worldId, x, y, z, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlock failed: {}", e.getMessage());
        }
    }

    /**
     * 批量获取方块（优化多方块查询性能）
     * 
     * @param worldId 世界 ID
     * @param positions 位置数组（每个位置编码为 int64_t）
     * @param outBlocks 输出方块 ID 数组（uint16_t[]）
     */
    public static void getBlocksBulk(int worldId, long[] positions, short[] outBlocks) {
        if (NativeLoader.isNotInitialized()) return;
        if (positions.length != outBlocks.length) {
            throw new IllegalArgumentException("positions and outBlocks must have same length");
        }
        try (var arena = Arena.ofConfined()) {
            MemorySegment posSegment = arena.allocateArray(ValueLayout.JAVA_LONG, positions.length);
            MemorySegment blockSegment = arena.allocateArray(ValueLayout.JAVA_SHORT, outBlocks.length);
            
            for (int i = 0; i < positions.length; i++) {
                posSegment.setAtIndex(ValueLayout.JAVA_LONG, i, positions[i]);
            }
            
            CrustNative.crust_getBlocksBulk(worldId, posSegment, positions.length, blockSegment);
            
            for (int i = 0; i < outBlocks.length; i++) {
                outBlocks[i] = blockSegment.getAtIndex(ValueLayout.JAVA_SHORT, i);
            }
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlocksBulk failed: {}", e.getMessage());
        }
    }

    /**
     * 批量设置方块（优化多方块写入性能）
     * 
     * @param worldId 世界 ID
     * @param positions 位置数组（每个位置编码为 int64_t）
     * @param blockIds 方块 ID 数组（uint16_t[]）
     */
    public static void setBlocksBulk(int worldId, long[] positions, short[] blockIds) {
        if (NativeLoader.isNotInitialized()) return;
        if (positions.length != blockIds.length) {
            throw new IllegalArgumentException("positions and blockIds must have same length");
        }
        try (var arena = Arena.ofConfined()) {
            MemorySegment posSegment = arena.allocateArray(ValueLayout.JAVA_LONG, positions.length);
            MemorySegment blockSegment = arena.allocateArray(ValueLayout.JAVA_SHORT, blockIds.length);
            
            for (int i = 0; i < positions.length; i++) {
                posSegment.setAtIndex(ValueLayout.JAVA_LONG, i, positions[i]);
                blockSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, blockIds[i]);
            }
            
            CrustNative.crust_setBlocksBulk(worldId, posSegment, blockSegment, positions.length);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlocksBulk failed: {}", e.getMessage());
        }
    }
}
