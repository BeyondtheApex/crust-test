package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Biome API
 * 
 * 自动生成自 refactor_crust_native.py
 * 底层调用 com.beyondtheapex.crust.generated.CrustNative (jextract 生成)
 */
@SuppressWarnings("preview")
public class CrustBiome {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustBiome.class);

    
    // Cached variadic invoker for getSectionBiomeDataOffset
    private static final CrustNative.crust_getSectionBiomeDataOffset BIOME_OFFSET_INVOKER = 
        CrustNative.crust_getSectionBiomeDataOffset.makeInvoker();
    
    /**
     * 获取 Biome 数据区偏移量
     */
    public static int getSectionBiomeDataOffset() {
        if (NativeLoader.isNotInitialized()) return 0x3040;  // 默认值
        try {
            return BIOME_OFFSET_INVOKER.apply();
        } catch (Throwable e) {
            return 0x3040;
        }
    }

    /**
     * 获取 Section 内指定位置的 Biome ID
     * 
     * @param section SectionData MemorySegment
     * @param localX 4x4x4 网格内 X 坐标 (0-3)
     * @param localY 4x4x4 网格内 Y 坐标 (0-3)
     * @param localZ 4x4x4 网格内 Z 坐标 (0-3)
     * @return Biome ID
     */
    public static short getSectionBiome(MemorySegment section, int localX, int localY, int localZ) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getSectionBiome(section, localX, localY, localZ);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getSectionBiome failed: {}", e.getMessage());
            return 0;
        }
    }

    /**
     * 设置 Section 内指定位置的 Biome ID
     * 
     * @param section SectionData MemorySegment
     * @param localX 4x4x4 网格内 X 坐标 (0-3)
     * @param localY 4x4x4 网格内 Y 坐标 (0-3)
     * @param localZ 4x4x4 网格内 Z 坐标 (0-3)
     * @param biomeId Biome ID
     */
    public static void setSectionBiome(MemorySegment section, int localX, int localY, int localZ, short biomeId) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_setSectionBiome(section, localX, localY, localZ, biomeId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] setSectionBiome failed: {}", e.getMessage());
        }
    }

    /**
     * 用单一 Biome 填充整个 Section
     * 
     * @param section SectionData MemorySegment
     * @param biomeId Biome ID
     */
    public static void fillSectionBiome(MemorySegment section, short biomeId) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_fillSectionBiome(section, biomeId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] fillSectionBiome failed: {}", e.getMessage());
        }
    }

    /**
     * 检查 Section 是否只有一种 Biome
     * 
     * @param section SectionData MemorySegment
     * @return true = 单一 Biome, false = 多 Biome
     */
    public static boolean isSectionSingleBiome(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return false;
        try {
            return CrustNative.crust_isSectionSingleBiome(section) != 0;
        } catch (Throwable e) {
            return false;
        }
    }

    /**
     * 获取 Section 的 Biome 调色板大小
     * 
     * @param section SectionData MemorySegment
     * @return 调色板大小 (1-16)
     */
    public static int getSectionBiomePaletteSize(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getSectionBiomePaletteSize(section);
        } catch (Throwable e) {
            return 0;
        }
    }
}
