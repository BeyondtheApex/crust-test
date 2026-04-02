package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Chunk 级别批量操作 API
 * 
 * 提供 LevelChunk 生命周期绑定所需的批量 API：
 * - 批量获取 Section 指针
 * - 批量膨胀 Section
 * - 保存并卸载 Chunk
 */
@SuppressWarnings("preview")
public class CrustChunk {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustChunk.class);

    
    /** Section 对象大小 (64 字节) */
    public static final int SECTION_OBJECT_SIZE = 64;
    
    /** SectionData 大小 (12416 字节) */
    public static final int SECTION_DATA_SIZE = CrustMemory.SECTION_TOTAL_SIZE;
    
    /** ChunkColumn 大小 (2816 字节) */
    public static final int COLUMN_SIZE = CrustMemory.COLUMN_SIZE;
    
    // ========================================================================
    // Chunk 绑定结果 (包含 Column 指针和 Section 指针数组)
    // ========================================================================
    
    /**
     * Chunk 绑定结果
     * 
     * 包含 ChunkColumn 的 MemorySegment 和所有 Section 的 MemorySegment 数组。
     * Java 调度器可直接读取 column 的 sectionStatus_[256] 缓存数组。
     */
    public record ChunkBindingResult(
        /** ChunkColumn 的 MemorySegment (2816 bytes)，用于 FFM 直接读取 sectionStatus_ */
        MemorySegment column,
        /** Section 指针数组 (64 bytes each) */
        MemorySegment[] sections,
        /** 是否从存档加载 (true) 或新创建 (false) */
        boolean loadedFromStorage
    ) {
        /** 获取 ChunkColumn 地址 */
        public long columnAddress() {
            return column != null ? column.address() : 0L;
        }
        
        /** 读取指定 Section 的缓存生成状态 (调度器用) */
        public int getCachedSectionStatus(int sectionY) {
            if (column == null) return 0;
            return CrustMemory.getCachedSectionStatus(column, sectionY);
        }
        
        /** 批量检查 Section 状态是否达到目标 */
        public boolean haveCachedStatusesReached(int minY, int maxY, int requiredStatus) {
            if (column == null) return false;
            return CrustMemory.haveCachedStatusesReached(column, minY, maxY, requiredStatus);
        }
    }
    
    // ========================================================================
    // Chunk 生命周期 API
    // ========================================================================
    
    /**
     * 确保 Column 存在，并返回 ChunkColumn 和所有 Section 指针
     * 
     * 推荐的绑定方式，返回完整的 ChunkBindingResult：
     * 1. 如果 Column 不存在，创建新的 Column
     * 2. 为每个 sectionY 创建 Section（如果不存在）
     * 3. 返回 ChunkColumn 指针 + 所有 Section 指针
     * 
     * Java 调度器可直接读取 column 的 sectionStatus_[256] 缓存数组。
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @param minSectionY 最小 Section Y（包含）
     * @param sectionCount Section 数量
     * @return ChunkBindingResult 包含 Column 和 Sections，失败返回 null
     */
    public static ChunkBindingResult bindChunk(
            int worldId, int chunkX, int chunkZ,
            int minSectionY, int sectionCount) {
        
        if (NativeLoader.isNotInitialized()) return null;
        if (sectionCount <= 0) return null;
        
        try (Arena arena = Arena.ofConfined()) {
            // 分配输出数组 (void* 指针数组)
            long ptrSize = ValueLayout.ADDRESS.byteSize();
            MemorySegment outPtrs = arena.allocate(ptrSize * sectionCount);
            
            int result = CrustNative.crust_ensureColumnAndGetSections(
                worldId, chunkX, chunkZ, minSectionY, sectionCount, outPtrs);
            
            if (result < 0) {
                LOGGER.error("[Crust] bindChunk failed for chunk [{},{}]", 
                    chunkX, chunkZ);
                return null;
            }
            
            // 获取 ChunkColumn 地址
            long columnAddr = CrustNative.crust_getChunkColumnAddress(worldId, chunkX, chunkZ);
            MemorySegment column = null;
            if (columnAddr != 0L) {
                column = MemorySegment.ofAddress(columnAddr).reinterpret(COLUMN_SIZE);
            }
            
            // 将 C 指针数组转换为 Java MemorySegment 数组
            MemorySegment[] sections = new MemorySegment[sectionCount];
            for (int i = 0; i < sectionCount; i++) {
                long addr = outPtrs.getAtIndex(ValueLayout.ADDRESS, i).address();
                if (addr != 0L) {
                    sections[i] = MemorySegment.ofAddress(addr)
                        .reinterpret(SECTION_OBJECT_SIZE);
                } else {
                    sections[i] = null;
                }
            }
            
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[Crust] bindChunk: chunk [{},{}] {} sections, column={}, result={}",
                    chunkX, chunkZ, sectionCount, 
                    columnAddr != 0L ? String.format("0x%X", columnAddr) : "null",
                    result == 1 ? "from LMDB" : "new");
            }
            
            return new ChunkBindingResult(column, sections, result == 1);
        } catch (Throwable e) {
            LOGGER.error("[Crust] bindChunk failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 确保 Column 存在，并返回所有 Section 指针
     * 
     * 用于 LevelChunk 构造时批量获取 Section 指针：
     * 1. 如果 Column 不存在，创建新的 Column
     * 2. 为每个 sectionY 创建 Section（如果不存在）
     * 3. 返回所有 Section 的指针数组
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @param minSectionY 最小 Section Y（包含）
     * @param sectionCount Section 数量
     * @return Section 指针数组 (MemorySegment[sectionCount])，失败返回 null
     *         返回的 MemorySegment 可直接传递给 Direct API
     * 
     * @deprecated 使用 {@link #bindChunk} 替代，可同时获取 ChunkColumn 指针
     */
    @Deprecated
    public static MemorySegment[] ensureColumnAndGetSections(
            int worldId, int chunkX, int chunkZ, 
            int minSectionY, int sectionCount) {
        
        ChunkBindingResult result = bindChunk(worldId, chunkX, chunkZ, minSectionY, sectionCount);
        return result != null ? result.sections() : null;
    }
    
    /**
     * 获取 ChunkColumn 的 MemorySegment (用于直接内存访问)
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return ChunkColumn 的 MemorySegment，不存在返回 null
     */
    public static MemorySegment getColumnSegment(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            long addr = CrustNative.crust_getChunkColumnAddress(worldId, chunkX, chunkZ);
            if (addr == 0L) return null;
            return MemorySegment.ofAddress(addr).reinterpret(COLUMN_SIZE);
        } catch (Throwable e) {
            return null;
        }
    }
    
    /**
     * 获取或创建 ChunkColumn 的 MemorySegment
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return ChunkColumn 的 MemorySegment
     */
    public static MemorySegment getOrCreateColumnSegment(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            long addr = CrustNative.crust_getOrCreateChunkColumnAddress(worldId, chunkX, chunkZ);
            if (addr == 0L) return null;
            return MemorySegment.ofAddress(addr).reinterpret(COLUMN_SIZE);
        } catch (Throwable e) {
            return null;
        }
    }
    
    /**
     * 检查 Column 是否已存在
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return true 如果 Column 已存在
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
     * 卸载 Chunk（不保存）
     * 
     * 释放 ChunkColumn 及其所有 Section 的内存。
     * 注意：不会保存脏数据，通常应使用 saveAndUnloadChunk。
     * 
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     */
    public static void unloadChunk(int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_unloadChunk(worldId, chunkX, chunkZ);
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[Crust] unloadChunk: [{},{}]", chunkX, chunkZ);
            }
        } catch (Throwable e) {
            LOGGER.error("[Crust] unloadChunk failed: {}", e.getMessage());
        }
    }
    
    /**
     * 保存并卸载 Chunk
     * 
     * 先保存脏数据到 LMDB，然后释放内存。
     * 这是推荐的卸载方式。
     * 
     * @param managerId RegionManager ID
     * @param worldId 世界 ID
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     */
    public static void saveAndUnloadChunk(int managerId, int worldId, int chunkX, int chunkZ) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_saveAndUnloadChunk(managerId, worldId, chunkX, chunkZ);
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[Crust] saveAndUnloadChunk: [{},{}]", chunkX, chunkZ);
            }
        } catch (Throwable e) {
            LOGGER.error("[Crust] saveAndUnloadChunk failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // Section 计数器 API (通过 Section 指针直接读取)
    // ========================================================================
    
    /**
     * 通过 Section 指针获取非空方块计数
     */
    public static int getNonEmptyCountDirect(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getNonEmptyCountDirect(section) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 通过 Section 指针获取随机刻方块计数
     */
    public static int getTickingCountDirect(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getTickingCountDirect(section) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 通过 Section 指针获取流体计数
     */
    public static int getFluidCountDirect(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getFluidCountDirect(section) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
    // ========================================================================
    // Column-based Section API (新的推荐方式)
    // 
    // 这些 API 通过 Column 指针 + sectionY 访问 Section 数据，
    // 无需 worldId 查询，Column 持有 World* 引用。
    // ========================================================================
    
    /**
     * 通过 Column 指针膨胀 Section 并返回 SectionData 指针
     * 
     * @param column Column 指针
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return SectionData 的 MemorySegment，失败返回 null
     */
    public static MemorySegment inflateColumnSection(MemorySegment column, int sectionY) {
        if (NativeLoader.isNotInitialized() || column == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_inflateColumnSection(column, sectionY);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            return ptr.reinterpret(SECTION_DATA_SIZE);
        } catch (Throwable e) {
            LOGGER.error("[Crust] inflateColumnSection failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 通过 Column 指针获取 Section 数据指针（如果已膨胀）
     * 
     * @param column Column 指针
     * @param sectionY Section Y 坐标
     * @return SectionData 的 MemorySegment，未膨胀或失败返回 null
     */
    public static MemorySegment getColumnSectionData(MemorySegment column, int sectionY) {
        if (NativeLoader.isNotInitialized() || column == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getColumnSectionData(column, sectionY);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            return ptr.reinterpret(SECTION_DATA_SIZE);
        } catch (Throwable e) {
            return null;
        }
    }
    
    /**
     * 通过 Column 指针获取方块
     * 
     * @param column Column 指针
     * @param sectionY Section Y 坐标
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int getColumnBlock(MemorySegment column, int sectionY, int x, int y, int z) {
        if (NativeLoader.isNotInitialized() || column == null) return 0;
        try {
            return CrustNative.crust_getColumnBlock(column, sectionY, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
    /**
     * 通过 Column 指针设置方块
     * 
     * @param column Column 指针
     * @param sectionY Section Y 坐标
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     * @return true 如果成功
     */
    public static boolean setColumnBlock(MemorySegment column, int sectionY, int x, int y, int z, int blockId) {
        if (NativeLoader.isNotInitialized() || column == null) return false;
        try {
            return CrustNative.crust_setColumnBlock(column, sectionY, x, y, z, (short) blockId) != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setColumnBlock failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 通过 Column 指针填充 Section
     * 
     * @param column Column 指针
     * @param sectionY Section Y 坐标
     * @param blockId BlockState ID
     * @return true 如果成功
     */
    public static boolean fillColumnSection(MemorySegment column, int sectionY, int blockId) {
        if (NativeLoader.isNotInitialized() || column == null) return false;
        try {
            return CrustNative.crust_fillColumnSection(column, sectionY, (short) blockId) != 0;
        } catch (Throwable e) {
            return false;
        }
    }
}
