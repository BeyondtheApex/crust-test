package com.beyondtheapex.crust.bridge.native_bridge;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * Crust 内存直接访问工具
 * 
 * 提供零 JNI 开销的方块数据读写。
 * 用于在热路径上直接操作 C++ Section 内存。
 * 
 * SectionData 内存布局 (128字节对齐，总大小 12416 字节):
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ SectionHeader (128 字节，包含 Biome 数据)                        │
 * │  [0x00] state              (1 字节)  - SectionState             │
 * │  [0x01] flags              (1 字节)  - 标志位                   │
 * │  [0x02] biome_palette_size (2 字节)  - 生物群系调色板大小        │
 * │  [0x04] complex_id         (4 字节)  - 复杂数据索引             │
 * │  [0x08] light_flags        (1 字节)  - 光照标志                 │
 * │  [0x09] sky_light_valid    (1 字节)  - 天空光有效               │
 * │  [0x0A] block_light_valid  (1 字节)  - 方块光有效               │
 * │  [0x0B] biome_flags        (1 字节)  - Biome 标志位             │
 * │  [0x0C] timestamp          (8 字节)  - 最后修改时间戳            │
 * │  [0x14] checksum           (4 字节)  - 数据校验和               │
 * │  [0x18] version            (4 字节)  - 乐观并发版本号 (atomic)  │
 * │  [0x1C] dominant_biome_id  (2 字节)  - 主导生物群系 ID          │
 * │  [0x1E] reserved           (2 字节)  - 保留                     │
 * │  [0x20] biome_indices[64]  (64 字节) - Biome 采样点索引          │
 * │  [0x60] biome_palette[16]  (32 字节) - Biome 调色板 (uint16_t)  │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ BlockData (8192 字节 = 4096 × uint16_t)                         │
 * │  [0x80 - 0x207F] 方块状态ID数组，Y-Z-X 排列                      │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ LightData (4096 字节 = 2 × 2048)                                │
 * │  [0x2080 - 0x287F] BlockLight (2048 字节，nibble)               │
 * │  [0x2880 - 0x307F] SkyLight   (2048 字节，nibble)               │
 * └─────────────────────────────────────────────────────────────────┘
 * 
 * 乐观并发控制使用方式:
 *   读取: v1 = readVersion(); 读取数据; v2 = readVersion();
 *         if (v1 == v2 && (v1 & 1) == 0) 读取成功
 * 
 * 兼容性说明：
 * - 所有使用的 API (ofAddress, reinterpret, getAtIndex, setAtIndex) 
 *   在 Java 21 和 22+ 之间完全相同，无需兼容层处理
 */
@SuppressWarnings("preview")
public class CrustMemory {
    
    // ========================================================================
    // Section 布局常量
    // ========================================================================
    
    public static final int SECTION_SIZE = 16;
    public static final int SECTION_VOLUME = 16 * 16 * 16; // 4096
    public static final int SECTION_BYTES = SECTION_VOLUME * 2; // 8192 bytes (blocks)
    
    // ========================================================================
    // Section 对象布局（64 字节头部）
    // ========================================================================
    
    /** Section 对象头部大小 (C++ sizeof 对齐后) */
    public static final int SECTION_HEADER_BYTES = 64;
    
    /** 
     * Section 对象内偏移量
     * 
     * C++ Section 布局:
     * [0x00] LODHeader       (12 字节) - Java 可直接读取
     * [0x0C] SectionState    (1 字节)
     * [0x0D] flags           (1 字节)
     * [0x0E] biome_palette_size (2 字节)
     * [0x10] data_handle_    (4 字节) - SectionData 句柄 (非指针!)
     * [0x14] version         (4 字节) - 乐观并发版本号
     * [0x18] dominant_biome  (2 字节)
     * [0x1A] generation_status (1 字节) - 生成状态
     * [0x1B] task_type       (1 字节) - VE 分类任务类型
     * [0x1C] unified_complex_id (4 字节)
     * [0x20] reserved2       (32 字节)
     */
    public static final int SECTION_OFFSET_LOD_HEADER = 0x00;       // LODHeader (12 字节)
    public static final int SECTION_OFFSET_NON_EMPTY_COUNT = 0x02;  // LODHeader.nonEmptyCount (short)
    public static final int SECTION_OFFSET_TICKING_COUNT = 0x04;    // LODHeader.tickingCount (short)
    public static final int SECTION_OFFSET_FLUID_COUNT = 0x06;      // LODHeader.fluidCount (short)
    public static final int SECTION_OFFSET_STATE = 0x0C;            // SectionState (1 字节)
    public static final int SECTION_OFFSET_FLAGS = 0x0D;            // flags (1 字节)
    public static final int SECTION_OFFSET_BIOME_PALETTE_SIZE = 0x0E; // (2 字节)
    public static final int SECTION_OFFSET_DATA_HANDLE = 0x10;      // data_handle_ (4 字节句柄，非指针!)
    public static final int SECTION_OFFSET_VERSION = 0x14;          // version (4 字节)
    public static final int SECTION_OFFSET_DOMINANT_BIOME = 0x18;   // (2 字节)
    public static final int SECTION_OFFSET_GENERATION_STATUS = 0x1A; // (1 字节) - 生成状态
    public static final int SECTION_OFFSET_TASK_TYPE = 0x1B;        // (1 字节) - VE 分类任务类型
    public static final int SECTION_OFFSET_UNIFIED_COMPLEX_ID = 0x1C; // (4 字节)
    
