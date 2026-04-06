package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * GPU 生成请求 Ring Buffer 写入器。
 *
 * 内存布局:
 *   [0x00-0x3F]  GpuGenRingHeader (64 bytes)
 *   [0x40-...]   GpuGenRequest[capacity] (每个 32 bytes)
 *
 * Header:
 *   [0x00] writeIndex (uint32, atomic)
 *   [0x04] readIndex  (uint32, atomic)
 *   [0x08] capacity   (uint32)
 *
 * GpuGenRequest (32 bytes):
 *   [0x00] chunkX          int32
 *   [0x04] chunkZ          int32
 *   [0x08] sectionMask     uint32
 *   [0x0C] beardifierMask  uint32
 *   [0x10] columnAddr      uint64
 *   [0x18] requestId       uint16
 *   [0x1A] priority        uint8
 *   [0x1B] status          uint8  (写入 1=PENDING)
 *   [0x1C] playerDistance  uint16
 *   [0x1E] unlockValue     uint16
 */
public final class GpuRingWriter {

    private static final int HEADER_SIZE = 64;
    private static final int REQUEST_SIZE = 32;

    // 与 C++ GpuGenStatus 枚举对齐
    public static final int STATUS_EMPTY = 0;
    public static final int STATUS_PENDING = 1;
    public static final int STATUS_PROCESSING = 2;
    public static final int STATUS_COMPLETE = 3;
    public static final int STATUS_ERROR = 4;

    private static final long OFFSET_WRITE_INDEX = 0x00;
    private static final long OFFSET_READ_INDEX = 0x04;
    private static final long OFFSET_CAPACITY = 0x08;
    // Header 共享计时字段 (Native ReadbackThread 写入, Java 直读)
    private static final long OFFSET_LAST_JOB_DURATION_US = 0x20; // uint64 atomic
    private static final long OFFSET_INFLIGHT_COUNT = 0x28;       // uint32 atomic

    // GpuGenRequest 字段偏移 (相对于 slot 基地址)
    private static final long REQ_CHUNK_X = 0x00;
    private static final long REQ_CHUNK_Z = 0x04;
    private static final long REQ_SECTION_MASK = 0x08;
    private static final long REQ_BEARDIFIER_MASK = 0x0C;
    private static final long REQ_COLUMN_ADDR = 0x10;
    private static final long REQ_REQUEST_ID = 0x18;
    private static final long REQ_PRIORITY = 0x1A;
    private static final long REQ_STATUS = 0x1B;
    private static final long REQ_PLAYER_DISTANCE = 0x1C;
    private static final long REQ_UNLOCK_VALUE = 0x1E;

    private MemorySegment ring;
    private int capacity;
    private short nextRequestId;
    private int lastWriteIndex; // 上次 write() 时的 writeIndex，供调用方记录

