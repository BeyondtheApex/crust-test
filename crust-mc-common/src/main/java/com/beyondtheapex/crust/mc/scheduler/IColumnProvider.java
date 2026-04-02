package com.beyondtheapex.crust.mc.scheduler;

import java.lang.foreign.MemorySegment;

/**
 * Column 指针提供者接口
 * 
 * 用于调度器快速获取 ChunkColumn 指针，以读取 sectionStatus_[256] 缓存数组。
 * 调度器检查依赖时只需要 Column 指针，不需要 Section 指针。
 * 
 * 设计原理：
 * - sectionStatus_[256] 是存在 ChunkColumn 里的连续数组
 * - 读取偏移量 2560 + (sectionY + 128) 即可获取状态
 * - 避免指针追逐：Column -> Page -> Section (跳 3 次)
 * - 新方法：Column + 2560 -> Status (跳 1 次)
 */
@SuppressWarnings("preview")
public interface IColumnProvider {
    
    /**
     * 获取 ChunkColumn 指针
     * 
     * 如果 Chunk 没有加载，返回 null。
     * 调度器会等待 Chunk 加载后再检查依赖。
     * 
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return ChunkColumn 的 MemorySegment，未加载返回 null
     */
    MemorySegment getColumnPointer(int chunkX, int chunkZ);
    
    /**
     * 检查 Chunk 是否已加载
     * 
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return true 如果 Chunk 已加载
     */
    boolean isColumnLoaded(int chunkX, int chunkZ);
}
