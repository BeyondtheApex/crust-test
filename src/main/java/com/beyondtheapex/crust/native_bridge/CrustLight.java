package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 光照引擎 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustLight {
    
    // 光照受影响 Section 查询的全局缓冲区 (避免频繁分配)
    private static final int MAX_DIRTY_SECTIONS_BUFFER = 512;
    private static final Arena arena = Arena.ofShared();
    private static MemorySegment lightAffectedBuffer;
    
    /**
     * 获取 Column 指针（内部辅助方法）
     * @param worldId 世界 ID
     * @param chunkX chunk X 坐标
     * @param chunkZ chunk Z 坐标
     * @return Column 指针，如果不存在返回 null
     */
    private static MemorySegment getColumnPtr(int worldId, int chunkX, int chunkZ) {
        try {
            long addr = CrustNative.crust_getChunkColumnAddress(worldId, chunkX, chunkZ);
            if (addr == 0) return null;
            return MemorySegment.ofAddress(addr);
        } catch (Throwable e) {
            return null;
        }
    }

    /**
     * 检查方块变化并加入光照更新队列
     */
    public static void checkBlockLight(int worldId, int x, int y, int z, 
                                        short oldBlockId, short newBlockId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_checkBlockLight(worldId, x, y, z, oldBlockId, newBlockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] checkBlockLight failed: {}", e.getMessage());
        }
    }

    /**
     * 执行光照更新
     * @param worldId 世界 ID
     * @param maxUpdates 最大更新数量
     * @return 实际更新数量
     */
    public static int runLightUpdates(int worldId, int maxUpdates) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_runLightUpdates(worldId, maxUpdates);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] runLightUpdates failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 检查是否有待处理的光照更新
     */
    public static boolean hasLightWork(int worldId) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_hasLightWork(worldId) != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] hasLightWork failed: {}", e.getMessage());
            return false;
        }
    }

    public static int getLightAffectedSections(int worldId, long[] outPositions) {
        if (NativeLoader.isNotInitialized() || outPositions == null || outPositions.length == 0) return 0;
        
        // 延迟初始化全局缓冲区
        if (lightAffectedBuffer == null) {
            lightAffectedBuffer = arena.allocate(
                ValueLayout.JAVA_LONG.byteSize() * MAX_DIRTY_SECTIONS_BUFFER,
                ValueLayout.JAVA_LONG.byteAlignment()
            );
        }
        
        try {
            int maxCount = Math.min(outPositions.length, MAX_DIRTY_SECTIONS_BUFFER);
            int count = CrustNative.crust_getLightAffectedSections(worldId, lightAffectedBuffer, maxCount);
            
            // 安全检查
            if (count > maxCount) {
                Crust.LOGGER.warn("[Crust] getLightAffectedSections returned {} but buffer is {}, clamping", count, maxCount);
                count = maxCount;
            }
            
            // 复制结果到 Java 数组
            for (int i = 0; i < count; i++) {
                outPositions[i] = lightAffectedBuffer.getAtIndex(ValueLayout.JAVA_LONG, i);
            }
            return count;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getLightAffectedSections failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 获取方块光照等级
     */
    public static int getBlockLight(int worldId, int x, int y, int z) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return (byte) CrustNative.crust_getBlockLight(worldId, x, y, z) & 0xF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getBlockLight failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 获取天空光照等级
     */
    public static int getSkyLight(int worldId, int x, int y, int z) {
        if (NativeLoader.isNotInitialized()) return 15;
        try {
            return (byte) CrustNative.crust_getSkyLight(worldId, x, y, z) & 0xF;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSkyLight failed: {}", e.getMessage());
            return 15;
        }
    }

    /**
     * 检查区块边界光照一致性
     */
    public static void checkChunkEdges(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_checkChunkEdges(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] checkChunkEdges failed: {}", e.getMessage());
        }
    }

    /**
     * 初始化区块天空光
     */
    public static void initializeSkyLight(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_initializeSkyLight(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] initializeSkyLight failed: {}", e.getMessage());
        }
    }

    /**
     * 完整初始化区块光照（装饰生成后调用）
     * 
     * 执行顺序：
     * 1. 扫描所有光源方块（熔岩、发光方块等）加入 BFS 队列
     * 2. 使用高度图 + bitmask 快速初始化天空光（仅表面以上）
     * 
     * 调用时机：ChunkStatus.INITIALIZE_LIGHT
     */
    public static void initializeChunkLight(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_initializeChunkLight(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] initializeChunkLight failed: {}", e.getMessage());
        }
    }

    /**
     * 传播区块光照（初始化之后调用）
     * 
     * 执行顺序：
     * 1. 运行所有待处理的光照 BFS 传播
     * 2. 检查区块边界与邻居的光照一致性
     * 3. 再次传播处理边界差异（洞穴入口光照）
     * 
     * 调用时机：ChunkStatus.LIGHT
     */
    public static void propagateChunkLight(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_propagateChunkLight(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] propagateChunkLight failed: {}", e.getMessage());
        }
    }

    /**
     * 完整的区块光照初始化（ScalableLux方式）
     * 
     * 流程：
     * 1. 清零该区块所有 Section 的光照数据
     * 2. 扫描所有光源方块加入 BFS 队列
     * 3. 初始化天空光
     * 4. 传播光照 (BFS)
     * 5. 检查边界一致性并再次传播
     * 
     * 调用时机：ChunkStatus.LIGHT (当区块未点亮时)
     */
    public static void lightChunk(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_lightChunk(worldId, chunkX, chunkZ);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] lightChunk failed: {}", e.getMessage());
        }
    }

    /**
     * 更新 Section 状态
     */
    public static void updateSectionStatus(int worldId, int sx, int sy, int sz, boolean isEmpty) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_updateSectionStatus(worldId, sx, sy, sz, isEmpty ? 1 : 0);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] updateSectionStatus failed: {}", e.getMessage());
        }
    }

    /**
     * 设置 Section 方块光照数据（用于客户端接收服务端数据）- Column 指针版本
     */
    public static boolean setSectionBlockLight(MemorySegment columnPtr, int sectionY, byte[] data) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || data == null || data.length != 2048) return false;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment dataSegment = arena.allocate(2048);
            MemorySegment.copy(MemorySegment.ofArray(data), 0, dataSegment, 0, 2048);
            int result = CrustNative.crust_setColumnSectionBlockLight(columnPtr, sectionY, dataSegment);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionBlockLight failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置 Section 方块光照数据（用于客户端接收服务端数据）- WorldId 便利版本
     */
    public static boolean setSectionBlockLight(int worldId, int sx, int sy, int sz, byte[] data) {
        if (NativeLoader.isNotInitialized() || data == null || data.length != 2048) return false;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return false;
        return setSectionBlockLight(columnPtr, sy, data);
    }

    /**
     * 设置 Section 天空光照数据（用于客户端接收服务端数据）- Column 指针版本
     */
    public static boolean setSectionSkyLight(MemorySegment columnPtr, int sectionY, byte[] data) {
        if (NativeLoader.isNotInitialized() || columnPtr == null || data == null || data.length != 2048) return false;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment dataSegment = arena.allocate(2048);
            MemorySegment.copy(MemorySegment.ofArray(data), 0, dataSegment, 0, 2048);
            int result = CrustNative.crust_setColumnSectionSkyLight(columnPtr, sectionY, dataSegment);
            return result != 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionSkyLight failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 设置 Section 天空光照数据（用于客户端接收服务端数据）- WorldId 便利版本
     */
    public static boolean setSectionSkyLight(int worldId, int sx, int sy, int sz, byte[] data) {
        if (NativeLoader.isNotInitialized() || data == null || data.length != 2048) return false;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return false;
        return setSectionSkyLight(columnPtr, sy, data);
    }

    /**
     * 检查 Section 是否为 Uniform 状态 - Column 指针版本
     * @return 1 = Uniform, 0 = 有 SectionData, -1 = 不存在
     */
    public static int isSectionUniform(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null) return -1;
        try {
            return CrustNative.crust_isColumnSectionUniform(columnPtr, sectionY);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] isSectionUniform failed: {}", e.getMessage());
            return -1;
        }
    }
    
    /**
     * 检查 Section 是否为 Uniform 状态 - WorldId 便利版本
     * @return 1 = Uniform, 0 = 有 SectionData, -1 = 不存在
     */
    public static int isSectionUniform(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return -1;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return -1;
        return isSectionUniform(columnPtr, sy);
    }

    /**
     * 获取 Uniform Section 的方块光照值 - Column 指针版本
     */
    public static int getUniformBlockLight(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null) return 0;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outBlock = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outSky = arena.allocate(ValueLayout.JAVA_BYTE);
            int result = CrustNative.crust_getColumnUniformLight(columnPtr, sectionY, outBlock, outSky);
            if (result != 0) {
                return outBlock.get(ValueLayout.JAVA_BYTE, 0) & 0xF;
            }
            return 0;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getUniformBlockLight failed: {}", e.getMessage());
            return 0;
        }
    }
    
    /**
     * 获取 Uniform Section 的方块光照值 - WorldId 便利版本
     */
    public static int getUniformBlockLight(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return 0;
        return getUniformBlockLight(columnPtr, sy);
    }

    /**
     * 获取 Uniform Section 的天空光照值 - Column 指针版本
     */
    public static int getUniformSkyLight(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null) return 15;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outBlock = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outSky = arena.allocate(ValueLayout.JAVA_BYTE);
            int result = CrustNative.crust_getColumnUniformLight(columnPtr, sectionY, outBlock, outSky);
            if (result != 0) {
                return outSky.get(ValueLayout.JAVA_BYTE, 0) & 0xF;
            }
            return 15;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getUniformSkyLight failed: {}", e.getMessage());
            return 15;
        }
    }
    
    /**
     * 获取 Uniform Section 的天空光照值 - WorldId 便利版本
     */
    public static int getUniformSkyLight(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 15;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return 15;
        return getUniformSkyLight(columnPtr, sy);
    }

    /**
     * 调试用：输出 Section 光照数据到日志
     */
    public static void debugSectionLight(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_debugSectionLight(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] debugSectionLight failed: {}", e.getMessage());
        }
    }

    /**
     * 获取 Section 方块光照数据指针（用于零拷贝读取）- Column 指针版本
     * @return 2048 字节的光照数据指针，如果不存在返回 null
     */
    public static MemorySegment getSectionBlockLightPtr(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getColumnSectionBlockLightPtr(columnPtr, sectionY);
            if (ptr.equals(MemorySegment.NULL)) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionBlockLightPtr failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 获取 Section 方块光照数据指针（用于零拷贝读取）- WorldId 便利版本
     * @return 2048 字节的光照数据指针，如果不存在返回 null
     */
    public static MemorySegment getSectionBlockLightPtr(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return null;
        return getSectionBlockLightPtr(columnPtr, sy);
    }

    /**
     * 获取 Section 天空光照数据指针（用于零拷贝读取）- Column 指针版本
     * @return 2048 字节的光照数据指针，如果不存在返回 null
     */
    public static MemorySegment getSectionSkyLightPtr(MemorySegment columnPtr, int sectionY) {
        if (NativeLoader.isNotInitialized() || columnPtr == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getColumnSectionSkyLightPtr(columnPtr, sectionY);
            if (ptr.equals(MemorySegment.NULL)) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionSkyLightPtr failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 获取 Section 天空光照数据指针（用于零拷贝读取）- WorldId 便利版本
     * @return 2048 字节的光照数据指针，如果不存在返回 null
     */
    public static MemorySegment getSectionSkyLightPtr(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        MemorySegment columnPtr = getColumnPtr(worldId, sx, sz);
        if (columnPtr == null) return null;
        return getSectionSkyLightPtr(columnPtr, sy);
    }
}
