package com.beyondtheapex.crust.native_bridge;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * Crust 内存直接访问工具
 * 
 * 提供零 JNI 开销的方块数据读写。
 * 用于在热路径上直接操作 C++ Section 的 blocks_ 数组。
 * 
 * 内存布局：
 * - Section 存储 4096 个 uint16_t (BlockState ID)
 * - 索引计算: offset = (y << 8) | (z << 4) | x
 * - 每个元素 2 字节
 * 
 * 兼容性说明：
 * - 所有使用的 API (ofAddress, reinterpret, getAtIndex, setAtIndex) 
 *   在 Java 21 和 22+ 之间完全相同，无需兼容层处理
 * - 如果 FFM API 有变更，可通过 FFMCompat 类统一处理
 */
@SuppressWarnings("preview")
public class CrustMemory {
    
    // Section 常量
    public static final int SECTION_SIZE = 16;
    public static final int SECTION_VOLUME = 16 * 16 * 16; // 4096
    public static final int SECTION_BYTES = SECTION_VOLUME * 2; // 8192 bytes
    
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
     * 从原生指针创建 MemorySegment
     * @param address C++ 返回的 blocks_ 指针地址
     * @return 可用于读写的 MemorySegment
     */
    public static MemorySegment fromAddress(long address) {
        if (address == 0L) {
            return null;
        }
        // 创建一个覆盖整个 Section 数据区域的 MemorySegment
        return MemorySegment.ofAddress(address).reinterpret(SECTION_BYTES);
    }
    
    /**
     * 直接读取方块 ID (零 JNI 开销)
     * @param segment Section 数据段
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @return BlockState ID
     */
    public static int readBlockId(MemorySegment segment, int x, int y, int z) {
        int index = getIndex(x, y, z);
        return segment.getAtIndex(ValueLayout.JAVA_SHORT, index) & 0xFFFF;
    }
    
    /**
     * 直接读取方块 ID (使用预计算索引)
     * @param segment Section 数据段
     * @param index 方块索引 (0-4095)
     * @return BlockState ID
     */
    public static int readBlockId(MemorySegment segment, int index) {
        return segment.getAtIndex(ValueLayout.JAVA_SHORT, index) & 0xFFFF;
    }
    
    /**
     * 直接写入方块 ID (零 JNI 开销)
     * @param segment Section 数据段
     * @param x 局部 X (0-15)
     * @param y 局部 Y (0-15)
     * @param z 局部 Z (0-15)
     * @param blockId BlockState ID
     */
    public static void writeBlockId(MemorySegment segment, int x, int y, int z, int blockId) {
        int index = getIndex(x, y, z);
        segment.setAtIndex(ValueLayout.JAVA_SHORT, index, (short) blockId);
    }
    
    /**
     * 直接写入方块 ID (使用预计算索引)
     * @param segment Section 数据段
     * @param index 方块索引 (0-4095)
     * @param blockId BlockState ID
     */
    public static void writeBlockId(MemorySegment segment, int index, int blockId) {
        segment.setAtIndex(ValueLayout.JAVA_SHORT, index, (short) blockId);
    }
    
    /**
     * 批量读取整个 Section 的方块数据
     * @param segment Section 数据段
     * @param outArray 输出数组 (长度必须为 4096)
     */
    public static void readAllBlocks(MemorySegment segment, short[] outArray) {
        if (outArray.length != SECTION_VOLUME) {
            throw new IllegalArgumentException("Array must be exactly 4096 elements");
        }
        for (int i = 0; i < SECTION_VOLUME; i++) {
            outArray[i] = segment.getAtIndex(ValueLayout.JAVA_SHORT, i);
        }
    }
    
    /**
     * 批量写入整个 Section 的方块数据
     * @param segment Section 数据段
     * @param data 输入数组 (长度必须为 4096)
     */
    public static void writeAllBlocks(MemorySegment segment, short[] data) {
        if (data.length != SECTION_VOLUME) {
            throw new IllegalArgumentException("Array must be exactly 4096 elements");
        }
        for (int i = 0; i < SECTION_VOLUME; i++) {
            segment.setAtIndex(ValueLayout.JAVA_SHORT, i, data[i]);
        }
    }
    
    /**
     * 用指定 ID 填充整个 Section
     * @param segment Section 数据段
     * @param blockId BlockState ID
     */
    public static void fillSection(MemorySegment segment, int blockId) {
        short id = (short) blockId;
        for (int i = 0; i < SECTION_VOLUME; i++) {
            segment.setAtIndex(ValueLayout.JAVA_SHORT, i, id);
        }
    }
    
    /**
     * 检查 Section 是否全为空气 (ID = 0)
     * @param segment Section 数据段
     * @return 是否全为空气
     */
    public static boolean isEmpty(MemorySegment segment) {
        for (int i = 0; i < SECTION_VOLUME; i++) {
            if (segment.getAtIndex(ValueLayout.JAVA_SHORT, i) != 0) {
                return false;
            }
        }
        return true;
    }
}
