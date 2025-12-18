package com.beyondtheapex.crust.native_bridge;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * Crust 内存直接访问工具
 * 
 * 提供零 JNI 开销的方块数据读写。
 * 用于在热路径上直接操作 C++ Section 内存。
 * 
 * SectionData 内存布局 (64字节对齐，总大小 12352 字节):
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ SectionHeader (64 字节)                                         │
 * │  [0x00] LODHeader          (12 字节) - 计数器和摘要              │
 * │  [0x0C] state              (1 字节)  - SectionState             │
 * │  [0x0D] flags              (1 字节)  - 标志位                   │
 * │  [0x0E] biome_palette_size (2 字节)  - 生物群系调色板大小        │
 * │  [0x10] complex_id         (4 字节)  - 复杂数据索引             │
 * │  [0x14] light_flags        (1 字节)  - 光照标志                 │
 * │  [0x15] sky_light_valid    (1 字节)  - 天空光有效               │
 * │  [0x16] block_light_valid  (1 字节)  - 方块光有效               │
 * │  [0x17] reserved1          (1 字节)  - 保留                     │
 * │  [0x18] timestamp          (8 字节)  - 最后修改时间戳            │
 * │  [0x20] checksum           (4 字节)  - 数据校验和               │
 * │  [0x24] version            (4 字节)  - 乐观并发版本号 (atomic)  │
 * │  [0x28] dominant_biome_id  (2 字节)  - 主导生物群系 ID          │
 * │  [0x2A] reserved2          (2 字节)  - 保留                     │
 * │  [0x2C] reserved[20]       (20 字节) - 保留对齐到64字节          │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ BlockData (8192 字节 = 4096 × uint16_t)                         │
 * │  [0x40 - 0x203F] 方块状态ID数组，Y-Z-X 排列                      │
 * ├─────────────────────────────────────────────────────────────────┤
 * │ LightData (4096 字节 = 2 × 2048)                                │
 * │  [0x2040 - 0x283F] BlockLight (2048 字节，nibble)               │
 * │  [0x2840 - 0x303F] SkyLight   (2048 字节，nibble)               │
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
    // Section 对象布局（32 字节句柄，快速路径）
    // ========================================================================
    
    /** Section 句柄大小 */
    public static final int SECTION_HANDLE_SIZE = 32;
    
    /** Section 对象内偏移量 */
    public static final int SECTION_OFFSET_LOD_HEADER = 0x00;       // LODHeader (12 字节)
    public static final int SECTION_OFFSET_NON_EMPTY_COUNT = 0x02;  // LODHeader.nonEmptyCount
    public static final int SECTION_OFFSET_TICKING_COUNT = 0x04;    // LODHeader.tickingCount
    public static final int SECTION_OFFSET_FLUID_COUNT = 0x06;      // LODHeader.fluidCount
    public static final int SECTION_OFFSET_STATE = 0x0C;            // SectionState (1 字节)
    public static final int SECTION_OFFSET_FLAGS = 0x0D;            // flags (1 字节)
    public static final int SECTION_OFFSET_BIOME_PALETTE_SIZE = 0x0E; // (2 字节)
    public static final int SECTION_OFFSET_DATA_PTR = 0x10;         // data_ 指针 (8 字节)
    public static final int SECTION_OFFSET_VERSION = 0x18;          // version (4 字节)
    public static final int SECTION_OFFSET_DOMINANT_BIOME = 0x1C;   // (2 字节)
    
    /** SectionState 枚举值 */
    public static final int STATE_EMPTY = 0;
    public static final int STATE_UNIFORM = 1;
    public static final int STATE_LOD_ONLY = 2;
    public static final int STATE_INFLATED = 3;
    
    // ========================================================================
    // SectionData 布局（12KB 完整数据，慢速路径）
    // ========================================================================
    
    // SectionData.Header 偏移量（与 SectionHeader 结构对应）
    public static final int OFFSET_LOD_HEADER = 0x00;
    public static final int OFFSET_NON_EMPTY_COUNT = 0x02;    // LODHeader 内偏移
    public static final int OFFSET_TICKING_COUNT = 0x04;      // LODHeader 内偏移
    public static final int OFFSET_FLUID_COUNT = 0x06;        // LODHeader 内偏移
    public static final int OFFSET_STATE = 0x0C;
    public static final int OFFSET_FLAGS = 0x0D;
    public static final int OFFSET_BIOME_PALETTE_SIZE = 0x0E;
    public static final int OFFSET_COMPLEX_ID = 0x10;
    public static final int OFFSET_TIMESTAMP = 0x18;
    public static final int OFFSET_CHECKSUM = 0x20;
    public static final int OFFSET_VERSION = 0x24;            // 乐观并发版本号
    public static final int OFFSET_DOMINANT_BIOME_ID = 0x28;  // 主导 biome
    
    // 数据区偏移量
    public static final int OFFSET_BLOCK_DATA = 0x40;         // 64 字节
    public static final int OFFSET_BLOCK_LIGHT = 0x2040;      // 64 + 8192
    public static final int OFFSET_SKY_LIGHT = 0x2840;        // 64 + 8192 + 2048
    
    // SectionData 总大小
    public static final int SECTION_HEADER_SIZE = 64;
    public static final int SECTION_TOTAL_SIZE = 12352;       // 64 + 8192 + 4096
    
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
     * 现在返回完整的 SectionData (12352 字节)，包含 Header + BlockData + LightData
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
     * 读取非空方块计数
     */
    public static int readNonEmptyCount(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_SHORT, OFFSET_NON_EMPTY_COUNT) & 0xFFFF;
    }
    
    /**
     * 读取随机刻方块计数
     */
    public static int readTickingCount(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_SHORT, OFFSET_TICKING_COUNT) & 0xFFFF;
    }
    
    /**
     * 读取流体计数
     */
    public static int readFluidCount(MemorySegment sectionData) {
        return sectionData.get(ValueLayout.JAVA_SHORT, OFFSET_FLUID_COUNT) & 0xFFFF;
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
}
