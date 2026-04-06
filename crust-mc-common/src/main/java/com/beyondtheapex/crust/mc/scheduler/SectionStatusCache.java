package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.VarHandle;

/**
 * Section 状态缓存访问器
 * 
 * 提供 FFM 直接内存访问，极速读取 ChunkColumn 中的 sectionStatus_[256] 数组。
 * 
 * 核心优势：
 * - 零 JNI 调用
 * - 零指针追逐（不需要 Section 指针）
 * - CPU 缓存友好（连续内存访问）
 * - SIMD 友好（批量检查）
 * 
 * 内存布局（来自 crust_api_c.h）：
 * - CRUST_COLUMN_OFFSET_SECTION_STATUS = 4288
 * - uint8_t sectionStatus_[256]
 * - sectionY 范围 [-128, 127]，索引 = sectionY + 128
 */
@SuppressWarnings("preview")
public class SectionStatusCache {
    
    /** sectionStatus_ 数组在 ChunkColumn 中的偏移量 */
    public static final long OFFSET_SECTION_STATUS = CrustNative.CRUST_COLUMN_OFFSET_SECTION_STATUS();
    
    /** Section Y 偏移量（将 [-128, 127] 映射到 [0, 255]）*/
    public static final int SECTION_Y_OFFSET = 128;
    
    /** 状态数组长度 */
    public static final int STATUS_ARRAY_SIZE = 256;
    
    /** VarHandle 用于高效访问状态数组 */
    private static final VarHandle STATUS_ARRAY_HANDLE;
    
    static {
        // 定义状态数组布局
        MemoryLayout arrayLayout = MemoryLayout.sequenceLayout(
            STATUS_ARRAY_SIZE, ValueLayout.JAVA_BYTE);
        
        // 创建 VarHandle
        STATUS_ARRAY_HANDLE = arrayLayout.varHandle(
            MemoryLayout.PathElement.sequenceElement());
    }
    
    // ========================================================================
    // 单点读取
    // ========================================================================
    
    /**
     * 读取单个 Section 的生成状态（极速路径）
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标 [-128, 127]
     * @return 生成状态索引 [0-11]
     */
    public static int getStatus(MemorySegment columnPtr, int sectionY) {
        if (columnPtr == null) return 0;
        
        // 计算索引
        long index = sectionY + SECTION_Y_OFFSET;
        
        // 边界检查
        if (index < 0 || index >= STATUS_ARRAY_SIZE) {
            return 11; // 越界视为 FULL
        }
        
        // FFM 直读：BaseAddress + 2560 + index
        return Byte.toUnsignedInt((byte) STATUS_ARRAY_HANDLE.get(
            columnPtr.asSlice(OFFSET_SECTION_STATUS), index));
    }
    
    /**
     * 检查 Section 是否达到指定状态
     * 
     * @param columnPtr ChunkColumn 指针
     * @param sectionY Section Y 坐标
     * @param requiredStatus 要求的最低状态
     * @return true 如果状态 >= requiredStatus
     */
    public static boolean hasReached(MemorySegment columnPtr, int sectionY, int requiredStatus) {
        return getStatus(columnPtr, sectionY) >= requiredStatus;
    }
    
    // ========================================================================
    // 批量检查（SIMD 友好）
    // ========================================================================
    
    /**
     * 检查 Y 范围内所有 Section 是否都达到指定状态
     * 
     * @param columnPtr ChunkColumn 指针
     * @param minY 最小 Section Y（包含）
     * @param maxY 最大 Section Y（包含）
     * @param requiredStatus 要求的最低状态
     * @return true 如果范围内所有 Section 都达到
     */
    public static boolean allReached(MemorySegment columnPtr, int minY, int maxY, int requiredStatus) {
        if (columnPtr == null) return false;
        
        MemorySegment statusSlice = columnPtr.asSlice(OFFSET_SECTION_STATUS);
        
        for (int y = minY; y <= maxY; y++) {
            long index = y + SECTION_Y_OFFSET;
            if (index < 0 || index >= STATUS_ARRAY_SIZE) continue;
            
            int status = Byte.toUnsignedInt((byte) STATUS_ARRAY_HANDLE.get(statusSlice, index));
            if (status < requiredStatus) {
                return false;
            }
        }
        return true;
    }
    
    /**
     * 查找 Y 范围内最低的状态值
     * 
     * @param columnPtr ChunkColumn 指针
     * @param minY 最小 Section Y（包含）
     * @param maxY 最大 Section Y（包含）
     * @return 范围内最低的状态值
     */
    public static int getMinStatus(MemorySegment columnPtr, int minY, int maxY) {
        if (columnPtr == null) return 0;
        
        MemorySegment statusSlice = columnPtr.asSlice(OFFSET_SECTION_STATUS);
        int minStatus = 11; // 从 FULL 开始
        
        for (int y = minY; y <= maxY; y++) {
            long index = y + SECTION_Y_OFFSET;
            if (index < 0 || index >= STATUS_ARRAY_SIZE) continue;
            
            int status = Byte.toUnsignedInt((byte) STATUS_ARRAY_HANDLE.get(statusSlice, index));
            if (status < minStatus) {
                minStatus = status;
            }
        }
        return minStatus;
    }
}