    /**
     * SectionTaskType 枚举值 (对应 C++ SectionTaskType)
     * 由 VE 分类后写入 Section 的 [0x1B] 位置
     */
    public static final int TASK_TYPE_UNCLASSIFIED = 0;       // 未分类，需要触发 VE
    public static final int TASK_TYPE_SKY = 1;                // 天空区域，跳过 NOISE
    public static final int TASK_TYPE_DEEP_UNDERGROUND = 2;   // 深层地下，简化 Aquifer
    public static final int TASK_TYPE_SURFACE_NORMAL = 3;     // 表面区域，完整处理
    public static final int TASK_TYPE_SURFACE_STRUCT = 4;     // 表面 + 结构
    public static final int TASK_TYPE_UNDERGROUND_STRUCT = 5; // 地下 + 结构
    
    /** SectionState 枚举值 */
    public static final int STATE_EMPTY = 0;
    public static final int STATE_UNIFORM = 1;
    public static final int STATE_LOD_ONLY = 2;
    public static final int STATE_INFLATED = 3;
    
    /** 
     * Section flags 标志位常量 (对应 C++ Section::FLAG_*)
     * 存储在 Section 对象的 [0x0D] 位置
     */
    public static final int FLAG_UNSAVED = 0x01;            // 需要保存到磁盘
    public static final int FLAG_NEEDS_LIGHT_UPDATE = 0x02; // 需要光照更新
    public static final int FLAG_LIGHT_INITIALIZED = 0x04;  // 光照已由引擎初始化
    
    // ========================================================================
    // SectionData 布局（12KB 完整数据，慢速路径）
    // ========================================================================
    
    // SectionData.Header 偏移量（与 SectionHeader 结构对应，128 字节）
    public static final int OFFSET_STATE = 0x00;
    public static final int OFFSET_FLAGS = 0x01;
    public static final int OFFSET_BIOME_PALETTE_SIZE = 0x02;
    public static final int OFFSET_COMPLEX_ID = 0x04;
    public static final int OFFSET_LIGHT_FLAGS = 0x08;
    public static final int OFFSET_SKY_LIGHT_VALID = 0x09;
    public static final int OFFSET_BLOCK_LIGHT_VALID = 0x0A;
    public static final int OFFSET_BIOME_FLAGS = 0x0B;
    public static final int OFFSET_TIMESTAMP = 0x0C;
    public static final int OFFSET_CHECKSUM = 0x14;
    public static final int OFFSET_VERSION = 0x18;            // 乐观并发版本号
    public static final int OFFSET_DOMINANT_BIOME_ID = 0x1C;  // 主导 biome
    public static final int OFFSET_RESERVED = 0x1E;
    
    // Header 内 Biome 数据偏移（已合并到 Header 中）
    public static final int OFFSET_BIOME_INDICES = 0x20;      // biome_indices[64]
    public static final int OFFSET_BIOME_PALETTE = 0x60;      // biome_palette[16] (uint16_t)
    
    // 数据区偏移量（从 Header 后开始）
    public static final int OFFSET_BLOCK_DATA = 0x80;         // 128 字节
    public static final int OFFSET_BLOCK_LIGHT = 0x2080;      // 128 + 8192
    public static final int OFFSET_SKY_LIGHT = 0x2880;        // 128 + 8192 + 2048
    
    // Biome 常量
    public static final int BIOME_SAMPLE_COUNT = 64;          // 4x4x4
    public static final int BIOME_PALETTE_MAX_SIZE = 16;
    
    // SectionData 总大小（节省 64 字节）
    public static final int SECTION_HEADER_SIZE = 128;
    public static final int SECTION_TOTAL_SIZE = 12416;       // 128 + 8192 + 4096
    
    // ========================================================================
    // 高度图布局常量
    // ========================================================================
    
    /** 高度图数据总大小 (4 类型 × 256 位置 × 2 字节) */
    public static final int HEIGHTMAP_DATA_SIZE = 2048;
    
    /** 每种高度图类型的大小 (256 × int16_t) */
    public static final int HEIGHTMAP_TYPE_SIZE = 512;
    
    /** 高度图每种类型的偏移量 (类型 × 512) */
    public static final int HEIGHTMAP_OFFSET_WORLD_SURFACE = 0x000;         // 类型 0
    public static final int HEIGHTMAP_OFFSET_MOTION_BLOCKING = 0x200;       // 类型 1
    public static final int HEIGHTMAP_OFFSET_OCEAN_FLOOR = 0x400;           // 类型 2
    public static final int HEIGHTMAP_OFFSET_MOTION_BLOCKING_NO_LEAVES = 0x600; // 类型 3
    
    /** 高度图位置数量 (16 × 16) */
    public static final int HEIGHTMAP_POSITIONS = 256;
    
    // ========================================================================
    // ChunkColumn 布局常量 (4608 bytes, 64-byte aligned)
    // 
    // 所有偏移量常量由 jextract 从 C++ 头文件生成，使用 CrustNative.CRUST_COLUMN_OFFSET_*
    // ========================================================================
    
    /** ChunkColumn 总大小 (包含 sectionHandles_ 和 sectionStatus_ 缓存) */
    public static final int COLUMN_SIZE = CrustNative.CRUST_COLUMN_SIZE();
    
