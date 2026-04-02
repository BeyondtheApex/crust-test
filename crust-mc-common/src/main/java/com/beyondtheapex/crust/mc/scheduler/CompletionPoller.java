package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

/**
 * VE 完成轮询器 - 直接内存读取模式
 * 
 * 设计原则：
 * 1. 直接读取 ChunkColumn.veComputed_ 判断完成 (无 FFM 函数调用)
 * 2. 直接读取 ChunkColumn.coarseExistMask_[4] 获取 VE 结果
 * 3. 每 tick 由 TheSectionSystem 调用轮询
 * 
 * 内存布局 (对应 crust_memory_layout.h):
 * - CRUST_COLUMN_OFFSET_COARSE_EXIST_MASK = 72  (32 bytes, uint64[4])
 * - CRUST_COLUMN_OFFSET_VE_COMPUTED = 3521      (1 byte, bool)
 */
@SuppressWarnings("preview")
public class CompletionPoller {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(CompletionPoller.class);

    
    // ========================================================================
    // 内存布局常量 (来自 CrustNative)
    // ========================================================================
    
    // VE 完成结果 (简化版 - 不含 coarseMask)
    public record VECompletionResult(
        int chunkX,
        int chunkZ,
        int surfaceSectionY     // 估算的表面 Section Y
    ) {}
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    private final int worldId;
    
    /** 关联的 VETaskSubmitter */
    private VETaskSubmitter veSubmitter;
    
    /** VE 完成回调 */
    private Consumer<VECompletionResult> veCompletionCallback;
    
    /** 统计 */
    private long totalVECompleted = 0;
    
    /** 是否已关闭 */
    private volatile boolean shutdown = false;
    
    // ========================================================================
    // 构造
    // ========================================================================
    
    public CompletionPoller(int worldId) {
        this.worldId = worldId;
        LOGGER.debug("[CompletionPoller] Created for world {}", worldId);
    }
    
    // ========================================================================
    // 关联设置
    // ========================================================================
    
    public void setVESubmitter(VETaskSubmitter submitter) {
        this.veSubmitter = submitter;
    }
    
    public void setVECompletionCallback(Consumer<VECompletionResult> callback) {
        this.veCompletionCallback = callback;
    }
    
    // ========================================================================
    // VE 完成轮询 - 直接内存读取
    // ========================================================================
    
