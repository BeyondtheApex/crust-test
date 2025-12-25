package com.beyondtheapex.crust.native_bridge;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Section 管理 API
 * 
 * 提供 Section 的双层架构访问（快速路径和慢速路径）。
 */
@SuppressWarnings("preview")
public class CrustSection {
    
    // Cached variadic invokers
    private static final CrustNative.crust_getSectionHeaderSize HEADER_SIZE_INVOKER = 
        CrustNative.crust_getSectionHeaderSize.makeInvoker();
    private static final CrustNative.crust_getSectionBlockDataOffset BLOCK_DATA_OFFSET_INVOKER = 
        CrustNative.crust_getSectionBlockDataOffset.makeInvoker();
    private static final CrustNative.crust_getSectionVersionOffset VERSION_OFFSET_INVOKER = 
        CrustNative.crust_getSectionVersionOffset.makeInvoker();
    private static final CrustNative.crust_getSectionDominantBiomeOffset DOMINANT_BIOME_OFFSET_INVOKER = 
        CrustNative.crust_getSectionDominantBiomeOffset.makeInvoker();
    private static final CrustNative.crust_getSectionDataCount SECTION_DATA_COUNT_INVOKER = 
        CrustNative.crust_getSectionDataCount.makeInvoker();
    
    // Cached values (lazy init)
    private static int cachedHeaderSize = -1;
    private static int cachedBlockDataOffset = -1;
    private static int cachedVersionOffset = -1;
    private static int cachedDominantBiomeOffset = -1;

    /**
     * 【快速路径】获取 Section 对象指针（轻量句柄，32 字节）
     * 
     * 这是双层架构的快速路径入口：
     * 1. 首先获取 Section* (32 字节)
     * 2. 读取 LODHeader 的 nonEmptyCount (偏移 0x02)，如果为 0 直接返回空气
     * 3. 如果需要具体方块，读取偏移 0x10 的 data_ 指针
     * 
     * Section 内存布局 (32 字节):
     *   [0x00] LODHeader       (12 字节) - 计数器等
     *   [0x0C] SectionState    (1 字节)  - 0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED
     *   [0x0D] flags           (1 字节)
     *   [0x0E] biome_palette_size (2 字节)
     *   [0x10] data_           (8 字节)  - SectionData* (仅 INFLATED 时有效)
     *   [0x18] version         (4 字节)
     *   [0x1C] dominant_biome  (2 字节)
     *   [0x1E] reserved        (2 字节)
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return Section 的 MemorySegment (64 字节)，失败返回 null
     */
    public static MemorySegment getSection(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSection(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            // Section 对象 64 字节头部
            return ptr.reinterpret(CrustMemory.SECTION_HEADER_BYTES);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSection failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * 【慢速路径】获取 SectionData 指针（完整数据，12480 字节）
     * 
     * 会自动 inflate Section 到 INFLATED 状态。
     * 
     * SectionData 内存布局:
     * - Header (64 字节): LOD, state, version, biome 等
     * - BlockData (8192 字节): 4096 个 uint16_t
     * - LightData (4096 字节): block_light + sky_light
     * 
     * 可配合 CrustMemory 工具类实现零开销的方块/光照读写。
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return SectionData 的 MemorySegment (12480 字节)，失败返回 null
     */
    public static MemorySegment getSectionData(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return null;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionData(worldId, sx, sy, sz);
            if (ptr == null || ptr.address() == 0L) {
                return null;
            }
            // 完整 SectionData
            return ptr.reinterpret(CrustMemory.SECTION_TOTAL_SIZE);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionData failed: {}", e.getMessage());
            return null;
        }
    }

    /**
     * [已废弃] 从 Section 句柄获取 SectionData
     * 
     * 注意: 此方法已废弃，因为 C++ Section 使用 data_handle_ (4字节) 而非指针。
     * 不能直接从 Java 内存读取，必须调用 C++ API。
     * 
     * @deprecated 使用 {@link #getSectionData(int, int, int, int)} 代替
     * @param section Section 的 MemorySegment (从 getSection 获取)
     * @return null (此方法已废弃)
     */
    @Deprecated
    public static MemorySegment getSectionDataFromHandle(MemorySegment section) {
        // 已废弃: C++ Section 使用 data_handle_ (4字节句柄) 而非 data_ 指针
        // 无法直接从 Java 读取，必须调用 crust_getSectionData API
        Crust.LOGGER.warn("[Crust] getSectionDataFromHandle is deprecated, use getSectionData() instead");
        return null;
    }

    /**
     * [旧 API 兼容] 获取 SectionData 原始地址
     * @deprecated 使用 {@link #getSection} (快速) 或 {@link #getSectionData} (完整)
     */
    @Deprecated
    public static long getSectionDataPtr(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return 0L;
        try {
            MemorySegment ptr = CrustNative.crust_getSectionData(worldId, sx, sy, sz);
            return ptr.address();
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getSectionDataPtr failed: {}", e.getMessage());
            return 0L;
        }
    }

    public static void loadSection(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_loadSection(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] loadSection failed: {}", e.getMessage());
        }
    }

