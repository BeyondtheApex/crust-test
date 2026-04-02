package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import com.beyondtheapex.crust.bridge.native_bridge.CrustWorld;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.function.Consumer;

/**
 * Section 任务队列 (Queue B)
 * 
 * 管理 Section 生成任务的提交和调度。
 * 
 * 设计原则：
 * 1. 被动 VE 触发 - 提交未分类的 Section 时自动触发 VE
 * 2. 延迟执行 - 未分类的 Section 在 VE 完成后重新入队
 * 3. 任务类型感知 - 根据 taskType 选择不同的处理策略
 * 
 * 工作流程：
 * ┌─────────────────────────────────────────────────────────────────┐
 * │ 提交 Section 任务                                               │
 * │    ↓                                                            │
 * │ 读取 Section.task_type_                                         │
 * │    ↓                                                            │
 * │ UNCLASSIFIED (0)?                                               │
 * │    ├─ YES → 触发 VE + 加入 pending 队列                         │
 * │    └─ NO  → 直接加入执行队列                                    │
 * └─────────────────────────────────────────────────────────────────┘
 */
@SuppressWarnings("preview")
public class SectionQueue {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(SectionQueue.class);

    
    // Section 请求队列内存布局常量
    private static final int SECTION_QUEUE_HEADER_SIZE = 64;
    private static final int SECTION_REQUEST_SIZE = 32;
    private static final int OFFSET_WRITE_INDEX = 0;
    private static final int OFFSET_READ_INDEX = 4;
    private static final int OFFSET_CAPACITY = 8;
    private static final int REQUEST_OFFSET_CHUNK_X = 0;
    private static final int REQUEST_OFFSET_CHUNK_Z = 4;
    private static final int REQUEST_OFFSET_SECTION_Y = 8;
    private static final int REQUEST_OFFSET_TASK_TYPE = 9;
    private static final int REQUEST_OFFSET_SURFACE_Y = 12;
    private static final int REQUEST_OFFSET_COLUMN_PTR = 16;
    private static final int REQUEST_OFFSET_SECTION_PTR = 24;
    
    private final int worldId;
    private final VETaskSubmitter veTaskSubmitter;
    
    /** Native Section 队列共享内存 */
    private MemorySegment nativeQueue;
    private int queueCapacity;
    
    /** 待执行的 Section 任务 */
    private final ConcurrentLinkedQueue<SectionTask> readyQueue = new ConcurrentLinkedQueue<>();
    
    /** 等待 VE 完成的 Section 任务 */
    private final ConcurrentLinkedQueue<SectionTask> pendingVEQueue = new ConcurrentLinkedQueue<>();
    
    /** 
     * Section 任务记录
     * 
     * 存储 Column 指针避免重复查询。
     * 原版生成流程中，Column 在 LevelChunk 绑定时已获取。
     */
    public record SectionTask(
        int chunkX,
        int chunkZ,
        int sectionY,
        MemorySegment columnPtr  // ChunkColumn 指针 (从绑定时传入)
    ) {
        /** 获取 Column 地址 (用于日志等场景) */
        public long columnAddress() {
            return columnPtr != null ? columnPtr.address() : 0L;
        }
    }
    
    public SectionQueue(int worldId, VETaskSubmitter veTaskSubmitter) {
        this.worldId = worldId;
        this.veTaskSubmitter = veTaskSubmitter;
        
        // 初始化 Native Section 队列
        initNativeQueue();
    }
    
    /**
     * 初始化 Native Section 队列
     */
    private void initNativeQueue() {
        long queueAddr = CrustWorld.getSectionQueueAddress(worldId);
        long queueSize = CrustWorld.getSectionQueueSize(worldId);
        
        if (queueAddr == 0 || queueSize == 0) {
            LOGGER.warn("[SectionQueue] Native Section queue not available for world {}", worldId);
            nativeQueue = null;
            queueCapacity = 0;
            return;
        }
        
        nativeQueue = MemorySegment.ofAddress(queueAddr).reinterpret(queueSize);
        queueCapacity = nativeQueue.get(ValueLayout.JAVA_INT, OFFSET_CAPACITY);
        
        LOGGER.info("[SectionQueue] Native queue initialized: addr={}, size={}, capacity={}",
            Long.toHexString(queueAddr), queueSize, queueCapacity);
    }
    
