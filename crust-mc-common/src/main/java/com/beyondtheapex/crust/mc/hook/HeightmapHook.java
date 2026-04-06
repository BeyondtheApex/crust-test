package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.bridge.native_bridge.CrustHeightmap;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.mc.api.ICrustChunk;
import com.beyondtheapex.crust.mc.api.ICrustHeightmap;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.SectionCore;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.levelgen.Heightmap;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * HeightmapHook — ASM 注入的静态入口点
 *
 * <p>Native 是高度图的唯一数据源。读取直接通过 columnPtr + 已知偏移量，
 * 零 native 调用。columnPtr 缓存在 Heightmap 实例上。</p>
 */
public final class HeightmapHook {

    private HeightmapHook() {}

    /** 从 chunk 的 section 获取 columnPtr (已缓存在 SectionCore 上) */
    private static MemorySegment findColumnPtr(ChunkAccess chunk) {
        for (LevelChunkSection section : chunk.getSections()) {
            if (section instanceof SectionHook.SectionCoreHolder sch) {
                SectionCore core = sch.ba_crust$getCore();
                if (core != null) {
                    MemorySegment ptr = core.getColumnPtr();
                    if (ptr != null && ptr.address() != 0L) return ptr;
                }
            }
        }
        return null;
    }

    /** 获取或缓存 columnPtr，零 native 调用 */
    private static MemorySegment ensureColumnPtr(ICrustHeightmap ihm) {
        MemorySegment seg = ihm.ba_crust$getHeightmapSegment();
        if (seg != null) return seg;
        seg = findColumnPtr(ihm.ba_crust$getChunk());
        if (seg == null) return null;
        ihm.ba_crust$setHeightmapSegment(seg);
        return seg;
    }

    /** 从 chunk 获取 [worldId, chunkX, chunkZ] (仅 primeHeightmaps 用) */
    private static int[] getNativeInfo(ChunkAccess chunk) {
        if (chunk instanceof ICrustChunk cc && cc.ba_crust$isBound()) {
            return new int[]{cc.ba_crust$getWorldId(), cc.ba_crust$getChunkX(), cc.ba_crust$getChunkZ()};
        }
        for (LevelChunkSection section : chunk.getSections()) {
            if (section instanceof ICrustSection cs && cs.ba_crust$isBound()) {
                int[] coords = cs.ba_crust$getCoords();
                return new int[]{coords[0], coords[1], coords[3]};
            }
        }
        return null;
    }

    // ====== update() → no-op ======

    public static Boolean update(Object self, int x, int y, int z, Object state) {
        if (!(self instanceof ICrustHeightmap ihm)) return null;
        if (ensureColumnPtr(ihm) != null) return Boolean.FALSE;
        return null;
    }

    // ====== getFirstAvailable(int x, int z) → columnPtr 直读 ======

    public static Integer getFirstAvailable(Object self, int x, int z) {
        if (!(self instanceof ICrustHeightmap ihm)) return null;
        int nativeType = ihm.ba_crust$getNativeType();
        if (nativeType < 0) return null;
        MemorySegment col = ensureColumnPtr(ihm);
        if (col == null) return null;
        int height = (int) CrustMemory.getColumnHeight(col, nativeType, x, z);
        // Native 对空列存 MIN_WORLD_Y(-2048), 但 vanilla 期望至少返回 chunk.getMinY()
        int minY = ihm.ba_crust$getChunk().getMinY();
        return Math.max(height, minY);
    }

    // ====== primeHeightmaps() → 创建 Java 对象 + native recalculate ======

    @SuppressWarnings("unchecked")
    public static boolean primeHeightmaps(Object chunk, Object types) {
        if (!(chunk instanceof ChunkAccess ca)) return false;
        int[] info = getNativeInfo(ca);
        if (info == null) return false;

        // 确保 Heightmap Java 对象存在于 chunk 的 heightmaps map 中
        // (vanilla primeHeightmaps 通过 getOrCreateHeightmapUnprimed 创建它们)
        if (types instanceof java.util.Set<?> typeSet) {
            for (Object type : typeSet) {
                if (type instanceof Heightmap.Types hmType) {
                    ca.getOrCreateHeightmapUnprimed(hmType);
                }
            }
        }

        CrustHeightmap.recalculateHeightmap(info[0], info[1], info[2]);
        return true;
    }

    // ====== getRawData() → columnPtr 直读 + 打包 long[] ======

    public static long[] getRawData(Object self) {
        if (!(self instanceof ICrustHeightmap ihm)) return null;
        int nativeType = ihm.ba_crust$getNativeType();
        if (nativeType < 0) return null;
        MemorySegment col = ensureColumnPtr(ihm);
        if (col == null) return null;

        ChunkAccess chunk = ihm.ba_crust$getChunk();
        int minY = chunk.getMinY();
        int bits = ceilLog2(chunk.getHeight() + 1);
        if (bits < 1) bits = 1;
        int valuesPerLong = 64 / bits;
        int totalLongs = (256 + valuesPerLong - 1) / valuesPerLong;
        long mask = (1L << bits) - 1;

        long baseOffset = CrustNative.CRUST_COLUMN_OFFSET_HEIGHTMAP()
                + (long) nativeType * CrustNative.CRUST_COLUMN_HEIGHTMAP_STRIDE();

        long[] packed = new long[totalLongs];
        for (int i = 0; i < 256; i++) {
            short nativeValue = col.get(ValueLayout.JAVA_SHORT, baseOffset + i * 2L);
            long rel = nativeValue - minY;
            if (rel < 0) rel = 0;
            int longIdx = i / valuesPerLong;
            int bitOffset = (i % valuesPerLong) * bits;
            packed[longIdx] |= (rel & mask) << bitOffset;
        }
        return packed;
    }

    private static int ceilLog2(int value) {
        if (value <= 1) return 0;
        return Integer.SIZE - Integer.numberOfLeadingZeros(value - 1);
    }
}
