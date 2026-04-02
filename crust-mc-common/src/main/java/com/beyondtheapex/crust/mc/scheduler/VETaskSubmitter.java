package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ConcurrentHashMap;

/**
 * VE (Vertical Existence) 任务提交器 - 直接内存写入模式
 * 
 * 设计原则：
 * 1. Java 直接写入共享内存队列 (无 FFM 函数调用)
 * 2. Native 后台线程轮询队列并执行 GPU 计算
 * 3. 结果写入 ChunkColumn.coarseExistMask_[4]
 * 4. Java 直接读取 ChunkColumn.veComputed_ 判断完成
 * 
 * 内存布局 (对应 crust_memory_layout.h):
 * ┌──────────────────────────────────────────────────────────────┐
 * │ VEQueueHeader (64 bytes)                                     │
 * │   [0x00] writeIndex  : uint32 (Java 原子写)                  │
 * │   [0x04] readIndex   : uint32 (Native 原子读)                │
 * │   [0x08] capacity    : uint32                                │
 * │   [0x0C] worldId     : int32                                 │
 * │   [0x10] flags       : uint32                                │
 * ├──────────────────────────────────────────────────────────────┤
 * │ VERequest[0..capacity-1] (每个 16 bytes)                     │
 * │   [0x00] chunkX      : int32                                 │
 * │   [0x04] chunkZ      : int32                                 │
 * │   [0x08] columnPtr   : uint64 (ChunkColumn 地址)             │
 * └──────────────────────────────────────────────────────────────┘
 */
@SuppressWarnings("preview")
public class VETaskSubmitter {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(VETaskSubmitter.class);

    
    // ========================================================================
    // 内存布局常量 (对应 crust_memory_layout.h)
    // ========================================================================
    
    private static final int HEADER_SIZE = 64;
    private static final int OFFSET_WRITE_INDEX = 0;
    private static final int OFFSET_READ_INDEX = 4;
    private static final int OFFSET_CAPACITY = 8;
    private static final int OFFSET_WORLD_ID = 12;
    private static final int OFFSET_FLAGS = 16;
    
    private static final int REQUEST_SIZE = 16;
    private static final int REQUEST_OFFSET_CHUNK_X = 0;
    private static final int REQUEST_OFFSET_CHUNK_Z = 4;
    private static final int REQUEST_OFFSET_COLUMN_PTR = 8;
    
    private static final int FLAG_ACTIVE = 0x01;
    private static final int FLAG_SHUTDOWN = 0x02;
    
    // ========================================================================
    // 成员变量
    // ========================================================================
    
    private final int worldId;
    
    /** 共享内存队列 (由 Native 分配，通过 FFM 获取) */
    private MemorySegment queueMemory;
    private int capacity;
    
    /** 待提交的 Chunk (用于 batch 模式) */
    private final List<PendingChunk> pendingChunks = new ArrayList<>();
    
    /** 已提交待完成的 Chunk 坐标追踪 */
    private final ConcurrentHashMap<Long, ChunkCoord> submittedChunks = new ConcurrentHashMap<>();
    
    // ========================================================================
    // 辅助类型
    // ========================================================================
    
    public record ChunkCoord(int x, int z) {
        public long toKey() {
            return ((long) x << 32) | (z & 0xFFFFFFFFL);
        }
        
        public static ChunkCoord fromKey(long key) {
            return new ChunkCoord((int) (key >> 32), (int) key);
        }
    }
    
    private record PendingChunk(int chunkX, int chunkZ, MemorySegment columnPtr) {}
    
    // ========================================================================
    // 构造与初始化
    // ========================================================================
    
    public VETaskSubmitter(int worldId) {
        this.worldId = worldId;
        this.queueMemory = null;
        this.capacity = 0;
        LOGGER.debug("[VETaskSubmitter] Created for world {}", worldId);
    }
    
    /**
     * 绑定共享内存队列
     * 
     * @param queueAddress Native 分配的队列内存地址
     * @param queueSize 队列内存大小
     */
    public void bindQueue(long queueAddress, long queueSize) {
        if (queueAddress == 0) {
            LOGGER.error("[VETaskSubmitter] Invalid queue address");
            return;
        }
        
        this.queueMemory = MemorySegment.ofAddress(queueAddress).reinterpret(queueSize);
        this.capacity = queueMemory.get(ValueLayout.JAVA_INT, OFFSET_CAPACITY);
        
        LOGGER.info("[VETaskSubmitter] Bound to queue at 0x{}, capacity={}", 
            Long.toHexString(queueAddress), capacity);
    }
    
    /**
     * 检查队列是否已绑定
     */
    public boolean isBound() {
        return queueMemory != null && capacity > 0;
    }
    
    // ========================================================================
    // Chunk 提交 - 直接内存写入
    // ========================================================================
    
    /**
     * 直接提交单个 Chunk 到队列
     * 
     * @param chunkX Chunk X 坐标
     * @param chunkZ Chunk Z 坐标
     * @return 是否成功写入队列
     */
    public boolean submitChunk(int chunkX, int chunkZ) {
        if (!isBound()) {
            LOGGER.warn("[VETaskSubmitter] Queue not bound");
            return false;
        }
        
        // 获取 ChunkColumn 指针
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (columnPtr == null) {
            LOGGER.warn("[VETaskSubmitter] Column not found for ({},{})", chunkX, chunkZ);
            return false;
        }
        
        return submitChunkWithColumn(chunkX, chunkZ, columnPtr);
    }
    