    /**
     * 绑定到指定世界的 GPU 生成 ring buffer。
     */
    public boolean bind(int worldId) {
        long addr = CrustNative.crust_gpuGenRingAddress(worldId);
        long size = CrustNative.crust_gpuGenRingSize(worldId);
        if (addr == 0 || size == 0) return false;

        this.ring = MemorySegment.ofAddress(addr).reinterpret(size);
        this.capacity = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_CAPACITY);
        this.nextRequestId = 0;
        return true;
    }

    /**
     * 写入一个生成请求到 ring buffer。
     * 返回写入的 writeIndex (可用于 readRequestStatus 轮询), 如果 ring 已满返回 -1。
     */
    public int write(BucketPriorityQueue.Entry entry, byte priority) {
        if (ring == null) return -1;

        int writeIdx = readWriteIndex();
        int readIdx = readReadIndex();

        // ring 满检测
        if (writeIdx - readIdx >= capacity) return -1;

        int slot = writeIdx % capacity;
        long base = HEADER_SIZE + (long) slot * REQUEST_SIZE;
        short rid = nextRequestId++;

        ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_CHUNK_X, entry.chunkX());
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_CHUNK_Z, entry.chunkZ());
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_SECTION_MASK, entry.sectionMask());
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_BEARDIFIER_MASK, entry.beardifierMask());
        ring.set(ValueLayout.JAVA_LONG_UNALIGNED, base + REQ_COLUMN_ADDR, entry.columnAddr());
        ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + REQ_REQUEST_ID, rid);
        ring.set(ValueLayout.JAVA_BYTE, base + REQ_PRIORITY, priority);
        ring.set(ValueLayout.JAVA_BYTE, base + REQ_STATUS, (byte) STATUS_PENDING);
        ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + REQ_PLAYER_DISTANCE,
                (short) entry.playerDistance());
        ring.set(ValueLayout.JAVA_SHORT_UNALIGNED, base + REQ_UNLOCK_VALUE,
                (short) entry.unlockValue());

        // store-release: 确保所有字段写入对 native 可见后再更新 writeIndex
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_WRITE_INDEX, writeIdx + 1);
        lastWriteIndex = writeIdx;
        return writeIdx;
    }

    /**
     * 批量写入, 返回成功写入的数量。
     */
    public int writeBatch(java.util.List<BucketPriorityQueue.Entry> entries, byte priority) {
        int written = 0;
        for (var entry : entries) {
            if (write(entry, priority) < 0) break;
            written++;
        }
        return written;
    }

    /**
     * Ring buffer 中可用的空闲 slot 数。
     */
    public int availableSlots() {
        if (ring == null) return 0;
        return capacity - (readWriteIndex() - readReadIndex());
    }

    public boolean isBound() {
        return ring != null;
    }

    /**
     * 读取指定 writeIndex 对应的请求状态。
     * 用于 GPU 完成轮询 (共享内存直读, 零 FFM 调用)。
     *
     * @param writeIndex write() 返回的 writeIndex
     * @return 状态码 (STATUS_PENDING/PROCESSING/COMPLETE/ERROR)
     */
    public int readRequestStatus(int writeIndex) {
        if (ring == null) return STATUS_ERROR;
        int slot = writeIndex % capacity;
        long base = HEADER_SIZE + (long) slot * REQUEST_SIZE;
        return Byte.toUnsignedInt(ring.get(ValueLayout.JAVA_BYTE, base + REQ_STATUS));
    }

    /**
     * 读取指定请求的 beardifierMask。
     * 用于判断是否需要 Beardifier 二阶段。
     */
    public int readRequestBeardifierMask(int writeIndex) {
        if (ring == null) return 0;
        int slot = writeIndex % capacity;
        long base = HEADER_SIZE + (long) slot * REQUEST_SIZE;
        return ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_BEARDIFIER_MASK);
    }

    /**
     * 扫描 ring buffer 查找指定 chunkX/chunkZ 的请求。
     * 搜索范围: [readIndex, writeIndex)。
     * 返回找到的最高状态, 未找到返回 STATUS_EMPTY。
     */
    public int scanForChunkStatus(int chunkX, int chunkZ) {
        if (ring == null) return STATUS_ERROR;
        int readIdx = readReadIndex();
        int writeIdx = readWriteIndex();
        int bestStatus = STATUS_EMPTY;
        for (int i = readIdx; i < writeIdx; i++) {
            int slot = i % capacity;
            long base = HEADER_SIZE + (long) slot * REQUEST_SIZE;
            int cx = ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_CHUNK_X);
            int cz = ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + REQ_CHUNK_Z);
            if (cx == chunkX && cz == chunkZ) {
                int status = Byte.toUnsignedInt(ring.get(ValueLayout.JAVA_BYTE, base + REQ_STATUS));
                if (status > bestStatus) bestStatus = status;
            }
        }
        return bestStatus;
    }

    /**
     * 读取最近一次 GPU Job 耗时 (微秒)。
     * Native ReadbackThread 在 job 完成时写入 header, Java 直读共享内存。
     */
    public long readLastJobDurationUs() {
        if (ring == null) return 0;
        return ring.get(ValueLayout.JAVA_LONG_UNALIGNED, OFFSET_LAST_JOB_DURATION_US);
    }

    /**
     * 读取当前 inflight chunk 数 (已 claim 但未完成)。
     * Native PrepThread claim 时递增, ReadbackThread 完成时递减。
     */
    public int readInflightCount() {
        if (ring == null) return 0;
        return ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_INFLIGHT_COUNT);
    }

    private int readWriteIndex() {
        return ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_WRITE_INDEX);
    }

    private int readReadIndex() {
        return ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX);
    }
}
