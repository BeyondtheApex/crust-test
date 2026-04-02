package com.beyondtheapex.crust.mc.scheduler;

import java.lang.foreign.MemorySegment;
import javax.annotation.Nullable;

/**
 * Section 状态记录
 * 
 * 持有 C++ Section 指针和已达到的生成状态。
 * 类似 C2ME 的 ChunkState，但针对单个 Section。
 */
@SuppressWarnings("preview")
public record SectionState(
    /** C++ Section 对象指针 (64 bytes) */
    @Nullable MemorySegment sectionPtr,
    
    /** C++ SectionData 指针 (12416 bytes)，可能为 null (未膨胀) */
    @Nullable MemorySegment sectionDataPtr,
    
    /** 已达到的生成状态 */
    @Nullable SectionGenerationStatus reachedStatus
) {
    
    /** 空状态 */
    public static final SectionState EMPTY = new SectionState(null, null, null);
    
    /**
     * 创建初始状态（只有 Section 指针）
     */
    public static SectionState initial(MemorySegment sectionPtr) {
        return new SectionState(sectionPtr, null, SectionGenerationStatus.EMPTY);
    }
    
    /**
     * 创建带数据的状态
     */
    public static SectionState withData(MemorySegment sectionPtr, MemorySegment dataPtr, SectionGenerationStatus status) {
        return new SectionState(sectionPtr, dataPtr, status);
    }
    
    /**
     * 更新状态
     */
    public SectionState withStatus(SectionGenerationStatus newStatus) {
        return new SectionState(sectionPtr, sectionDataPtr, newStatus);
    }
    
    /**
     * 更新数据指针
     */
    public SectionState withDataPtr(MemorySegment newDataPtr) {
        return new SectionState(sectionPtr, newDataPtr, reachedStatus);
    }
    
    /**
     * 检查是否有有效的 Section 指针
     */
    public boolean hasSection() {
        return sectionPtr != null && sectionPtr.address() != 0L;
    }
    
    /**
     * 检查是否有有效的数据指针（已膨胀）
     */
    public boolean hasData() {
        return sectionDataPtr != null && sectionDataPtr.address() != 0L;
    }
    
    /**
     * 获取状态索引，用于比较
     */
    public int statusIndex() {
        return reachedStatus != null ? reachedStatus.ordinal() : -1;
    }
}
