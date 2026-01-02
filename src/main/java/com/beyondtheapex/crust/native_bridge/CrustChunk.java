package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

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
    
    /** Section 对象大小 (64 字节) */
    public static final int SECTION_OBJECT_SIZE = 64;
    
    /** SectionData 大小 (12416 字节) */
    public static final int SECTION_DATA_SIZE = CrustMemory.SECTION_TOTAL_SIZE;
    
    // ========================================================================
    // Chunk 生命周期 API
    // ========================================================================
    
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
     */
    public static MemorySegment[] ensureColumnAndGetSections(
            int worldId, int chunkX, int chunkZ, 
            int minSectionY, int sectionCount) {
        
        if (NativeLoader.isNotInitialized()) return null;
        if (sectionCount <= 0) return null;
        
        try (Arena arena = Arena.ofConfined()) {
            // 分配输出数组 (void* 指针数组)
            // 每个指针占 8 字节 (64位)
            long ptrSize = ValueLayout.ADDRESS.byteSize();
            MemorySegment outPtrs = arena.allocate(ptrSize * sectionCount);
            
            int result = CrustNative.crust_ensureColumnAndGetSections(
                worldId, chunkX, chunkZ, minSectionY, sectionCount, outPtrs);
            
            if (result < 0) {
                Crust.LOGGER.error("[Crust] ensureColumnAndGetSections failed for chunk [{},{}]", 
                    chunkX, chunkZ);
                return null;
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
            
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] ensureColumnAndGetSections: chunk [{},{}] {} sections, result={}",
                    chunkX, chunkZ, sectionCount, result == 1 ? "from LMDB" : "new");
            }
            
            return sections;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] ensureColumnAndGetSections failed: {}", e.getMessage());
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
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] unloadChunk: [{},{}]", chunkX, chunkZ);
            }
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] unloadChunk failed: {}", e.getMessage());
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
            if (Crust.DEBUG) {
                Crust.LOGGER.debug("[Crust] saveAndUnloadChunk: [{},{}]", chunkX, chunkZ);
            }
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] saveAndUnloadChunk failed: {}", e.getMessage());
        }
    }
    
    // ========================================================================
    // Section Direct API (通过 Section 指针直接操作，无需坐标)
    // ========================================================================
    
    /**
     * 膨胀 Section 并返回 SectionData 指针
     * 
     * 通过 Section 指针直接膨胀，不需要坐标查询。
     * 如果已经是 INFLATED 状态，直接返回 SectionData 指针。
     * 
     * @param section Section 指针（从 ensureColumnAndGetSections 获取）
     * @return SectionData 的 MemorySegment，失败返回 null
     */
    public static MemorySegment inflateSectionDirect(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_inflateSectionDirect(section);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            return ptr.reinterpret(SECTION_DATA_SIZE);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] inflateSectionDirect failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 获取 Section 的 SectionData 指针（如果已膨胀）
     * 
     * 不会触发膨胀，只返回当前状态的数据指针。
     * 
     * @param section Section 指针
     * @return SectionData 的 MemorySegment，未膨胀或失败返回 null
     */
    public static MemorySegment getSectionDataDirect(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionDataDirect(section);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            return ptr.reinterpret(SECTION_DATA_SIZE);
        } catch (Throwable e) {
            return null;
        }
    }
    
    /**
     * 通过 Section 指针写入方块
     * 
     * 自动处理 inflate（如果需要），并更新计数器。
     * 
     * @param section Section 指针
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    public static void setBlockDirect(MemorySegment section, int x, int y, int z, int blockId) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_setBlockDirect(section, x, y, z, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockDirect failed: {}", e.getMessage());
        }
    }
    
    /**
     * 通过 Section 指针读取方块
     * 
     * 对于 EMPTY/UNIFORM 状态可以快速返回，不需要 inflate。
     * 
     * @param section Section 指针
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int getBlockDirect(MemorySegment section, int x, int y, int z) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getBlockDirect(section, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }
    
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
}