    /**
     * 提交 Section 任务 (使用已有的 Column 指针)
     * 
     * 推荐方式：原版生成流程中 Column 指针在绑定时已获取，直接传入。
     * 
     * 如果 Section 未分类 (taskType == UNCLASSIFIED)，则先触发 VE 并延迟任务。
     * 否则直接加入执行队列。
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z  
     * @param sectionY Section Y
     * @param columnPtr 已有的 ChunkColumn 指针
     * @return true 如果任务已入队 (ready 或 pending)
     */
    public boolean submitSection(int chunkX, int chunkZ, int sectionY, MemorySegment columnPtr) {
        if (columnPtr == null) {
            LOGGER.warn("[SectionQueue] null columnPtr for ({},{}) sectionY={}", 
                chunkX, chunkZ, sectionY);
            return false;
        }
        
        return submitSectionWithColumn(chunkX, chunkZ, sectionY, columnPtr);
    }
    
    /**
     * 提交 Section 任务 (仅坐标版，需要查询 Column)
     * 
     * 备用方式：当没有现成的 Column 指针时使用。
     * 尽量避免使用此方法，因为涉及额外的 JNI 调用。
     * 
     * @deprecated 优先使用 {@link #submitSection(int, int, int, MemorySegment)}
     */
    @Deprecated
    public boolean submitSectionByCoords(int chunkX, int chunkZ, int sectionY) {
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (columnPtr == null) {
            LOGGER.warn("[SectionQueue] Column not found for ({},{}) sectionY={}", 
                chunkX, chunkZ, sectionY);
            return false;
        }
        
        return submitSectionWithColumn(chunkX, chunkZ, sectionY, columnPtr);
    }
    
    /**
     * 提交 Section 任务 (内部实现)
     */
    private boolean submitSectionWithColumn(int chunkX, int chunkZ, int sectionY, 
                                            MemorySegment columnPtr) {
        // 读取 Section 的 taskType
        int taskType = readSectionTaskType(columnPtr, sectionY);
        
        SectionTask task = new SectionTask(chunkX, chunkZ, sectionY, columnPtr);
        
        if (taskType == CrustMemory.TASK_TYPE_UNCLASSIFIED) {
            // 未分类 - 触发 VE 并延迟任务
            return triggerVEAndDefer(task);
        } else {
            // 已分类 - 直接写入 Native 队列 (GPU 处理)
            return submitToNativeQueue(task, taskType);
        }
    }
    
    /**
     * 写入 Native Section 队列 (SPSC 无锁)
     */
    private boolean submitToNativeQueue(SectionTask task, int taskType) {
        if (nativeQueue == null) {
            // 回退到 Java 队列
            readyQueue.add(task);
            return true;
        }
        
        // SPSC 队列写入
        int writeIdx = nativeQueue.get(ValueLayout.JAVA_INT, OFFSET_WRITE_INDEX);
        int readIdx = nativeQueue.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX);
        
        // 检查队列是否满
        if (writeIdx - readIdx >= queueCapacity) {
            LOGGER.warn("[SectionQueue] Native queue full, using Java queue");
            readyQueue.add(task);
            return true;
        }
        
        // 计算请求槽位置
        int slotIdx = writeIdx % queueCapacity;
        long slotOffset = SECTION_QUEUE_HEADER_SIZE + (long) slotIdx * SECTION_REQUEST_SIZE;
        
        // 写入请求数据
        nativeQueue.set(ValueLayout.JAVA_INT, slotOffset + REQUEST_OFFSET_CHUNK_X, task.chunkX);
        nativeQueue.set(ValueLayout.JAVA_INT, slotOffset + REQUEST_OFFSET_CHUNK_Z, task.chunkZ);
        nativeQueue.set(ValueLayout.JAVA_BYTE, slotOffset + REQUEST_OFFSET_SECTION_Y, (byte) task.sectionY);
        nativeQueue.set(ValueLayout.JAVA_BYTE, slotOffset + REQUEST_OFFSET_TASK_TYPE, (byte) taskType);
        
        // surfaceY - 从 VE 结果获取
        int surfaceY = getSurfaceY(task.columnPtr);
        nativeQueue.set(ValueLayout.JAVA_INT, slotOffset + REQUEST_OFFSET_SURFACE_Y, surfaceY);
        
        // 指针
        nativeQueue.set(ValueLayout.JAVA_LONG, slotOffset + REQUEST_OFFSET_COLUMN_PTR, 
            task.columnPtr.address());
        
        // Section 指针 (从 Column 获取)
        MemorySegment sectionPtr = CrustNative.crust_getColumnSection(task.columnPtr, task.sectionY);
        nativeQueue.set(ValueLayout.JAVA_LONG, slotOffset + REQUEST_OFFSET_SECTION_PTR,
            sectionPtr != null ? sectionPtr.address() : 0L);
        