    /** ChunkColumn 内偏移量 (备注用，实际读取使用 CrustNative.CRUST_COLUMN_OFFSET_*) */
    // 注意: 第一个成员是 World* world_ 指针 (8 bytes)，FFM 不应访问
    // world_                 : 偏移 0,    8 bytes (World* 指针)
    // existsMask_[4]         : 偏移 8,    32 bytes (uint64_t[4])
    // nonEmptyMask_[4]       : 偏移 40,   32 bytes (uint64_t[4])
    // coarseExistMask_[4]    : 偏移 72,   32 bytes (uint64_t[4]) [VE 预计算结果]
    // sectionHandles_[256]   : 偏移 104,  1024 bytes (uint32_t 内联句柄数组，支持跨进程共享)
    // chunkX_, chunkZ_       : 偏移 1128, 8 bytes
    // sectionCount_          : 偏移 1136, 2 bytes
    // heightmapData_         : 偏移 1152, 2048 bytes (alignas(64))
    // surfaceSectionY_       : 偏移 3200, 256 bytes
    // needsGenerationMask_   : 偏移 3456, 32 bytes
    // completedMask_         : 偏移 3488, 32 bytes
    // phaseAComputed_        : 偏移 3520, 1 byte
    // veComputed_            : 偏移 3521, 1 byte
    // sectionStatus_[256]    : 偏移 3584, 256 bytes (alignas(64))
    // --- GPU 延遲釋放字段 (偏移 4544, 64 bytes aligned padding) ---
    // gpuInflightCount_      : 偏移 4544, 4 bytes (atomic<uint32_t>)
    // poolHandle_            : 偏移 4548, 4 bytes (uint32_t)
    // deferredRelease_       : 偏移 4552, 1 byte  (atomic<bool>)

    /** GPU 延遲釋放: gpuInflightCount 偏移量 */
    public static final long COLUMN_OFFSET_GPU_INFLIGHT_COUNT =
            CrustNative.CRUST_COLUMN_OFFSET_GPU_INFLIGHT_COUNT();
    /** GPU 延遲釋放: poolHandle 偏移量 */
    public static final long COLUMN_OFFSET_POOL_HANDLE =
            CrustNative.CRUST_COLUMN_OFFSET_POOL_HANDLE();
    
    // ========================================================================
    // Section 生成状态常量 (对应 C++ GenerationStatus 枚举)
    // BIOMES 已合并到 NOISE — GPU 一次性处理 biomes + noise
    // ========================================================================
    
    public static final int GEN_STATUS_EMPTY = 0;
    public static final int GEN_STATUS_STRUCTURE_STARTS = 1;
    public static final int GEN_STATUS_STRUCTURE_REFERENCES = 2;
    public static final int GEN_STATUS_NOISE = 3;
    public static final int GEN_STATUS_SURFACE = 4;
    public static final int GEN_STATUS_CARVERS = 5;
    public static final int GEN_STATUS_FEATURES = 6;
    public static final int GEN_STATUS_INITIALIZE_LIGHT = 7;
    public static final int GEN_STATUS_LIGHT = 8;
    public static final int GEN_STATUS_SPAWN = 9;
    public static final int GEN_STATUS_FULL = 10;

    /**
     * 计算方块在 Section 内的索引
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return 索引 (0-4095)
     */
    public static int getIndex(int x, int y, int z) {
        return (y << 8) | (z << 4) | x;
    }
    
    /**
     * 从 SectionData 原生指针创建 MemorySegment
     * 
     * 现在返回完整的 SectionData (12480 字节)，包含 Header + BlockData + LightData + BiomeData
     * 
     * @param address C++ 返回的 SectionData 指针地址
     * @return 可用于读写整个 SectionData 的 MemorySegment
     */
    public static MemorySegment fromAddress(long address) {
        if (address == 0L) {
            return null;
        }
        // 创建一个覆盖整个 SectionData 的 MemorySegment
        return MemorySegment.ofAddress(address).reinterpret(SECTION_TOTAL_SIZE);
    }
    
    /**
     * 从高度图数据原生指针创建 MemorySegment
     * 
     * 返回可用于直接读取全部 4 种高度图的 MemorySegment (2048 字节)。
     * 
     * @param address C++ 返回的高度图数据指针地址 (来自 CrustNative.getHeightmapDataPtr)
     * @return 可用于读写高度图数据的 MemorySegment，地址无效返回 null
     * 
     * @see #readHeightmapValue(MemorySegment, int, int, int) 读取高度值
     */
    public static MemorySegment fromHeightmapAddress(long address) {
        if (address == 0L) {
            return null;
        }
        return MemorySegment.ofAddress(address).reinterpret(HEIGHTMAP_DATA_SIZE);
    }
    
    /**
     * 计算高度图位置索引
     * @param localX 区块内 X (0-15)
     * @param localZ 区块内 Z (0-15)
     * @return 索引 (0-255)
     */
    public static int getHeightmapIndex(int localX, int localZ) {
        return (localZ << 4) | localX;
    }
    
    /**
     * 直接读取高度图值 (零 JNI 开销)
     * @param heightmapData 高度图数据 MemorySegment (来自 fromHeightmapAddress)
     * @param type 高度图类型 (0-3)
     * @param localX 区块内 X (0-15)
     * @param localZ 区块内 Z (0-15)
     * @return 高度值 (int16_t)
     */
    public static short readHeightmapValue(MemorySegment heightmapData, int type, int localX, int localZ) {
        int index = getHeightmapIndex(localX, localZ);
        long offset = (long) type * HEIGHTMAP_TYPE_SIZE + (long) index * 2;
        return heightmapData.get(ValueLayout.JAVA_SHORT, offset);
    }
    
