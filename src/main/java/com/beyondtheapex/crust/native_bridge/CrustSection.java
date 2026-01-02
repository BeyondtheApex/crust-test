package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Section 管理 API
 * 
 * 提供 Section 相关的辅助查询功能。
 * 
 * 注意：主要的 Section 操作应使用 CrustChunk 的 Direct API：
 * - CrustChunk.ensureColumnAndGetSections() - 批量获取 Section 指针
 * - CrustChunk.inflateSectionDirect() - 膨胀 Section
 * - CrustChunk.getBlockDirect() / setBlockDirect() - 方块读写
 */
@SuppressWarnings("preview")
public class CrustSection {
    
    // ========================================================================
    // 查询 API（保留，用于调试和状态检查）
    // ========================================================================
    
    /**
     * 检查 C++ 核心是否有指定区块列的数据
     */
    public static boolean hasColumn(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_hasColumn(worldId, chunkX, chunkZ) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 获取世界中的 Section 总数
     */
    public static int getSectionCount(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionCount(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // Unsaved 标志检查（ChunkAccessMixin 使用）
    // ========================================================================
    
    /**
     * 检查 Chunk 是否有任何 Section 需要保存
     * 
     * 遍历所有 Section 检查 FLAG_UNSAVED。只要有一个 Section 标记为脏，
     * 就返回 true。这与原版 ChunkAccess.isUnsaved() 语义对应。
     */
    public static boolean chunkHasUnsavedSections(int worldId, int cx, int cz) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_chunkHasUnsavedSections(worldId, cx, cz) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    // ========================================================================
    // 调试/诊断 API（CrustCommand 使用）
    // ========================================================================
    
    /**
     * 【调试用】获取 SectionData 指针（通过坐标）
     * 
     * 注意：生产代码应使用 CrustChunk 的 Direct API。
     */
    public static MemorySegment getSectionData(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionData(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            return ptr.reinterpret(CrustMemory.SECTION_TOTAL_SIZE);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionData failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 【调试用】获取非空方块计数
     */
    public static short getSectionNonEmptyCount(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionNonEmptyCount(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 【调试用】获取随机刻方块计数
     */
    public static short getSectionTickingCount(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionTickingCount(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 【调试用】获取流体计数
     */
    public static short getSectionFluidCount(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionFluidCount(worldId, sx, sy, sz);
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 【调试用】获取 Section 句柄
     */
    public static int getSectionHandle(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return -1;
        try {
            return CrustNative.crust_getSectionHandle(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionHandle failed: {}", e.getMessage());
            return -1;
        }
    }

    /**
     * 【调试用】检查句柄是否有效
     */
    public static boolean isHandleValid(int handle) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_isHandleValid(handle) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
    
    /**
     * 【调试用】获取 Section 方块光照数据指针
     * @return MemorySegment 指向 uint8_t[2048]，失败返回 null
     */
    public static MemorySegment getSectionBlockLightPtr(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionBlockLightPtr(worldId, sx, sy, sz);
            if (ptr.address() == 0L) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionBlockLightPtr failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 【调试用】获取 Section 天空光照数据指针
     * @return MemorySegment 指向 uint8_t[2048]，失败返回 null
     */
    public static MemorySegment getSectionSkyLightPtr(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionSkyLightPtr(worldId, sx, sy, sz);
            if (ptr.address() == 0L) return null;
            return ptr.reinterpret(2048);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionSkyLightPtr failed: {}", e.getMessage());
            return null;
        }
    }
}