        // 原子更新 writeIndex
        nativeQueue.set(ValueLayout.JAVA_INT, OFFSET_WRITE_INDEX, writeIdx + 1);
        
        return true;
    }
    
    /**
     * 获取表面 Y (从 VE 结果)
     */
    private int getSurfaceY(MemorySegment columnPtr) {
        // 简化实现: 使用固定值，后续从 coarseExistMask 计算
        return 64;
    }
    
    /**
     * 触发 VE 并延迟 Section 任务
     */
    private boolean triggerVEAndDefer(SectionTask task) {
        // 检查 Chunk 的 VE 是否已在处理中
        if (!isVEInProgress(task.chunkX, task.chunkZ)) {
            // 提交 VE 任务 (使用 task 中已有的 columnPtr)
            boolean submitted = veTaskSubmitter.submitChunkWithColumn(
                task.chunkX, task.chunkZ, task.columnPtr);
            
            if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
                LOGGER.debug("[SectionQueue] Triggered VE for ({},{}) due to section {}", 
                    task.chunkX, task.chunkZ, task.sectionY);
            }
            
            if (!submitted) {
                LOGGER.warn("[SectionQueue] Failed to submit VE for ({},{})", 
                    task.chunkX, task.chunkZ);
            }
        }
        
        // 加入待处理队列
        pendingVEQueue.add(task);
        return true;
    }
    
    /**
     * 检查 VE 是否在处理中
     * TODO: 实现精确的 VE 状态跟踪
     */
    private boolean isVEInProgress(int chunkX, int chunkZ) {
        // 简化实现：每次都提交 VE，由 VETaskSubmitter 去重
        return false;
    }
    
    /**
     * 读取 Section 的 taskType
     */
    private int readSectionTaskType(MemorySegment columnPtr, int sectionY) {
        try {
            MemorySegment sectionPtr = CrustNative.crust_getColumnSection(columnPtr, sectionY);
            if (sectionPtr == null || sectionPtr.address() == 0L) {
                // Section 不存在，返回 UNCLASSIFIED 触发 VE
                return CrustMemory.TASK_TYPE_UNCLASSIFIED;
            }
            
            sectionPtr = sectionPtr.reinterpret(CrustMemory.SECTION_HEADER_SIZE);
            return sectionPtr.get(ValueLayout.JAVA_BYTE, CrustMemory.SECTION_OFFSET_TASK_TYPE) & 0xFF;
        } catch (Throwable e) {
            return CrustMemory.TASK_TYPE_UNCLASSIFIED;
        }
    }
    
    // ========================================================================
    // VE 完成后的处理
    // ========================================================================
    
    /**
     * VE 完成回调
     * 
     * 当 VE 完成后，检查 pending 队列中该 Chunk 的所有 Section，
     * 重新读取 taskType 并移入 ready 队列。
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     */
    public void onVECompleted(int chunkX, int chunkZ) {
        // 遍历 pending 队列，找出属于该 Chunk 的任务
        int movedCount = 0;
        var iterator = pendingVEQueue.iterator();
        while (iterator.hasNext()) {
            SectionTask task = iterator.next();
            if (task.chunkX == chunkX && task.chunkZ == chunkZ) {
                iterator.remove();
                readyQueue.add(task);
                movedCount++;
            }
        }
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG && movedCount > 0) {
            LOGGER.debug("[SectionQueue] Moved {} sections to ready queue for chunk ({},{})", 
                movedCount, chunkX, chunkZ);
        }
    }
    
    // ========================================================================
    // 任务获取
    // ========================================================================
    
    /**
     * 获取下一个就绪的 Section 任务
     * @return 任务，队列为空返回 null
     */
    public SectionTask pollReady() {
        return readyQueue.poll();
    }
    
    /**
     * 批量获取就绪的 Section 任务
     * @param maxCount 最大获取数量
     * @param consumer 任务消费者
     * @return 实际获取数量
     */
    public int drainReady(int maxCount, Consumer<SectionTask> consumer) {
        int count = 0;
        while (count < maxCount) {
            SectionTask task = readyQueue.poll();
            if (task == null) break;
            consumer.accept(task);
            count++;
        }
        return count;
    }
    
    // ========================================================================
    // 状态查询
    // ========================================================================
    
    /** 获取就绪队列大小 */
    public int getReadyQueueSize() {
        return readyQueue.size();
    }
    
    /** 获取待处理队列大小 */
    public int getPendingQueueSize() {
        return pendingVEQueue.size();
    }
    
    /** 队列是否为空 */
    public boolean isEmpty() {
        return readyQueue.isEmpty() && pendingVEQueue.isEmpty();
    }
}
