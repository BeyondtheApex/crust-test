package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - 统计与内存 API
 * 
 * 提供原生库的统计信息和版本信息查询。
 */
@SuppressWarnings("preview")
public class CrustStats {
    
    // Cached variadic invokers
    private static final CrustNative.crust_getVersion VERSION_INVOKER = 
        CrustNative.crust_getVersion.makeInvoker();
    private static final CrustNative.crust_getVersionString VERSION_STRING_INVOKER = 
        CrustNative.crust_getVersionString.makeInvoker();
    private static final CrustNative.crust_getTotalSectionsAllocated TOTAL_SECTIONS_INVOKER = 
        CrustNative.crust_getTotalSectionsAllocated.makeInvoker();
    private static final CrustNative.crust_getInflateCount INFLATE_COUNT_INVOKER = 
        CrustNative.crust_getInflateCount.makeInvoker();
    private static final CrustNative.crust_getDeflateCount DEFLATE_COUNT_INVOKER = 
        CrustNative.crust_getDeflateCount.makeInvoker();
    private static final CrustNative.crust_getCowCount COW_COUNT_INVOKER = 
        CrustNative.crust_getCowCount.makeInvoker();
    private static final CrustNative.crust_resetStats RESET_STATS_INVOKER = 
        CrustNative.crust_resetStats.makeInvoker();

    /**
     * 统计信息快照
     */
    public static class Snapshot {
        public long sectionsTotal;          // 当前 Section 句柄总数
        public long sectionsEmpty;          // EMPTY 状态数量
        public long sectionsUniform;        // UNIFORM 状态数量
        public long sectionsLodOnly;        // LOD_ONLY 状态数量
        public long sectionsInflated;       // INFLATED 状态数量
        
        public long sectionDataAllocated;   // 当前分配的 SectionData 数量
        public long sectionDataCumulative;  // 累计分配次数
        public long sectionDataReleased;    // 累计释放次数
        
        public long totalInflates;          // inflate() 调用次数
        public long totalDeflates;          // deflate() 调用次数
        public long cowTriggers;            // CoW 触发次数
        
        public long memoryHandles;          // Section 句柄占用 (字节)
        public long memorySectionData;      // SectionData 占用 (字节)
        public long memoryTotal;            // 总内存占用 (字节)
        
        public int worldCount;              // 当前 World 数量
        
        @Override
        public String toString() {
            return String.format(
                "CrustStats{sections=%d (empty=%d, uniform=%d, lod=%d, inflated=%d), " +
                "sectionData=%d, memory=%dKB, inflates=%d, deflates=%d, cow=%d}",
                sectionsTotal, sectionsEmpty, sectionsUniform, sectionsLodOnly, sectionsInflated,
                sectionDataAllocated, memoryTotal / 1024, totalInflates, totalDeflates, cowTriggers
            );
        }
    }
    
    public static long getMemoryUsage(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getMemoryUsage(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }

    public static long getTotalSectionsAllocated() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return TOTAL_SECTIONS_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取完整统计信息快照（一次 FFM 调用获取所有统计）
     */
    public static Snapshot getStats() {
        if (NativeLoader.isNotInitialized()) return new Snapshot();
        try (Arena arena = Arena.ofConfined()) {
            // 分配 FFM 结构 (16 * long + 2 * int = 136 bytes)
            MemorySegment statsSegment = arena.allocate(136);
            CrustNative.crust_getStats(statsSegment);
            
            Snapshot stats = new Snapshot();
            stats.sectionsTotal = statsSegment.get(ValueLayout.JAVA_LONG, 0);
            stats.sectionsEmpty = statsSegment.get(ValueLayout.JAVA_LONG, 8);
            stats.sectionsUniform = statsSegment.get(ValueLayout.JAVA_LONG, 16);
            stats.sectionsLodOnly = statsSegment.get(ValueLayout.JAVA_LONG, 24);
            stats.sectionsInflated = statsSegment.get(ValueLayout.JAVA_LONG, 32);
            
            stats.sectionDataAllocated = statsSegment.get(ValueLayout.JAVA_LONG, 40);
            stats.sectionDataCumulative = statsSegment.get(ValueLayout.JAVA_LONG, 48);
            stats.sectionDataReleased = statsSegment.get(ValueLayout.JAVA_LONG, 56);
            
            stats.totalInflates = statsSegment.get(ValueLayout.JAVA_LONG, 64);
            stats.totalDeflates = statsSegment.get(ValueLayout.JAVA_LONG, 72);
            stats.cowTriggers = statsSegment.get(ValueLayout.JAVA_LONG, 80);
            
            stats.memoryHandles = statsSegment.get(ValueLayout.JAVA_LONG, 88);
            stats.memorySectionData = statsSegment.get(ValueLayout.JAVA_LONG, 96);
            stats.memoryTotal = statsSegment.get(ValueLayout.JAVA_LONG, 104);
            
            stats.worldCount = statsSegment.get(ValueLayout.JAVA_INT, 112);
            
            return stats;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getStats failed: {}", e.getMessage());
            return new Snapshot();
        }
    }

    /**
     * 获取 inflate 次数
     */
    public static long getInflateCount() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return INFLATE_COUNT_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取 deflate 次数
     */
    public static long getDeflateCount() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return DEFLATE_COUNT_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取 CoW 触发次数
     */
    public static long getCowCount() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return COW_COUNT_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 重置所有统计信息（用于调试）
     */
    public static void resetStats() {
        if (NativeLoader.isNotInitialized()) return;
        try {
            RESET_STATS_INVOKER.apply();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] resetStats failed: {}", e.getMessage());
        }
    }

    public static int getVersion() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return VERSION_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    public static String getVersionString() {
        if (NativeLoader.isNotInitialized()) return "unknown";
        try {
            MemorySegment ptr = VERSION_STRING_INVOKER.apply();
            return FFMCompat.getString(FFMCompat.reinterpret(ptr, 256), 0);
        } catch (Throwable e) {
            return "unknown";
        }
    }
}
