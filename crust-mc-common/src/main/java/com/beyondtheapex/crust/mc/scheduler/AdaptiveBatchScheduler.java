package com.beyondtheapex.crust.mc.scheduler;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.BiConsumer;

/**
 * GPU 自适应 Batch 调度器。
 *
 * 通过查询 native 帧时序 API 估算 GPU 状态,
 * 在合适时机从 BucketPriorityQueue 取出 chunk 写入 ring buffer。
 *
 * 决策逻辑 (5 级优先):
 *   1. 紧急模式: 下游严重饥饿 → 立即提交
 *   2. 硬超时: 避免无限等待
 *   3. 冷却期: 刚提交不久 → 等待
 *   4. 窗口期: GPU 帧接近完成 → 提交
 *   5. 默认: 不提交
 */
public final class AdaptiveBatchScheduler {

    private static final Logger LOGGER = LoggerFactory.getLogger("Crust/AdaptiveBatchScheduler");

    // 可调参数
    private float submitWindowRatio = 0.7f;
    private float maxWaitMs = 8.0f;
    private float minWaitMs = 0.5f;
    private int maxBatchSize = 256;
    private int urgentThreshold = 128;

    // EMA 帧时间估算
    private float estimatedFrameMs = 5.0f;
    private static final float EMA_ALPHA = 0.3f;

    // 状态
    private long lastSubmitTimeNs = 0;
    private long lastKnownJobDurationUs = 0;
    private long lastInflightBecameZeroNs = 0; // inflight→0 的时刻
    private boolean wasInflightZero = true;

    // 外部依赖
    private final BucketPriorityQueue queue;
    private final GpuRingWriter ringWriter;
    private final AtomicInteger downstreamWaiting;

    /**
     * 写入成功后的回调: (entry, writeIndex) → 用于 O(1) 完成轮询。
     * 由 TheSectionSystem 设置, 记录 chunkPos → writeIndex 映射。
     */
    private volatile BiConsumer<BucketPriorityQueue.Entry, Integer> writeCallback;

    public AdaptiveBatchScheduler(BucketPriorityQueue queue, GpuRingWriter ringWriter,
                                   AtomicInteger downstreamWaiting) {
        this.queue = queue;
        this.ringWriter = ringWriter;
        this.downstreamWaiting = downstreamWaiting;
    }

    public void setWriteCallback(BiConsumer<BucketPriorityQueue.Entry, Integer> callback) {
        this.writeCallback = callback;
    }

    /**
     * 如果决定提交, 自动从 queue 取出并写入 ring buffer。
     *
     * @return 实际写入 ring buffer 的 chunk 数
     */
    public int tick() {
        if (!ringWriter.isBound() || queue.isEmpty()) return 0;

        updateFrameTimeEstimate();

        int readyCount = queue.totalSize();
        int starvedCount = downstreamWaiting.get();
        float timeSinceSubmitMs = getTimeSinceSubmitMs();
        float gpuProgress = estimateGpuProgress();

        int batchSize = 0;

        // 1. 紧急模式
        if (starvedCount > urgentThreshold && readyCount > 0) {
            batchSize = Math.min(readyCount, maxBatchSize);
        }
        // 2. 硬超时
        else if (timeSinceSubmitMs > maxWaitMs && readyCount > 0) {
            batchSize = Math.min(readyCount, maxBatchSize);
        }
        // 3. 冷却期
        else if (timeSinceSubmitMs < minWaitMs) {
            return 0;
        }
        // 4. 窗口期
        else if (gpuProgress >= submitWindowRatio && readyCount > 0) {
            float remainingMs = estimatedFrameMs * (1.0f - gpuProgress);
            if (remainingMs < 1.0f || readyCount >= 64) {
                batchSize = Math.min(readyCount, maxBatchSize);
            }
        }

        if (batchSize <= 0) return 0;

        // 限制为 ring 可用空间
        int available = ringWriter.availableSlots();
        if (available <= 0) return 0;
        batchSize = Math.min(batchSize, available);

        List<BucketPriorityQueue.Entry> batch = queue.popBatch(batchSize);
        if (batch.isEmpty()) return 0;

        // 按桶序写入, priority 已由 BucketPriorityQueue 隐含
        int written = 0;
        BiConsumer<BucketPriorityQueue.Entry, Integer> cb = this.writeCallback;
        for (var entry : batch) {
            byte priority = derivePriority(entry);
            int writeIdx = ringWriter.write(entry, priority);
            if (writeIdx < 0) break;
            written++;
            if (cb != null) cb.accept(entry, writeIdx);
        }

        if (written > 0) {
            lastSubmitTimeNs = System.nanoTime();
        }

        // 未写入的 entry 放回队列
        for (int i = written; i < batch.size(); i++) {
            queue.push(batch.get(i));
        }

        return written;
    }

    private float estimateGpuProgress() {
        int inflight = ringWriter.readInflightCount();
        long lastJobUs = ringWriter.readLastJobDurationUs();

        // 追踪 inflight→0 时刻, 用于估算空闲时长
        if (inflight == 0) {
            if (!wasInflightZero) {
                lastInflightBecameZeroNs = System.nanoTime();
                wasInflightZero = true;
            }
            return 1.0f;   // GPU 空闲
        }
        wasInflightZero = false;
        if (lastJobUs == 0) return 0.0f;   // 无历史数据

        // 用 Java 端计算的空闲时长近似
        long idleUs = (lastInflightBecameZeroNs > 0)
                ? (System.nanoTime() - lastInflightBecameZeroNs) / 1000L
                : 0L;
        return Math.min(1.0f, (float) idleUs / lastJobUs);
    }

    private void updateFrameTimeEstimate() {
        long jobUs = ringWriter.readLastJobDurationUs();
        if (jobUs > 0 && jobUs != lastKnownJobDurationUs) {
            lastKnownJobDurationUs = jobUs;
            float actualMs = jobUs / 1000.0f;
            estimatedFrameMs = EMA_ALPHA * actualMs + (1 - EMA_ALPHA) * estimatedFrameMs;
        }
    }

    private float getTimeSinceSubmitMs() {
        if (lastSubmitTimeNs == 0) return Float.MAX_VALUE;
        return (System.nanoTime() - lastSubmitTimeNs) / 1_000_000.0f;
    }

    private byte derivePriority(BucketPriorityQueue.Entry entry) {
        if (entry.playerDistance() < 4) return 0;  // URGENT
        if (entry.playerDistance() < 8) return 1;  // HIGH
        if (entry.playerDistance() < 32) return 2; // NORMAL
        return 3;                                   // LOW
    }

    // === 参数调整 ===

    public void setSubmitWindowRatio(float ratio) { this.submitWindowRatio = ratio; }
    public void setMaxWaitMs(float ms) { this.maxWaitMs = ms; }
    public void setMinWaitMs(float ms) { this.minWaitMs = ms; }
    public void setMaxBatchSize(int size) { this.maxBatchSize = size; }
    public void setUrgentThreshold(int threshold) { this.urgentThreshold = threshold; }

    // === Telemetry ===

    public float getEstimatedFrameMs() { return estimatedFrameMs; }
    public int getQueueSize() { return queue.totalSize(); }
}