    public static void unloadSection(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_unloadSection(worldId, sx, sy, sz);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] unloadSection failed: {}", e.getMessage());
        }
    }

    public static boolean hasSection(int worldId, int sx, int sy, int sz) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            return CrustNative.crust_hasSection(worldId, sx, sy, sz) != 0;
        } catch (Throwable e) {
            return false;
        }
    }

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

    public static int getSectionCount(int worldId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionCount(worldId);
        } catch (Throwable e) {
            return 0;
        }
    }

    public static void fillSection(int worldId, int sx, int sy, int sz, int blockId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_fillSection(worldId, sx, sy, sz, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] fillSection failed: {}", e.getMessage());
        }
    }

    /**
     * 获取 Section 用于直接读取计数器（通过 Section.lod_ 字段）
     * 
     * 现在统一使用 getSection()，通过 CrustMemory 的 SECTION_OFFSET_* 常量访问：
     * - SECTION_OFFSET_NON_EMPTY_COUNT (0x02): 非空方块计数
     * - SECTION_OFFSET_TICKING_COUNT (0x04): 随机刻方块计数
     * - SECTION_OFFSET_FLUID_COUNT (0x06): 流体计数
     * - SECTION_OFFSET_VERSION (0x14): 乐观并发版本号
     * - SECTION_OFFSET_DOMINANT_BIOME (0x18): 主导生物群系
     * 
     * 注意：SectionData 不再持有 LOD 副本，所有计数器通过 Section* 读取
     * 
     * @deprecated 使用 {@link #getSection(int, int, int, int)} 代替
     * @return MemorySegment 指向 Section (64 字节)，NULL 表示 Section 不存在
     */
    @Deprecated
    public static MemorySegment getSectionObject(int worldId, int sx, int sy, int sz) {
        // 现在返回 Section*，因为 LOD 计数器在 Section.lod_ 中
        return getSection(worldId, sx, sy, sz);
    }

    /**
     * 获取非空方块计数（兼容接口）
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
     * 获取随机刻方块计数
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
     * 获取流体计数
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
     * 获取 SectionHeader 大小（64 字节）
     */
    public static int getSectionHeaderSize() {
        if (cachedHeaderSize < 0) {
            if (NativeLoader.isNotInitialized()) return 64;  // 默认值
            try {
                cachedHeaderSize = HEADER_SIZE_INVOKER.apply();
            } catch (Throwable e) {
                cachedHeaderSize = 64;
            }
        }
        return cachedHeaderSize;
    }

    /**
     * 获取方块数据偏移量（0x40 = 64）
     */
    public static int getSectionBlockDataOffset() {
        if (cachedBlockDataOffset < 0) {
            if (NativeLoader.isNotInitialized()) return 0x40;  // 默认值
            try {
                cachedBlockDataOffset = BLOCK_DATA_OFFSET_INVOKER.apply();
            } catch (Throwable e) {
                cachedBlockDataOffset = 0x40;
            }
        }
        return cachedBlockDataOffset;
    }

    /**
     * 获取版本号偏移量（0x24 = 36）
     */
    public static int getSectionVersionOffset() {
        if (cachedVersionOffset < 0) {
            if (NativeLoader.isNotInitialized()) return 0x24;  // 默认值
            try {
                cachedVersionOffset = VERSION_OFFSET_INVOKER.apply();
            } catch (Throwable e) {
                cachedVersionOffset = 0x24;
            }
        }
        return cachedVersionOffset;
    }

    /**
     * 获取主导 Biome ID 偏移量（0x28 = 40）
     */
    public static int getSectionDominantBiomeOffset() {
        if (cachedDominantBiomeOffset < 0) {
            if (NativeLoader.isNotInitialized()) return 0x28;  // 默认值
            try {
                cachedDominantBiomeOffset = DOMINANT_BIOME_OFFSET_INVOKER.apply();
            } catch (Throwable e) {
                cachedDominantBiomeOffset = 0x28;
            }
        }
        return cachedDominantBiomeOffset;
    }

    /**
     * 开始写入 Section（乐观并发控制）
     * 调用后版本号变为奇数，表示正在写入
     */
    public static void sectionBeginWrite(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_sectionBeginWrite(section);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] sectionBeginWrite failed: {}", e.getMessage());
        }
    }

    /**
     * 结束写入 Section（乐观并发控制）
     * 调用后版本号变为偶数，表示数据稳定
     */
    public static void sectionEndWrite(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_sectionEndWrite(section);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] sectionEndWrite failed: {}", e.getMessage());
        }
    }

    /**
     * 获取 Section 版本号
     * - 奇数：正在写入中（数据可能不一致）
     * - 偶数：数据稳定
     */
    public static int getSectionVersion(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getSectionVersion(section);
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 设置 Section 的主导 Biome ID
     */
    public static void setSectionDominantBiome(MemorySegment section, short biomeId) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_setSectionDominantBiome(section, biomeId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionDominantBiome failed: {}", e.getMessage());
        }
    }

    /**
     * 获取 Section 的主导 Biome ID
     */
    public static short getSectionDominantBiome(MemorySegment section) {
        if (NativeLoader.isNotInitialized() || section == null) return 0;
        try {
            return CrustNative.crust_getSectionDominantBiome(section);
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 设置 Section 的 Biome 调色板大小
     * - 1: 单一 biome，可直接读 dominant_biome_id
     * - >1: 多 biome，需要通过 complex_id 查找
     */
    public static void setSectionBiomePaletteSize(MemorySegment section, short size) {
        if (NativeLoader.isNotInitialized() || section == null) return;
        try {
            CrustNative.crust_setSectionBiomePaletteSize(section, size);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setSectionBiomePaletteSize failed: {}", e.getMessage());
        }
    }

    /**
     * 获取 Section 的安全句柄
     * 
     * 句柄机制比裸指针更安全：
     * - 自动检测过期句柄
     * - 防止悬垂指针崩溃
     * 
     * @param worldId 世界 ID
     * @param sx Section X 坐标
     * @param sy Section Y 坐标
     * @param sz Section Z 坐标
     * @return Section 句柄，失败返回 -1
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
     * 检查句柄是否仍然有效
     * @param handle Section 句柄
     * @return 是否有效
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
     * 通过句柄读取方块
     * @param handle Section 句柄
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int getBlockByHandle(int handle, int x, int y, int z) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getBlockByHandle(handle, x, y, z) & 0xFFFF;
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 通过句柄写入方块
     * @param handle Section 句柄
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    public static void setBlockByHandle(int handle, int x, int y, int z, int blockId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_setBlockByHandle(handle, x, y, z, (short) blockId);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] setBlockByHandle failed: {}", e.getMessage());
        }
    }

    /**
     * 释放句柄
     * @param handle Section 句柄
     */
    public static void releaseHandle(int handle) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_releaseHandle(handle);
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] releaseHandle failed: {}", e.getMessage());
        }
    }

    /**
     * 批量读取 Section 原始数据
     * @param handle Section 句柄
     * @param outData 输出缓冲区 (4096 个 short)
     * @return 是否成功
     */
    public static boolean getRawSectionData(int handle, short[] outData) {
        if (NativeLoader.isNotInitialized() || outData == null || outData.length != 4096) return false;
        
        try (Arena tempArena = Arena.ofConfined()) {
            MemorySegment dataSegment = FFMCompat.allocateShortArray(tempArena, 4096);
            
            int result = CrustNative.crust_getRawSectionData(handle, dataSegment);
            if (result == 0) return false;
            
            // 复制数据到 Java 数组
            for (int i = 0; i < 4096; i++) {
                outData[i] = FFMCompat.getShortAt(dataSegment, i);
            }
            return true;
        } catch (Throwable e) {
            Crust.LOGGER.error("[Crust] getRawSectionData failed: {}", e.getMessage());
            return false;
        }
    }

    /**
     * 获取各状态的 Section 数量
     * @param state 0=EMPTY, 1=UNIFORM, 2=LOD_ONLY, 3=INFLATED
     */
    public static long getSectionsByState(int state) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getSectionsByState(state);
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取当前 SectionData 分配数量
     */
    public static long getSectionDataCount() {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return SECTION_DATA_COUNT_INVOKER.apply();
        } catch (Throwable e) {
            return 0;
        }
    }

    /**
     * 获取 Section 方块光照数据指针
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
     * 获取 Section 天空光照数据指针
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
