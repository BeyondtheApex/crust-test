package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;
import java.util.concurrent.locks.LockSupport;
import java.util.function.Consumer;

/**
 * Crust GPU 调度独立线程
 * 
 * 设计目标：
 * 1. 将 VE 提交和完成轮询从主线程 tick 移到独立线程
 * 2. 使用 Timeline Semaphore 批量检测完成
 * 3. 通过 ConcurrentQueue 与主线程通信
 * 
 * 架构：
 * 
 * 主线程 (Game Tick)          调度线程 (本类)              GPU 后台线程
 *      │                           │                           │
 *      │─→ submitChunk() ─────────→│                           │
 *      │                           │─→ VETaskSubmitter ───────→│
 *      │                           │                           │─→ GPU Compute
 *      │                           │←─ Timeline Semaphore ─────│
 *      │←── drainCompletions() ────│                           │
 *      │                           │                           │
 */
@SuppressWarnings("preview")
public class CrustSchedulerThread {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(CrustSchedulerThread.class);

    
    // ========================================================================
    // 常量
    // ========================================================================
    
    /** 结果结构大小 (CrustVEResult = 40 bytes, 简化版) */
    private static final long VE_RESULT_SIZE = 40L;
    
    /** taskTypes 数组偏移量 (chunkX:4 + chunkZ:4 + surfaceSectionY:4 = 12) */
    private static final long TASK_TYPES_OFFSET = 12L;
    
    /** taskTypes 数组大小 (24 个 Section) */
    private static final int TASK_TYPES_COUNT = 24;
    
    /** 批量读取结果的最大数量 */
    private static final int MAX_DRAIN_COUNT = 64;
    
    /** 空闲时的休眠时间 (纳秒) */
    private static final long IDLE_PARK_NANOS = 100_000L;  // 100μs
    
    /** 主循环检测间隔 (纳秒) */
    private static final long POLL_INTERVAL_NANOS = 50_000L;  // 50μs
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    private final int worldId;
    private final VETaskSubmitter veSubmitter;
    private final Thread schedulerThread;
    private final AtomicBoolean running = new AtomicBoolean(false);
    private final AtomicBoolean shutdown = new AtomicBoolean(false);
    
    /** 待提交的 Chunk 请求队列 (主线程 → 调度线程) */
    private final ConcurrentLinkedQueue<ChunkRequest> pendingRequests = new ConcurrentLinkedQueue<>();
    
    /** 已完成的 VE 结果队列 (调度线程 → 主线程) */
    private final ConcurrentLinkedQueue<VECompletionResult> completedResults = new ConcurrentLinkedQueue<>();
    
    /** 上次处理的 Timeline 值 */
    private final AtomicLong lastTimelineValue = new AtomicLong(0);
    
    /** VE 完成回调 (在调度线程中调用) */
    private volatile Consumer<VECompletionResult> completionCallback;
    
    /** Arena 用于 FFM 调用 */
    private Arena arena;
    
    /** 结果缓冲区 (用于批量读取) */
    private MemorySegment resultBuffer;
    
    // ========================================================================
    // 请求/结果结构
    // ========================================================================
    
    /** Chunk 提交请求 */
    public record ChunkRequest(int chunkX, int chunkZ, MemorySegment columnPtr) {}
    
    /** VE 完成结果 (简化版 - 不含 coarseMask) */
    public record VECompletionResult(
        int chunkX,
        int chunkZ,
        int surfaceSectionY,
        byte[] taskTypes        // [24] GPU 分类的任务类型
    ) {}
    
    // ========================================================================
    // 构造与生命周期
    // ========================================================================
    
    public CrustSchedulerThread(int worldId, VETaskSubmitter veSubmitter) {
        this.worldId = worldId;
        this.veSubmitter = veSubmitter;
        
        // 创建调度线程
        this.schedulerThread = new Thread(this::schedulerLoop, "Crust-Scheduler-" + worldId);
        this.schedulerThread.setDaemon(true);
        this.schedulerThread.setPriority(Thread.NORM_PRIORITY + 1);
        
        LOGGER.info("[CrustScheduler] Created for world {}", worldId);
    }
    
    /**
     * 启动调度线程
     */
    public void start() {
        if (running.compareAndSet(false, true)) {
            // 初始化 Arena 和结果缓冲区
            arena = Arena.ofShared();
            resultBuffer = arena.allocate(VE_RESULT_SIZE * MAX_DRAIN_COUNT);
            
            schedulerThread.start();
            LOGGER.info("[CrustScheduler] Started for world {}", worldId);
        }
    }
    