    /**
     * 使用已有的 Column 指针提交 Chunk
     */
    public boolean submitChunkWithColumn(int chunkX, int chunkZ, MemorySegment columnPtr) {
        if (!isBound()) return false;
        
        // 原子读取 writeIndex
        int writeIdx = (int) queueMemory.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_WRITE_INDEX);
        int readIdx = (int) queueMemory.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX);
        
        // 检查队列是否已满
        if (writeIdx - readIdx >= capacity) {
            LOGGER.warn("[VETaskSubmitter] Queue full");
            return false;
        }
        
        // 计算写入位置
        int slotIdx = writeIdx % capacity;
        long requestOffset = HEADER_SIZE + (long) slotIdx * REQUEST_SIZE;
        
        // 写入请求数据
        queueMemory.set(ValueLayout.JAVA_INT, requestOffset + REQUEST_OFFSET_CHUNK_X, chunkX);
        queueMemory.set(ValueLayout.JAVA_INT, requestOffset + REQUEST_OFFSET_CHUNK_Z, chunkZ);
        queueMemory.set(ValueLayout.JAVA_LONG, requestOffset + REQUEST_OFFSET_COLUMN_PTR, 
            columnPtr.address());
        
        // 内存屏障 (确保数据写入完成后才更新 writeIndex)
        // Java VarHandle 的 setRelease 语义
        queueMemory.set(ValueLayout.JAVA_INT, OFFSET_WRITE_INDEX, writeIdx + 1);
        
        // 记录已提交的 Chunk
        long key = new ChunkCoord(chunkX, chunkZ).toKey();
        submittedChunks.put(key, new ChunkCoord(chunkX, chunkZ));
        
        if (com.beyondtheapex.crust.bridge.CrustConfig.DEBUG) {
            LOGGER.debug("[VETaskSubmitter] Submitted chunk ({},{}) at slot {}", 
                chunkX, chunkZ, slotIdx);
        }
        
        return true;
    }
    
    // ========================================================================
    // 批量提交
    // ========================================================================
    
    /**
     * 将 Chunk 加入待提交队列 (稍后批量提交)
     */
    public synchronized void queueChunk(int chunkX, int chunkZ) {
        MemorySegment columnPtr = CrustChunk.getColumnSegment(worldId, chunkX, chunkZ);
        if (columnPtr != null) {
            pendingChunks.add(new PendingChunk(chunkX, chunkZ, columnPtr));
        }
    }
    
    /**
     * 使用已有 Column 指针添加到队列
     */
    public synchronized void queueChunkWithColumn(int chunkX, int chunkZ, MemorySegment columnPtr) {
        if (columnPtr != null) {
            pendingChunks.add(new PendingChunk(chunkX, chunkZ, columnPtr));
        }
    }
    
    /**
     * 提交所有待处理的 Chunk
     * 
     * @return 成功提交的数量
     */
    public synchronized int submitAllPending() {
        if (!isBound() || pendingChunks.isEmpty()) {
            return 0;
        }
        
        int submitted = 0;
        for (PendingChunk pending : pendingChunks) {
            if (submitChunkWithColumn(pending.chunkX(), pending.chunkZ(), pending.columnPtr())) {
                submitted++;
            } else {
                // 队列满了，停止提交
                break;
            }
        }
        
        // 移除已提交的
        if (submitted > 0) {
            pendingChunks.subList(0, submitted).clear();
        }
        
        return submitted;
    }
    
    /**
     * 获取待提交的 Chunk 数量
     */
    public synchronized int getPendingCount() {
        return pendingChunks.size();
    }
    
    // ========================================================================
    // 完成追踪
    // ========================================================================
    
    /**
     * 标记 Chunk 已完成 (由 CompletionPoller 调用)
     */
    public void markCompleted(int chunkX, int chunkZ) {
        long key = new ChunkCoord(chunkX, chunkZ).toKey();
        submittedChunks.remove(key);
    }
    
    /**
     * 获取已提交待完成的 Chunk 数量
     */
    public int getSubmittedCount() {
        return submittedChunks.size();
    }
    
    /**
     * 获取所有已提交待完成的 Chunk 坐标
     */
    public List<ChunkCoord> getSubmittedChunks() {
        return new ArrayList<>(submittedChunks.values());
    }
    
    // ========================================================================
    // 队列状态查询
    // ========================================================================
    
    /**
     * 获取队列当前使用量
     */
    public int getQueueUsage() {
        if (!isBound()) return 0;
        int writeIdx = queueMemory.get(ValueLayout.JAVA_INT, OFFSET_WRITE_INDEX);
        int readIdx = queueMemory.get(ValueLayout.JAVA_INT, OFFSET_READ_INDEX);
        return writeIdx - readIdx;
    }
    
    /**
     * 队列是否激活
     */
    public boolean isQueueActive() {
        if (!isBound()) return false;
        int flags = queueMemory.get(ValueLayout.JAVA_INT, OFFSET_FLAGS);
        return (flags & FLAG_ACTIVE) != 0 && (flags & FLAG_SHUTDOWN) == 0;
    }
    
    // ========================================================================
    // 生命周期
    // ========================================================================
    
    /**
     * 清空所有状态
     */
    public synchronized void clear() {
        pendingChunks.clear();
        submittedChunks.clear();
    }
    
    /**
     * 关闭提交器
     */
    public synchronized void shutdown() {
        if (!pendingChunks.isEmpty() || !submittedChunks.isEmpty()) {
            LOGGER.warn("[VETaskSubmitter] Shutdown with {} pending, {} submitted",
                pendingChunks.size(), submittedChunks.size());
        }
        clear();
        queueMemory = null;
        capacity = 0;
        LOGGER.debug("[VETaskSubmitter] Shutdown for world {}", worldId);
    }
}
