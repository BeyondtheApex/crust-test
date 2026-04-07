package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;

/**
 * GPU 完成事件 Ring Buffer 讀取器 (Native → Java)。
 *
 * 記憶體佈局:
 *   [0x00-0x3F]  GpuCompletionRingHeader (64 bytes)
 *   [0x40-...]   GpuCompletionEvent[capacity] (每個 16 bytes)
 *
 * Header:
 *   [0x00] writeIndex (uint32, atomic) — Native 寫
 *   [0x04] readIndex  (uint32, atomic) — Java 讀
 *   [0x08] capacity   (uint32)
 *   [0x0C] flags      (uint32)
 *
 * GpuCompletionEvent (16 bytes):
 *   [0x00] chunkX     int32
 *   [0x04] chunkZ     int32
 *   [0x08] status     uint8 (3=COMPLETE, 4=ERROR)
 *   [0x09] _pad[3]    padding
 *   [0x0C] requestId  uint32
 */
public final class GpuCompletionRingReader {

    private static final int HEADER_SIZE = 64;
    private static final int EVENT_SIZE = 16;

    private static final long OFFSET_WRITE_INDEX = 0x00;
    private static final long OFFSET_READ_INDEX = 0x04;
    private static final long OFFSET_CAPACITY = 0x08;

    // GpuCompletionEvent 字段偏移 (相對於 event 基地址)
    private static final long EVT_CHUNK_X = 0x00;
    private static final long EVT_CHUNK_Z = 0x04;
    private static final long EVT_STATUS = 0x08;
    private static final long EVT_REQUEST_ID = 0x0C;

    private MemorySegment ring;
    private int capacity;

    /**
     * 綁定到指定世界的 GPU 完成 ring buffer。
     */
    public boolean bind(int worldId) {
        long addr = CrustNative.crust_gpuCompletionRingAddress(worldId);
        long size = CrustNative.crust_gpuCompletionRingSize(worldId);
        if (addr == 0 || size == 0) return false;

        this.ring = MemorySegment.ofAddress(addr).reinterpret(size);
        this.capacity = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_CAPACITY);
        return true;
    }

    public boolean isBound() {
        return ring != null;
    }

    /**
     * 讀取可用的完成事件數量 (不消費)。
     */
    public int available() {
        if (ring == null) return 0;
        int writeIdx = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_WRITE_INDEX);
        int readIdx = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX);
        return writeIdx - readIdx;
    }

    /**
     * 排空所有完成事件，對每個事件呼叫 callback。
     *
     * @param callback 完成回調 (chunkX, chunkZ, status, requestId)
     * @return 處理的事件數量
     */
    public int drain(CompletionCallback callback) {
        if (ring == null) return 0;

        int writeIdx = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_WRITE_INDEX);
        int readIdx = ring.get(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX);
        int count = writeIdx - readIdx;
        if (count <= 0) return 0;

        for (int i = 0; i < count; i++) {
            int slot = (readIdx + i) % capacity;
            long base = HEADER_SIZE + (long) slot * EVENT_SIZE;

            int chunkX = ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + EVT_CHUNK_X);
            int chunkZ = ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + EVT_CHUNK_Z);
            int status = Byte.toUnsignedInt(ring.get(ValueLayout.JAVA_BYTE, base + EVT_STATUS));
            int requestId = ring.get(ValueLayout.JAVA_INT_UNALIGNED, base + EVT_REQUEST_ID);

            callback.onComplete(chunkX, chunkZ, status, requestId);
        }

        // store-release: 確保所有事件已讀取後再推進 readIndex
        ring.set(ValueLayout.JAVA_INT_UNALIGNED, OFFSET_READ_INDEX, writeIdx);
        return count;
    }

    /**
     * 完成事件回調介面。
     */
    @FunctionalInterface
    public interface CompletionCallback {
        /**
         * @param chunkX    區塊 X
         * @param chunkZ    區塊 Z
         * @param status    狀態 (3=COMPLETE, 4=ERROR)
         * @param requestId 請求 ID
         */
        void onComplete(int chunkX, int chunkZ, int status, int requestId);
    }
}