    /**
     * 停止调度线程
     */
    public void shutdown() {
        if (shutdown.compareAndSet(false, true)) {
            running.set(false);
            
            // 中断等待
            schedulerThread.interrupt();
            
            try {
                schedulerThread.join(1000);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            
            // 清理 Arena
            if (arena != null) {
                arena.close();
                arena = null;
            }
            
            LOGGER.info("[CrustScheduler] Shutdown for world {}", worldId);
        }
    }
    
    // ========================================================================
    // 主线程 API (线程安全)
    // ========================================================================
    
    /**
     * 提交 Chunk 到 VE 预计算队列 (主线程调用)
     */
    public void submitChunk(int chunkX, int chunkZ, MemorySegment columnPtr) {
        if (!shutdown.get()) {
            pendingRequests.offer(new ChunkRequest(chunkX, chunkZ, columnPtr));
        }
    }
    
    /**
     * 获取已完成的 VE 结果数量 (主线程调用)
     */
    public int getCompletedCount() {
        return completedResults.size();
    }
    
    /**
     * 排空已完成的结果并调用回调 (主线程调用)
     * 
     * @param callback 处理每个完成结果的回调
     * @return 处理的结果数量
     */
    public int drainCompletions(Consumer<VECompletionResult> callback) {
        int count = 0;
        VECompletionResult result;
        while ((result = completedResults.poll()) != null) {
            callback.accept(result);
            count++;
        }
        return count;
    }
    
    /**
     * 设置完成回调 (在调度线程中调用)
     */
    public void setCompletionCallback(Consumer<VECompletionResult> callback) {
        this.completionCallback = callback;
    }
    
    /**
     * 检查是否正在运行
     */
    public boolean isRunning() {
        return running.get() && !shutdown.get();
    }
    
    // ========================================================================
    // 调度线程主循环
    // ========================================================================
    
    private void schedulerLoop() {
        LOGGER.debug("[CrustScheduler] Thread started for world {}", worldId);
        
        try {
            while (running.get() && !Thread.currentThread().isInterrupted()) {
                boolean didWork = false;
                
                // 1. 处理待提交请求
                didWork |= processPendingRequests();
                
                // 2. 提交所有累积的请求到 VE 队列
                veSubmitter.submitAllPending();
                
                // 3. 轮询 Timeline Semaphore 检测完成
                didWork |= pollTimelineCompletions();
                
                // 4. 如果没有工作，短暂休眠
                if (!didWork) {
                    LockSupport.parkNanos(IDLE_PARK_NANOS);
                } else {
                    // 有工作时用更短的间隔
                    LockSupport.parkNanos(POLL_INTERVAL_NANOS);
                }
            }
        } catch (Exception e) {
            if (!shutdown.get()) {
                LOGGER.error("[CrustScheduler] Thread error: {}", e.getMessage(), e);
            }
        }
        
        LOGGER.debug("[CrustScheduler] Thread exiting for world {}", worldId);
    }
    
    /**
     * 处理待提交请求
     */
    private boolean processPendingRequests() {
        boolean processed = false;
        ChunkRequest request;
        
        while ((request = pendingRequests.poll()) != null) {
            veSubmitter.queueChunkWithColumn(request.chunkX(), request.chunkZ(), request.columnPtr());
            processed = true;
        }
        
        return processed;
    }
    
    /**
     * 轮询 Timeline Semaphore 检测完成的批次
     */
    private boolean pollTimelineCompletions() {
        // 获取当前 Timeline 值
        long currentTimeline = CrustNative.crust_getVETimelineValue(worldId);
        long lastTimeline = lastTimelineValue.get();
        
        if (currentTimeline <= lastTimeline) {
            // 没有新的完成
            return false;
        }
        
        // 检查有多少结果可读取
        int availableCount = CrustNative.crust_getVECompletedCount(worldId);
        if (availableCount == 0) {
            lastTimelineValue.set(currentTimeline);
            return false;
        }
        
        // 批量读取结果
        int drainCount = Math.min(availableCount, MAX_DRAIN_COUNT);
        int actualCount = CrustNative.crust_drainVEResults(worldId, resultBuffer, drainCount);
        
        if (actualCount > 0) {
            // 解析结果并推送到完成队列
            for (int i = 0; i < actualCount; i++) {
                VECompletionResult result = parseVEResult(resultBuffer, i);
                completedResults.offer(result);
                
                // 如果设置了回调，在调度线程中调用
                Consumer<VECompletionResult> callback = this.completionCallback;
                if (callback != null) {
                    try {
                        callback.accept(result);
                    } catch (Exception e) {
                        LOGGER.error("[CrustScheduler] Callback error: {}", e.getMessage());
                    }
                }
            }
            
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[CrustScheduler] Drained {} VE results, timeline {} -> {}", 
                    actualCount, lastTimeline, currentTimeline);
            }
        }
        
        lastTimelineValue.set(currentTimeline);
        return true;
    }
    
    /**
     * 从结果缓冲区解析 VE 结果 (简化版 - 40 字节结构)
     */
    private VECompletionResult parseVEResult(MemorySegment buffer, int index) {
        long offset = index * VE_RESULT_SIZE;
        
        int chunkX = buffer.get(ValueLayout.JAVA_INT, offset);
        int chunkZ = buffer.get(ValueLayout.JAVA_INT, offset + 4);
        int surfaceSectionY = buffer.get(ValueLayout.JAVA_INT, offset + 8);
        
        // 读取 taskTypes[24] (从 offset + 12 开始)
        byte[] taskTypes = new byte[TASK_TYPES_COUNT];
        for (int i = 0; i < TASK_TYPES_COUNT; i++) {
            taskTypes[i] = buffer.get(ValueLayout.JAVA_BYTE, offset + TASK_TYPES_OFFSET + i);
        }
        
        return new VECompletionResult(chunkX, chunkZ, surfaceSectionY, taskTypes);
    }
    
    // ========================================================================
    // 统计
    // ========================================================================
    
    public long getLastTimelineValue() {
        return lastTimelineValue.get();
    }
    
    public int getPendingRequestCount() {
        return pendingRequests.size();
    }
}
