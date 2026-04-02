package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Section 管理 API
 * 
 * 提供 Section 相关的辅助查询功能。
 * 
 * 注意：主要的 Section 操作应使用 CrustChunk 的 Column 基础 API：
 * - CrustChunk.bindChunk() - 绑定 Chunk 并获取 Column 和 Section 指针
 * - CrustChunk.inflateColumnSection() - 膨胀指定 Section
 * - CrustChunk.getColumnBlock() / setColumnBlock() - 方块读写
 */
@SuppressWarnings("preview")
public class CrustSection {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustSection.class);

    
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
     * @deprecated 已迁移至 Column 基础 API，此方法暂时不可用
     */
    @Deprecated
    public static int getSectionCount(int worldId) {
        // TODO: 实现 crust_getColumnSectionCount 或从 WorldContext 获取
        return -1;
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
    // 调试/诊断 API（已迁移至 Column 基础）
    // 注意：这些方法已被禁用，请使用 CrustChunk 的 Column 基础 API
    // ========================================================================
    
    /**
     * 【调试用】获取 SectionData 指针（通过坐标）
     * @deprecated 已迁移，请使用 CrustChunk.getColumnSectionData(columnPtr, sectionY)
     */
    @Deprecated
    public static MemorySegment getSectionData(int worldId, int sx, int sy, int sz) {
        LOGGER.warn("[Crust] getSectionData(worldId, ...) is deprecated, use Column-based API");
        return null;
    }
    
    /**
     * 【调试用】获取非空方块计数
     * @deprecated 已迁移，请使用 Column 基础 API
     */
    @Deprecated
    public static short getSectionNonEmptyCount(int worldId, int sx, int sy, int sz) {
        // TODO: 实现 crust_getColumnSectionNonEmptyCount
        return -1;
    }

    /**
     * 【调试用】获取随机刻方块计数
     * @deprecated 已迁移，请使用 Column 基础 API
     */
    @Deprecated
    public static short getSectionTickingCount(int worldId, int sx, int sy, int sz) {
        // TODO: 实现 crust_getColumnSectionTickingCount
        return -1;
    }

    /**
     * 【调试用】获取流体计数
     * @deprecated 已迁移，请使用 Column 基础 API
     */
    @Deprecated
    public static short getSectionFluidCount(int worldId, int sx, int sy, int sz) {
        // TODO: 实现 crust_getColumnSectionFluidCount
        return -1;
    }
    
    /**
     * 【调试用】获取 Section 句柄
     * @deprecated 句柄系统已移除，请使用 Column + sectionY 方式
     */
    @Deprecated
    public static int getSectionHandle(int worldId, int sx, int sy, int sz) {
        return -1;
    }

    /**
     * 【调试用】检查句柄是否有效
     * @deprecated 句柄系统已移除
     */
    @Deprecated
    public static boolean isHandleValid(int handle) {
        return false;
    }
    
    /**
     * 【调试用】获取 Section 方块光照数据指针
     * @deprecated 请使用 CrustChunk.getColumnSectionBlockLight(columnPtr, sectionY)
     */
    @Deprecated
    public static MemorySegment getSectionBlockLightPtr(int worldId, int sx, int sy, int sz) {
        LOGGER.warn("[Crust] getSectionBlockLightPtr(worldId, ...) is deprecated, use Column-based API");
        return null;
    }

    /**
     * 【调试用】获取 Section 天空光照数据指针
     * @deprecated 请使用 CrustChunk.getColumnSectionSkyLight(columnPtr, sectionY)
     */
    @Deprecated
    public static MemorySegment getSectionSkyLightPtr(int worldId, int sx, int sy, int sz) {
        LOGGER.warn("[Crust] getSectionSkyLightPtr(worldId, ...) is deprecated, use Column-based API");
        return null;
    }
}
