package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 方块属性注册 API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustBlockRegistry {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustBlockRegistry.class);

    
    // 方块属性标志常量 (匹配 C++ BlockFlags enum)
    public static final byte FLAG_NONE = 0;
    public static final byte FLAG_IS_EMPTY = 1 << 0;          // 空气方块
    public static final byte FLAG_IS_RANDOMLY_TICKING = 1 << 1; // 需要随机刻
    public static final byte FLAG_HAS_FLUID = 1 << 2;         // 包含流体
    public static final byte FLAG_IS_TRANSPARENT = 1 << 3;    // 透明方块
    public static final byte FLAG_IS_LEAF = 1 << 4;           // 树叶
    public static final byte FLAG_BLOCKS_MOTION = 1 << 5;     // 阻挡移动
    public static final byte FLAG_IS_CONDITIONALLY_OPAQUE = 1 << 6; // 条件性不透明

    /**
     * 初始化方块状态注册表
     * @param maxStateId 最大方块状态 ID
     */
    public static void initBlockStateRegistry(int maxStateId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_initBlockStateRegistry(maxStateId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] initBlockStateRegistry failed: {}", e.getMessage());
        }
    }

    /**
     * 设置单个方块状态的属性标志
     * @param stateId 方块状态 ID
     * @param flags 属性标志（使用 FLAG_* 常量组合）
     */
    public static void setBlockFlags(short stateId, byte flags) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlockFlags(stateId, flags);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockFlags failed: {}", e.getMessage());
        }
    }

    /**
     * 批量设置方块状态的属性标志
     * @param stateIds 方块状态 ID 数组
     * @param flags 对应的属性标志数组
     */
    public static void setBlockFlagsBulk(short[] stateIds, byte[] flags) {
        if (NativeLoader.isNotInitialized()) return;
        if (stateIds.length != flags.length) {
            LOGGER.error("[Crust] setBlockFlagsBulk: array length mismatch");
            return;
        }
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment idsSegment = tempArena.allocateArray(ValueLayout.JAVA_SHORT, stateIds.length);
            MemorySegment flagsSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, flags.length);
            
            for (int i = 0; i < stateIds.length; i++) {
                idsSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, stateIds[i]);
                flagsSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, flags[i]);
            }
            
            CrustNative.crust_setBlockFlagsBulk(idsSegment, flagsSegment, stateIds.length);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockFlagsBulk failed: {}", e.getMessage());
        }
    }

    /**
     * 设置单个方块状态的光照属性
     * @param stateId 方块状态 ID
     * @param emission 发光等级 (0-15)
     * @param opacity 不透明度 (0-15)
     */
    public static void setBlockLightProperties(short stateId, byte emission, byte opacity) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlockLightProperties(stateId, emission, opacity);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockLightProperties failed: {}", e.getMessage());
        }
    }

    /**
     * 批量设置方块状态的光照属性
     * @param stateIds 方块状态 ID 数组
     * @param emissions 发光等级数组
     * @param opacities 不透明度数组
     */
    public static void setBlockLightPropertiesBulk(short[] stateIds, byte[] emissions, byte[] opacities) {
        if (NativeLoader.isNotInitialized()) return;
        if (stateIds.length != emissions.length || stateIds.length != opacities.length) {
            LOGGER.error("[Crust] setBlockLightPropertiesBulk: array length mismatch");
            return;
        }
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment idsSegment = tempArena.allocateArray(ValueLayout.JAVA_SHORT, stateIds.length);
            MemorySegment emissionsSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, emissions.length);
            MemorySegment opacitiesSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, opacities.length);
            
            for (int i = 0; i < stateIds.length; i++) {
                idsSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, stateIds[i]);
                emissionsSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, emissions[i]);
                opacitiesSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, opacities[i]);
            }
            
            CrustNative.crust_setBlockLightPropertiesBulk(idsSegment, emissionsSegment, opacitiesSegment, stateIds.length);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockLightPropertiesBulk failed: {}", e.getMessage());
        }
    }

    /**
     * 增量更新 Section 计数器
     * 当方块从 oldId 变为 newId 时调用，更新 LODHeader 中的计数器
     * 
     * @param handle Section 句柄
     * @param oldId 旧方块状态 ID
     * @param newId 新方块状态 ID
     * @deprecated 使用 updateCountersAndMask 来同时更新计数器和 nonEmptyMask
     */
    @Deprecated
    public static void updateCountersIncremental(int handle, short oldId, short newId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_updateCountersIncremental(handle, oldId, newId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] updateCountersIncremental failed: {}", e.getMessage());
        }
    }

    /**
     * 增量更新计数器并同步 nonEmptyMask
     * 
     * 一次调用完成：
     * 1. 更新 Section 的 LODHeader 计数器
     * 2. 同步 ChunkColumn 的 nonEmptyMask_
     * 
     * @param columnPtr ChunkColumn 指针 (通过 CrustWorld.getColumnAddress 获取)
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param oldId 旧方块状态 ID
     * @param newId 新方块状态 ID
     */
    public static void updateCountersAndMask(MemorySegment columnPtr, int sectionY, 
                                             short oldId, short newId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_updateColumnCountersAndMask(columnPtr, sectionY, oldId, newId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] updateCountersAndMask failed: {}", e.getMessage());
        }
    }

    /**
     * 同步 Section 的 nonEmptyMask 状态
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标 [-128, 127]
     * @param isNonEmpty 是否包含非空气方块
     * 
     * @deprecated 使用 updateCountersAndMask 来同时更新计数器和状态
     */
    @Deprecated
    public static void syncNonEmptyMask(MemorySegment columnPtr, int sectionY, boolean isNonEmpty) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_updateColumnSectionStatus(columnPtr, sectionY, isNonEmpty ? 0 : 1);
        } catch (Throwable e) {
            LOGGER.error("[Crust] syncNonEmptyMask failed: {}", e.getMessage());
        }
    }

    /**
     * 设置单个方块状态的地图颜色 ID
     * 用于 2D 地图渲染（如 JourneyMap 风格）
     * 
     * @param stateId 方块状态 ID
     * @param colorId 地图颜色 ID (0-63, 对应 Minecraft MapColor.id)
     */
    public static void setBlockMapColor(short stateId, byte colorId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlockMapColor(stateId, colorId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockMapColor failed: {}", e.getMessage());
        }
    }

    /**
     * 批量设置方块状态的地图颜色 ID
     * 
     * @param stateIds 方块状态 ID 数组
     * @param colorIds 对应的地图颜色 ID 数组
     */
    public static void setBlockMapColorBulk(short[] stateIds, byte[] colorIds) {
        if (NativeLoader.isNotInitialized()) return;
        if (stateIds.length != colorIds.length) {
            LOGGER.error("[Crust] setBlockMapColorBulk: array length mismatch");
            return;
        }
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment idsSegment = tempArena.allocateArray(ValueLayout.JAVA_SHORT, stateIds.length);
            MemorySegment colorsSegment = tempArena.allocateArray(ValueLayout.JAVA_BYTE, colorIds.length);
            
            for (int i = 0; i < stateIds.length; i++) {
                idsSegment.setAtIndex(ValueLayout.JAVA_SHORT, i, stateIds[i]);
                colorsSegment.setAtIndex(ValueLayout.JAVA_BYTE, i, colorIds[i]);
            }
            
            CrustNative.crust_setBlockMapColorBulk(idsSegment, colorsSegment, stateIds.length);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setBlockMapColorBulk failed: {}", e.getMessage());
        }
    }
}