    /**
     * 直接读取高度图值 (使用预计算索引)
     * @param heightmapData 高度图数据 MemorySegment
     * @param type 高度图类型 (0-3)
     * @param index 位置索引 (0-255)
     * @return 高度值 (int16_t)
     */
    public static short readHeightmapValue(MemorySegment heightmapData, int type, int index) {
        long offset = (long) type * HEIGHTMAP_TYPE_SIZE + (long) index * 2;
        return heightmapData.get(ValueLayout.JAVA_SHORT, offset);
    }
    
    // ========================================================================
    // 乐观并发控制
    // ========================================================================
    
    /**
     * 读取版本号（用于乐观并发控制）
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @return 版本号（奇数=写入中，偶数=稳定）
     */
    public static int readVersion(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_INT, OFFSET_VERSION);
    }
    
    /**
     * 检查版本号是否稳定（偶数）
     */
    public static boolean isVersionStable(int version) {
        return (version & 1) == 0;
    }
    
    // ========================================================================
    // 方块读写（基于完整 SectionData 指针）
    // ========================================================================
    
    /**
     * 直接读取方块 ID (零 JNI 开销)
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int readBlockId(MemorySegment sectionData, int x, int y, int z) {
        int index = getIndex(x, y, z);
        long offset = OFFSET_BLOCK_DATA + (long) index * 2;
        return sectionData.get(ValueLayout.JAVA_SHORT, offset) & 0xFFFF;
    }
    
    /**
     * 直接读取方块 ID (使用预计算索引)
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param index 方块索引 (0-4095)
     * @return BlockState ID
     */
    public static int readBlockId(MemorySegment sectionData, int index) {
        long offset = OFFSET_BLOCK_DATA + (long) index * 2;
        return sectionData.get(ValueLayout.JAVA_SHORT, offset) & 0xFFFF;
    }
    
    /**
     * 直接写入方块 ID (零 JNI 开销)
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    public static void writeBlockId(MemorySegment sectionData, int x, int y, int z, int blockId) {
        int index = getIndex(x, y, z);
        long offset = OFFSET_BLOCK_DATA + (long) index * 2;
        sectionData.set(ValueLayout.JAVA_SHORT, offset, (short) blockId);
    }
    
    /**
     * 直接写入方块 ID (使用预计算索引)
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param index 方块索引 (0-4095)
     * @param blockId BlockState ID
     */
    public static void writeBlockId(MemorySegment sectionData, int index, int blockId) {
        long offset = OFFSET_BLOCK_DATA + (long) index * 2;
        sectionData.set(ValueLayout.JAVA_SHORT, offset, (short) blockId);
    }
    
    /**
     * 批量读取整个 Section 的方块数据
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param outArray 输出数组 (长度必须为 4096)
     */
    public static void readAllBlocks(MemorySegment sectionData, short[] outArray) {
        if (outArray.length != SECTION_VOLUME) {
            throw new IllegalArgumentException("Array must be exactly 4096 elements");
        }
        for (int i = 0; i < SECTION_VOLUME; i++) {
            long offset = OFFSET_BLOCK_DATA + (long) i * 2;
            outArray[i] = sectionData.get(ValueLayout.JAVA_SHORT, offset);
        }
    }
    
    /**
     * 批量写入整个 Section 的方块数据
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param data 输入数组 (长度必须为 4096)
     */
    public static void writeAllBlocks(MemorySegment sectionData, short[] data) {
        if (data.length != SECTION_VOLUME) {
            throw new IllegalArgumentException("Array must be exactly 4096 elements");
        }
        for (int i = 0; i < SECTION_VOLUME; i++) {
            long offset = OFFSET_BLOCK_DATA + (long) i * 2;
            sectionData.set(ValueLayout.JAVA_SHORT, offset, data[i]);
        }
    }
    
    /**
     * 用指定 ID 填充整个 Section
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @param blockId BlockState ID
     */
    public static void fillSection(MemorySegment sectionData, int blockId) {
        short id = (short) blockId;
        for (int i = 0; i < SECTION_VOLUME; i++) {
            long offset = OFFSET_BLOCK_DATA + (long) i * 2;
            sectionData.set(ValueLayout.JAVA_SHORT, offset, id);
        }
    }
    
    /**
     * 检查 Section 是否全为空气 (ID = 0)
     * @param sectionData 完整 SectionData 的 MemorySegment
     * @return 是否全为空气
     */
    public static boolean isEmpty(MemorySegment sectionData) {
        for (int i = 0; i < SECTION_VOLUME; i++) {
            long offset = OFFSET_BLOCK_DATA + (long) i * 2;
            if (sectionData.get(ValueLayout.JAVA_SHORT, offset) != 0) {
                return false;
            }
        }
        return true;
    }
    
    // ========================================================================
    // Header 字段读取
    // ========================================================================
    
    /**
     * 读取非空方块计数 (通过 Section* 读取，不是 SectionData*)
     * @deprecated 使用 SECTION_OFFSET_NON_EMPTY_COUNT 从 Section* 读取
     */
    @Deprecated
    public static int readNonEmptyCount(MemorySegment section) {
        return section.get(ValueLayout.JAVA_SHORT, SECTION_OFFSET_NON_EMPTY_COUNT) & 0xFFFF;
    }
    
    /**
     * 读取随机刻方块计数 (通过 Section* 读取，不是 SectionData*)
     * @deprecated 使用 SECTION_OFFSET_TICKING_COUNT 从 Section* 读取
     */
    @Deprecated
    public static int readTickingCount(MemorySegment section) {
        return section.get(ValueLayout.JAVA_SHORT, SECTION_OFFSET_TICKING_COUNT) & 0xFFFF;
    }
    
    /**
     * 读取流体计数 (通过 Section* 读取，不是 SectionData*)
     * @deprecated 使用 SECTION_OFFSET_FLUID_COUNT 从 Section* 读取
     */
    @Deprecated
    public static int readFluidCount(MemorySegment section) {
        return section.get(ValueLayout.JAVA_SHORT, SECTION_OFFSET_FLUID_COUNT) & 0xFFFF;
    }
    
    /**
     * 读取 Section 状态
     */
    public static int readState(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_BYTE, OFFSET_STATE) & 0xFF;
    }
    
    /**
     * 读取主导生物群系 ID
     */
    public static int readDominantBiome(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_SHORT, OFFSET_DOMINANT_BIOME_ID) & 0xFFFF;
    }
    
    // ========================================================================
    // Section Flags 读写 (通过 Section* 指针，不是 SectionData*)
    // ========================================================================
    
    /**
     * 读取 Section 的 flags 字节
     * @param section Section* 指针的 MemorySegment
     * @return flags 字节 (0-255)
     */
    public static int readSectionFlags(MemorySegment section) {
        return section.get(ValueLayout.JAVA_BYTE, SECTION_OFFSET_FLAGS) & 0xFF;
    }
    
    /**
     * 写入 Section 的 flags 字节
     * @param section Section* 指针的 MemorySegment
     * @param flags flags 值 (0-255)
     */
    public static void writeSectionFlags(MemorySegment section, int flags) {
        section.set(ValueLayout.JAVA_BYTE, SECTION_OFFSET_FLAGS, (byte) flags);
    }
    
    /**
     * 检查 Section 是否需要保存 (FLAG_UNSAVED)
     * @param section Section* 指针的 MemorySegment
     * @return true 如果需要保存
     */
    public static boolean isSectionUnsaved(MemorySegment section) {
        return (readSectionFlags(section) & FLAG_UNSAVED) != 0;
    }
    
    /**
     * 标记 Section 需要保存
     * @param section Section* 指针的 MemorySegment
     */
    public static void markSectionUnsaved(MemorySegment section) {
        int flags = readSectionFlags(section);
        writeSectionFlags(section, flags | FLAG_UNSAVED);
    }
    
    /**
     * 清除 Section 的保存标记
     * @param section Section* 指针的 MemorySegment
     */
    public static void clearSectionUnsaved(MemorySegment section) {
        int flags = readSectionFlags(section);
        writeSectionFlags(section, flags & ~FLAG_UNSAVED);
    }
    
    // ========================================================================
    // 直接偏移量读写 (用于 Header 字段)
    // ========================================================================
    
    /**
     * 从指定偏移量读取 short (int16_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @return short 值
     */
    public static short readShortDirect(MemorySegment segment, long offset) {
        return segment.get(ValueLayout.JAVA_SHORT, offset);
    }
    
    /**
     * 向指定偏移量写入 short (int16_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @param value short 值
     */
    public static void writeShortDirect(MemorySegment segment, long offset, short value) {
        segment.set(ValueLayout.JAVA_SHORT, offset, value);
    }
    
    /**
     * 从指定偏移量读取 int (int32_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @return int 值
     */
    public static int readIntDirect(MemorySegment segment, long offset) {
        return segment.get(ValueLayout.JAVA_INT, offset);
    }
    
    /**
     * 向指定偏移量写入 int (int32_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @param value int 值
     */
    public static void writeIntDirect(MemorySegment segment, long offset, int value) {
        segment.set(ValueLayout.JAVA_INT, offset, value);
    }
    
    /**
     * 从指定偏移量读取 byte (int8_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @return byte 值
     */
    public static byte readByteDirect(MemorySegment segment, long offset) {
        return segment.get(ValueLayout.JAVA_BYTE, offset);
    }
    
    /**
     * 向指定偏移量写入 byte (int8_t)
     * @param segment MemorySegment
     * @param offset 字节偏移量
     * @param value byte 值
     */
    public static void writeByteDirect(MemorySegment segment, long offset, byte value) {
        segment.set(ValueLayout.JAVA_BYTE, offset, value);
    }
    
    // ========================================================================
    // 光照读写
    // ========================================================================
    
    /**
     * 读取方块光照 (0-15)
     */
    public static int readBlockLight(MemorySegment sectionData, int x, int y, int z) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        long offset = OFFSET_BLOCK_LIGHT + byteIdx;
        int value = sectionData.get(ValueLayout.JAVA_BYTE, offset) & 0xFF;
        return (value >> (nibbleIdx * 4)) & 0x0F;
    }
    
    /**
     * 写入方块光照 (0-15)
     */
    public static void writeBlockLight(MemorySegment sectionData, int x, int y, int z, int level) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        long offset = OFFSET_BLOCK_LIGHT + byteIdx;
        int current = sectionData.get(ValueLayout.JAVA_BYTE, offset) & 0xFF;
        int mask = 0x0F << (nibbleIdx * 4);
        int newVal = (current & ~mask) | ((level & 0x0F) << (nibbleIdx * 4));
        sectionData.set(ValueLayout.JAVA_BYTE, offset, (byte) newVal);
    }
    
    /**
     * 读取天空光照 (0-15)
     */
    public static int readSkyLight(MemorySegment sectionData, int x, int y, int z) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        long offset = OFFSET_SKY_LIGHT + byteIdx;
        int value = sectionData.get(ValueLayout.JAVA_BYTE, offset) & 0xFF;
        return (value >> (nibbleIdx * 4)) & 0x0F;
    }
    
    /**
     * 写入天空光照 (0-15)
     */
    public static void writeSkyLight(MemorySegment sectionData, int x, int y, int z, int level) {
        int idx = getIndex(x, y, z);
        int byteIdx = idx >> 1;
        int nibbleIdx = idx & 1;
        long offset = OFFSET_SKY_LIGHT + byteIdx;
        int current = sectionData.get(ValueLayout.JAVA_BYTE, offset) & 0xFF;
        int mask = 0x0F << (nibbleIdx * 4);
        int newVal = (current & ~mask) | ((level & 0x0F) << (nibbleIdx * 4));
        sectionData.set(ValueLayout.JAVA_BYTE, offset, (byte) newVal);
    }
    
    // ========================================================================
    // Biome 访问 - 4x4x4 网格 (64 个样本)
    // ========================================================================
    
    /**
     * 计算 Biome 索引 (4x4x4 网格)
     * 
     * Minecraft 的 Biome 存储使用 4x4x4 的降采样：
     * - 每个 Section (16³) 包含 4³ = 64 个 Biome 样本
     * - bx, by, bz 范围: 0-3
     * 
     * @param bx Biome X (0-3)
     * @param by Biome Y (0-3)
     * @param bz Biome Z (0-3)
     * @return Biome 索引 (0-63)
     */
    public static int getBiomeIndex(int bx, int by, int bz) {
        return (by << 4) | (bz << 2) | bx;  // y * 16 + z * 4 + x
    }
    
    /**
     * 从方块坐标转换为 Biome 网格坐标
     * 
     * @param blockCoord 方块坐标 (0-15)
     * @return Biome 网格坐标 (0-3)
     */
    public static int blockToBiomeCoord(int blockCoord) {
        return blockCoord >> 2;  // 除以 4
    }
    
    /**
     * 读取 Biome ID (通过 4x4x4 网格坐标)
     * 
     * @param sectionData SectionData MemorySegment
     * @param bx Biome X (0-3)
     * @param by Biome Y (0-3)
     * @param bz Biome Z (0-3)
     * @return Biome ID
     */
    public static int readBiomeId(MemorySegment sectionData, int bx, int by, int bz) {
        int biomeIdx = getBiomeIndex(bx, by, bz);
        // 读取 biome_indices[biomeIdx] (uint8_t)
        int paletteIdx = sectionData.get(ValueLayout.JAVA_BYTE, OFFSET_BIOME_INDICES + biomeIdx) & 0xFF;
        // 读取 biome_palette[paletteIdx] (uint16_t)
        return sectionData.get(ValueLayout.JAVA_SHORT, OFFSET_BIOME_PALETTE + paletteIdx * 2) & 0xFFFF;
    }
    
    /**
     * 读取 Biome ID (通过方块坐标，自动转换)
     * 
     * @param sectionData SectionData MemorySegment
     * @param x 方块 X (0-15)
     * @param y 方块 Y (0-15)
     * @param z 方块 Z (0-15)
     * @return Biome ID
     */
    public static int readBiomeIdByBlockCoord(MemorySegment sectionData, int x, int y, int z) {
        return readBiomeId(sectionData, blockToBiomeCoord(x), blockToBiomeCoord(y), blockToBiomeCoord(z));
    }
    
    /**
     * 读取 Biome 调色板索引 (用于高级操作)
     * 
     * @param sectionData SectionData MemorySegment
     * @param bx Biome X (0-3)
     * @param by Biome Y (0-3)
     * @param bz Biome Z (0-3)
     * @return 调色板索引 (0-15)
     */
    public static int readBiomePaletteIndex(MemorySegment sectionData, int bx, int by, int bz) {
        int biomeIdx = getBiomeIndex(bx, by, bz);
        return sectionData.get(ValueLayout.JAVA_BYTE, OFFSET_BIOME_INDICES + biomeIdx) & 0xFF;
    }
    
    /**
     * 读取 Biome 调色板大小
     * 
     * @param sectionData SectionData MemorySegment
     * @return 调色板大小 (1-16)
     */
    public static int readBiomePaletteSize(MemorySegment sectionData) {
        // biome_flags 的低 4 位存储 palette_size
        int flags = sectionData.get(ValueLayout.JAVA_BYTE, OFFSET_BIOME_FLAGS) & 0xFF;
        return flags & 0x0F;
    }
    
    /**
     * 检查 Section 是否只有一种 Biome
     * 如果是，可以直接从 Header 读取 dominant_biome_id
     * 
     * @param sectionData SectionData MemorySegment
     * @return true = 单一 Biome, false = 多 Biome
     */
    public static boolean isSingleBiome(MemorySegment sectionData) {
        return readBiomePaletteSize(sectionData) == 1;
    }
    
    /**
     * 快速读取 Biome ID (利用单一 Biome 优化)
     * 
     * 如果 Section 只有一种 Biome，直接读取 Header 避免内存访问
     * 
     * @param sectionData SectionData MemorySegment
     * @param bx Biome X (0-3)
     * @param by Biome Y (0-3)
     * @param bz Biome Z (0-3)
     * @return Biome ID
     */
    public static int readBiomeIdFast(MemorySegment sectionData, int bx, int by, int bz) {
        if (isSingleBiome(sectionData)) {
            return readDominantBiome(sectionData);
        }
        return readBiomeId(sectionData, bx, by, bz);
    }
    
    // ========================================================================
    // 光照数据读取
    // ========================================================================
    
    /**
     * 从光照数据中读取 nibble 值
     * 光照数据存储为 nibble 数组 (4位/方块)，每字节存储2个方块的光照
     * 
     * @param lightData 指向 block_light 或 sky_light 的 MemorySegment (2048 字节)
     * @param index 方块索引 (0-4095)，使用 (y << 8) | (z << 4) | x 计算
     * @return 光照值 (0-15)
     */
    public static int readNibble(MemorySegment lightData, int index) {
        int byteIndex = index >> 1;
        byte byteValue = lightData.get(ValueLayout.JAVA_BYTE, byteIndex);
        // 偶数索引取低4位，奇数索引取高4位
        if ((index & 1) == 0) {
            return byteValue & 0x0F;
        } else {
            return (byteValue >> 4) & 0x0F;
        }
    }
    
    /**
     * 向光照数据写入 nibble 值
     * 
     * @param lightData 指向 block_light 或 sky_light 的 MemorySegment (2048 字节)
     * @param index 方块索引 (0-4095)
     * @param value 光照值 (0-15)
     */
    public static void writeNibble(MemorySegment lightData, int index, int value) {
        int byteIndex = index >> 1;
        byte byteValue = lightData.get(ValueLayout.JAVA_BYTE, byteIndex);
        if ((index & 1) == 0) {
            byteValue = (byte) ((byteValue & 0xF0) | (value & 0x0F));
        } else {
            byteValue = (byte) ((byteValue & 0x0F) | ((value & 0x0F) << 4));
        }
        lightData.set(ValueLayout.JAVA_BYTE, byteIndex, byteValue);
    }
    
    // ========================================================================
    // ChunkColumn 直接内存访问 (零 JNI 开销)
    // 使用 jextract 生成的 CrustNative.CRUST_COLUMN_OFFSET_* 常量
    // ========================================================================
    
    /**
     * 从 ChunkColumn 地址创建 MemorySegment
     * @param address C++ ChunkColumn* 指针地址
     * @return 可用于直接读取 ChunkColumn 字段的 MemorySegment
     */
    public static MemorySegment fromColumnAddress(long address) {
        if (address == 0L) {
            return null;
        }
        return MemorySegment.ofAddress(address).reinterpret(COLUMN_SIZE);
    }
    
    /**
     * 读取 Section 存在性掩码
     * @param column ChunkColumn MemorySegment
     * @param maskIndex 掩码索引 [0-3]，每个 64-bit 覆盖 64 个 Section
     * @return 64位掩码，每 bit 表示一个 Section 是否存在
     */
    public static long getColumnExistsMask(MemorySegment column, int maskIndex) {
        return column.get(ValueLayout.JAVA_LONG, 
            CrustNative.CRUST_COLUMN_OFFSET_EXISTS_MASK() + maskIndex * 8L);
    }
    
    /**
     * 读取 Section 非空掩码
     */
    public static long getColumnNonEmptyMask(MemorySegment column, int maskIndex) {
        return column.get(ValueLayout.JAVA_LONG,
            CrustNative.CRUST_COLUMN_OFFSET_NONEMPTY_MASK() + maskIndex * 8L);
    }
    
    /**
     * 读取需要生成的 Section 掩码 (Phase A)
     */
    public static long getColumnNeedsGenMask(MemorySegment column, int maskIndex) {
        return column.get(ValueLayout.JAVA_LONG,
            CrustNative.CRUST_COLUMN_OFFSET_NEEDS_GEN_MASK() + maskIndex * 8L);
    }
    
    /**
     * 读取已完成 Section 掩码
     */
    public static long getColumnCompletedMask(MemorySegment column, int maskIndex) {
        return column.get(ValueLayout.JAVA_LONG,
            CrustNative.CRUST_COLUMN_OFFSET_COMPLETED_MASK() + maskIndex * 8L);
    }
    
    /**
     * 检查 Phase A 是否已计算
     */
    public static boolean isColumnPhaseAComputed(MemorySegment column) {
        return column.get(ValueLayout.JAVA_BYTE,
            CrustNative.CRUST_COLUMN_OFFSET_PHASE_A_COMPUTED()) != 0;
    }
    
    /**
     * 读取 Chunk X 坐标
     */
    public static int getColumnChunkX(MemorySegment column) {
        return column.get(ValueLayout.JAVA_INT,
            CrustNative.CRUST_COLUMN_OFFSET_CHUNK_X());
    }
    
    /**
     * 读取 Chunk Z 坐标
     */
    public static int getColumnChunkZ(MemorySegment column) {
        return column.get(ValueLayout.JAVA_INT,
            CrustNative.CRUST_COLUMN_OFFSET_CHUNK_Z());
    }
    
    /**
     * 读取加载的 Section 数量
     */
    public static short getColumnSectionCount(MemorySegment column) {
        return column.get(ValueLayout.JAVA_SHORT,
            CrustNative.CRUST_COLUMN_OFFSET_SECTION_COUNT());
    }
    
    /**
     * 读取表面 Section Y 坐标
     * @param column ChunkColumn MemorySegment
     * @param localX 局部 X [0-15]
     * @param localZ 局部 Z [0-15]
     * @return 表面 Section 的 Y 坐标 [-128, 127]
     */
    public static byte getColumnSurfaceSectionY(MemorySegment column, int localX, int localZ) {
        return column.get(ValueLayout.JAVA_BYTE,
            CrustNative.CRUST_COLUMN_OFFSET_SURFACE_SECTION_Y() + localZ * 16 + localX);
    }
    
    /**
     * 从 ChunkColumn 读取高度图值
     * @param column ChunkColumn MemorySegment
     * @param heightmapType 0=WORLD_SURFACE, 1=MOTION_BLOCKING, 2=OCEAN_FLOOR, 3=MOTION_BLOCKING_NO_LEAVES
     * @param localX 局部 X [0-15]
     * @param localZ 局部 Z [0-15]
     */
    public static short getColumnHeight(MemorySegment column, int heightmapType, int localX, int localZ) {
        long offset = CrustNative.CRUST_COLUMN_OFFSET_HEIGHTMAP() +
                      heightmapType * CrustNative.CRUST_COLUMN_HEIGHTMAP_STRIDE() +
                      (localZ * 16 + localX) * 2L;
        return column.get(ValueLayout.JAVA_SHORT, offset);
    }
    
    // ========================================================================
    // ChunkColumn Bitmask 工具方法
    // ========================================================================
    
    /**
     * 检查指定 Section Y 对应的 bit 是否设置
     * @param mask 4 个 uint64_t 的掩码数组
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return bit 是否设置
     */
    public static boolean testColumnBit(long[] mask, int sectionY) {
        int index = sectionY + 128;  // 转换到 [0, 255]
        int longIndex = index >> 6;  // / 64
        int bitIndex = index & 63;   // % 64
        return (mask[longIndex] & (1L << bitIndex)) != 0;
    }
    
    /**
     * 从 ChunkColumn 读取 4 个 long 作为掩码数组
     * @param column ChunkColumn MemorySegment
     * @param baseOffset 掩码基址偏移量 (使用 CrustNative.CRUST_COLUMN_OFFSET_*)
     * @param outMask 输出数组 (长度必须为 4)
     */
    public static void readColumnMask(MemorySegment column, long baseOffset, long[] outMask) {
        for (int i = 0; i < 4; i++) {
            outMask[i] = column.get(ValueLayout.JAVA_LONG, baseOffset + i * 8L);
        }
    }
    
    // ========================================================================
    // Section 生成状态访问 (通过 Section* 指针)
    // ========================================================================
    
    /**
     * 读取 Section 的生成状态
     * 
     * 这是 Section 级别地形生成的关键字段，用于检查依赖关系。
     * 
     * @param section Section* 指针的 MemorySegment
     * @return 生成状态索引 [0-11]，对应 GEN_STATUS_* 常量
     */
    public static int readGenerationStatus(MemorySegment section) {
        return section.get(ValueLayout.JAVA_BYTE, SECTION_OFFSET_GENERATION_STATUS) & 0xFF;
    }
    
    /**
     * 检查 Section 是否达到指定生成状态
     * @param section Section* 指针的 MemorySegment
     * @param requiredStatus 要求的最低状态 (GEN_STATUS_* 常量)
     * @return true 如果当前状态 >= 要求状态
     */
    public static boolean hasReachedStatus(MemorySegment section, int requiredStatus) {
        return readGenerationStatus(section) >= requiredStatus;
    }
    
    /**
     * 检查 Section 是否已完全生成
     * @param section Section* 指针的 MemorySegment
     * @return true 如果已达到 FULL 状态
     */
    public static boolean isFullyGenerated(MemorySegment section) {
        return readGenerationStatus(section) >= GEN_STATUS_FULL;
    }
    
    // ========================================================================
    // Section 状态缓存访问 (调度器专用，零指针追逐)
    // ========================================================================
    //
    // 这些方法直接读取 ChunkColumn 中的 sectionStatus_[256] 缓存数组
    // 性能优势：连续内存访问，CPU 预取器友好，避免指针追逐
    // 
    // 使用场景：Java 调度器扫描邻居依赖状态时
    //
    
    /**
     * 从 ChunkColumn 缓存读取 Section 生成状态 (最快路径)
     * 
     * 直接读取 sectionStatus_[256] 缓存数组，避免指针追逐
     * 
     * @param column ChunkColumn MemorySegment
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return 生成状态索引 [0-11]，对应 GEN_STATUS_* 常量
     */
    public static int getCachedSectionStatus(MemorySegment column, int sectionY) {
        return column.get(ValueLayout.JAVA_BYTE,
            CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS() + sectionY + 128) & 0xFF;
    }
    
    /**
     * 批量检查 Section 状态是否达到目标 (SIMD 友好)
     * 
     * 一次性扫描 [minY, maxY] 范围内的所有 Section 状态
     * 
     * @param column ChunkColumn MemorySegment
     * @param minSectionY 最小 Section Y [-128, 127]
     * @param maxSectionY 最大 Section Y [-128, 127]
     * @param requiredStatus 要求的最低状态 (GEN_STATUS_* 常量)
     * @return true 如果范围内所有 Section 都达到了要求状态
     */
    public static boolean haveCachedStatusesReached(MemorySegment column, 
            int minSectionY, int maxSectionY, int requiredStatus) {
        long baseOffset = CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS();
        int minIdx = minSectionY + 128;
        int maxIdx = maxSectionY + 128;
        
        for (int idx = minIdx; idx <= maxIdx; idx++) {
            int status = column.get(ValueLayout.JAVA_BYTE, baseOffset + idx) & 0xFF;
            if (status < requiredStatus) {
                return false;
            }
        }
        return true;
    }
    
    /**
     * 获取缓存状态数组的内存切片 (用于高级批量操作)
     * 
     * @param column ChunkColumn MemorySegment
     * @return 256 字节的 MemorySegment，每字节对应一个 Section 的状态
     */
    public static MemorySegment getSectionStatusSlice(MemorySegment column) {
        return column.asSlice(CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS(), 256);
    }
}
