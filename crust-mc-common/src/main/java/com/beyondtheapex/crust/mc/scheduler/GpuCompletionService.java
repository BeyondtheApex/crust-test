package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import net.minecraft.world.level.ChunkPos;

import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.locks.LockSupport;

/**
 * GPU 完成服務: 專用 Reader Thread 排空 CompletionRing,
 * 按 (chunkX, chunkZ) 索引 CompletableFuture 並 complete。
 *
 * <p>取代 RxJava 1ms 定時器輪詢:
 * <ul>
 *   <li>亞毫秒延遲 (spin → parkNanos vs 1ms interval)</li>
 *   <li>純 JDK, 無 RxJava 依賴</li>
 *   <li>職責單一: 只做完成事件分發</li>
 * </ul>
 *
 * <p>線程安全: futures map 使用 ConcurrentHashMap, CompletionRing 為單讀者 (此線程)。
 */
public final class GpuCompletionService {
    private static final org.slf4j.Logger LOGGER =
            org.slf4j.LoggerFactory.getLogger(GpuCompletionService.class);

    private static final long PARK_NANOS = 100_000L; // 100µs 空轉休眠

    private final GpuCompletionRingReader reader = new GpuCompletionRingReader();
    private final ConcurrentHashMap<Long, CompletableFuture<Void>> futures =
            new ConcurrentHashMap<>();
    private final AdaptiveBatchScheduler batchScheduler;

    private volatile Thread readerThread;
    private volatile boolean running;

    public GpuCompletionService(AdaptiveBatchScheduler batchScheduler) {
        this.batchScheduler = batchScheduler;
    }

    /**
     * 啟動完成服務: 綁定 CompletionRing + 啟動 Reader Thread。
     */
    public boolean start(int worldId) {
        if (!reader.bind(worldId)) {
            LOGGER.warn("[Crust] CompletionRing not available for world {}", worldId);
            return false;
        }
        running = true;
        readerThread = new Thread(this::readerLoop,
                "crust-gpu-completion-w" + worldId);
        readerThread.setDaemon(true);
        readerThread.start();
        LOGGER.info("[Crust] GpuCompletionService started for world {}", worldId);
        return true;
    }

    /**
     * 提交 GPU Noise 請求並返回 CompletableFuture。
     *
     * <p>此方法在寫入 ring 之前原子遞增 gpuInflightCount (gpuAcquire),
     * 確保 unloadChunk 看到此 column 正被 GPU 使用。
     *
     * @return Future, GPU 完成時 complete, 錯誤時 completeExceptionally
     */
    public CompletableFuture<Void> submit(int cx, int cz, long columnAddr) {
        // gpuAcquire: 原子遞增 ChunkColumn.gpuInflightCount (通過 C API, 避免 VarHandle byte 操作)
        if (columnAddr != 0) {
            CrustNative.crust_columnGpuAcquire(columnAddr);
        }

        var future = new CompletableFuture<Void>();
        long key = ChunkPos.asLong(cx, cz);
        futures.put(key, future);
        return future;
    }

    /**
     * Reader Thread 主循環。
     * 
     * 注意: tick() 已加 synchronized, 可安全被此線程和 submitGpuNoise 線程並發調用。
     */
    private void readerLoop() {
        while (running) {
            // 驅動 batch 提交 (確保入隊的請求被持續推送到 ring)
            try {
                batchScheduler.tick();
            } catch (Exception e) {
                LOGGER.error("[Crust] batchScheduler.tick() error", e);
            }

            // 排空 CompletionRing
            int drained = reader.drain((chunkX, chunkZ, status, requestId) -> {
                long key = ChunkPos.asLong(chunkX, chunkZ);
                CompletableFuture<Void> future = futures.remove(key);
                if (future == null) return; // 已取消或重複事件

                if (status == GpuRingWriter.STATUS_COMPLETE) {
                    future.complete(null);
                } else if (status == GpuRingWriter.STATUS_ERROR) {
                    future.completeExceptionally(new RuntimeException(
                            "GPU noise error at (" + chunkX + "," + chunkZ + ")"));
                } else {
                    future.completeExceptionally(new RuntimeException(
                            "GPU unexpected status " + status
                                    + " at (" + chunkX + "," + chunkZ + ")"));
                }
            });

            if (drained == 0) {
                LockSupport.parkNanos(PARK_NANOS);
            }
        }
    }

    /**
     * 取消指定 chunk 的待完成 Future (Java 側取消, 不等待 Native)。
     *
     * @return 被取消的 Future, 如果不存在返回 null
     */
    public CompletableFuture<Void> cancel(int cx, int cz) {
        long key = ChunkPos.asLong(cx, cz);
        return futures.remove(key);
    }

    /**
     * 關閉服務: 停止 Reader Thread, 取消所有待完成 Future。
     */
    public void shutdown() {
        running = false;
        Thread t = readerThread;
        if (t != null) {
            LockSupport.unpark(t);
            try { t.join(1000); } catch (InterruptedException ignored) {}
        }
        // 取消所有殘留 future
        futures.values().forEach(f -> f.cancel(false));
        futures.clear();
        LOGGER.info("[Crust] GpuCompletionService shutdown");
    }

    public boolean isRunning() {
        return running && readerThread != null && readerThread.isAlive();
    }

    public int pendingCount() {
        return futures.size();
    }
}