    /**
     * 轮询所有已提交的 Chunk 的 VE 完成状态
     * 
     * @return 本次轮询完成的数量
     */
    public int pollVECompletions() {
        if (shutdown || veSubmitter == null) {
            return 0;
        }
        
        List<VETaskSubmitter.ChunkCoord> submittedChunks = veSubmitter.getSubmittedChunks();
        if (submittedChunks.isEmpty()) {
            return 0;
        }
        
        List<VECompletionResult> completed = new ArrayList<>();
        
        for (VETaskSubmitter.ChunkCoord coord : submittedChunks) {
            // 获取 ChunkColumn 指针
            MemorySegment column = CrustChunk.getColumnSegment(worldId, coord.x(), coord.z());
            if (column == null) {
                continue;
            }
            
            // 直接读取 veComputed_ 标志
            byte veComputed = column.get(ValueLayout.JAVA_BYTE, 
                CrustNative.CRUST_COLUMN_OFFSET_VE_COMPUTED());
            
            if (veComputed != 0) {
                // VE 已完成，读取 coarseExistMask
                VECompletionResult result = readVEResult(column, coord.x(), coord.z());
                completed.add(result);
                
                // 标记为已完成
                veSubmitter.markCompleted(coord.x(), coord.z());
            }
        }
        
        // 调用回调
        for (VECompletionResult result : completed) {
            totalVECompleted++;
            
            if (veCompletionCallback != null) {
                veCompletionCallback.accept(result);
            }
            
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[CompletionPoller] VE completed for ({},{}) surfaceY={}", 
                    result.chunkX(), result.chunkZ(), result.surfaceSectionY());
            }
        }
        
        return completed.size();
    }
    
    /**
     * 从 ChunkColumn 读取 VE 结果
     */
    private VECompletionResult readVEResult(MemorySegment column, int chunkX, int chunkZ) {
        // 读取 coarseExistMask[4]
        long[] mask = new long[4];
        long baseOffset = CrustNative.CRUST_COLUMN_OFFSET_COARSE_EXIST_MASK();
        for (int i = 0; i < 4; i++) {
            mask[i] = column.get(ValueLayout.JAVA_LONG, baseOffset + i * 8L);
        }
        
        // 计算表面 Section Y (从上往下找首个有方块的 Section)
        int surfaceY = findSurfaceSectionY(mask);
        
        return new VECompletionResult(chunkX, chunkZ, surfaceY);
    }
    
    /**
     * 从 coarseExistMask 计算表面 Section Y
     * 
     * @param mask 256 bits, 每 Section 1 bit, sectionY+128 = bitIndex
     * @return 表面 Section Y (范围 -128~127)，无方块返回 -128
     */
    private int findSurfaceSectionY(long[] mask) {
        // 从高到低扫描 (Section Y 127 → -128)
        for (int sectionY = 127; sectionY >= -128; sectionY--) {
            int bitIndex = sectionY + 128;
            int wordIndex = bitIndex / 64;
            int bitOffset = bitIndex % 64;
            
            if ((mask[wordIndex] & (1L << bitOffset)) != 0) {
                return sectionY;
            }
        }
        return -128; // 整个 Column 没有方块
    }
    
    // ========================================================================
    // VE 结果查询 (直接内存读取)
    // ========================================================================
    
    /**
     * 检查指定 Chunk 的 VE 是否已计算完成
     */
    public boolean isVECompleted(int chunkX, int chunkZ) {
        MemorySegment column = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (column == null) {
            return false;
        }
        return column.get(ValueLayout.JAVA_BYTE, 
            CrustNative.CRUST_COLUMN_OFFSET_VE_COMPUTED()) != 0;
    }
    
    /**
     * 检查指定 Section 是否存在方块 (根据 VE 结果)
     * 
     * @return true=存在方块, false=不存在或VE未完成
     */
    public boolean hasSectionExistence(int chunkX, int chunkZ, int sectionY) {
        MemorySegment column = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (column == null) {
            return false;
        }
        
        // 检查 VE 是否完成
        if (column.get(ValueLayout.JAVA_BYTE, 
                CrustNative.CRUST_COLUMN_OFFSET_VE_COMPUTED()) == 0) {
            return false;
        }
        
        // 读取对应的 bit
        int bitIndex = sectionY + 128;
        int wordIndex = bitIndex / 64;
        int bitOffset = bitIndex % 64;
        
        long mask = column.get(ValueLayout.JAVA_LONG, 
            CrustNative.CRUST_COLUMN_OFFSET_COARSE_EXIST_MASK() + wordIndex * 8L);
        
        return (mask & (1L << bitOffset)) != 0;
    }
    
    /**
     * 获取 Chunk 的表面 Section Y (直接从 Column 读取)
     * 
     * @return 表面 Y，VE 未完成返回 Integer.MIN_VALUE
     */
    public int getSurfaceSectionY(int chunkX, int chunkZ) {
        MemorySegment column = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (column == null) {
            return Integer.MIN_VALUE;
        }
        
        if (column.get(ValueLayout.JAVA_BYTE, 
                CrustNative.CRUST_COLUMN_OFFSET_VE_COMPUTED()) == 0) {
            return Integer.MIN_VALUE;
        }
        
        // 读取 mask 并计算
        long[] mask = new long[4];
        long baseOffset = CrustNative.CRUST_COLUMN_OFFSET_COARSE_EXIST_MASK();
        for (int i = 0; i < 4; i++) {
            mask[i] = column.get(ValueLayout.JAVA_LONG, baseOffset + i * 8L);
        }
        
        return findSurfaceSectionY(mask);
    }
    
    // ========================================================================
    // 统计与生命周期
    // ========================================================================
    
    public long getTotalVECompleted() {
        return totalVECompleted;
    }
    
    public void resetStats() {
        totalVECompleted = 0;
    }
    
    public void shutdown() {
        shutdown = true;
        LOGGER.debug("[CompletionPoller] Shutdown for world {}", worldId);
    }
    
    public boolean isShutdown() {
        return shutdown;
    }
}
