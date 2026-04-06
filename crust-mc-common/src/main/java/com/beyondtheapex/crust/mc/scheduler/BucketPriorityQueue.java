package com.beyondtheapex.crust.mc.scheduler;

import net.minecraft.core.SectionPos;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * 8-桶优先级队列，用于 GPU Noise 阶段就绪 chunk 的排序。
 *
 * 桶 0-3: 按 unlockValue 分 (高 unlockValue 优先，能解锁更多下游)
 * 桶 4-7: 按 playerDistance 分 (近距优先)
 *
 * O(1) 入队, O(batch) 出队。线程安全通过外部同步保证。
 */
public final class BucketPriorityQueue {

    public static final int BUCKET_COUNT = 8;

    public record Entry(
            SectionPos pos,
            int chunkX,
            int chunkZ,
            int unlockValue,
            int playerDistance,
            long columnAddr,
            int sectionMask,
            int beardifierMask
    ) {}

    @SuppressWarnings("unchecked")
    private final ArrayDeque<Entry>[] buckets = new ArrayDeque[BUCKET_COUNT];
    private final AtomicInteger totalSize = new AtomicInteger();

    // 可调阈值
    private int[] unlockThresholds = {7, 5, 3, 1};
    private int[] distThresholds = {8, 16, 32};

    public BucketPriorityQueue() {
        for (int i = 0; i < BUCKET_COUNT; i++) {
            buckets[i] = new ArrayDeque<>();
        }
    }

    private int getBucket(int unlockValue, int playerDist) {
        for (int i = 0; i < unlockThresholds.length; i++) {
            if (unlockValue >= unlockThresholds[i]) return i;
        }
        for (int i = 0; i < distThresholds.length; i++) {
            if (playerDist < distThresholds[i]) return 4 + i;
        }
        return 7;
    }

    public synchronized void push(Entry entry) {
        int b = getBucket(entry.unlockValue(), entry.playerDistance());
        buckets[b].addLast(entry);
        totalSize.incrementAndGet();
    }

    public synchronized List<Entry> popBatch(int maxCount) {
        var result = new ArrayList<Entry>(Math.min(maxCount, totalSize.get()));
        for (int b = 0; b < BUCKET_COUNT && result.size() < maxCount; b++) {
            var bucket = buckets[b];
            while (!bucket.isEmpty() && result.size() < maxCount) {
                result.add(bucket.pollFirst());
                totalSize.decrementAndGet();
            }
        }
        return result;
    }

    public int totalSize() {
        return totalSize.get();
    }

    public boolean isEmpty() {
        return totalSize.get() == 0;
    }

    public synchronized void clear() {
        for (int i = 0; i < BUCKET_COUNT; i++) {
            buckets[i].clear();
        }
        totalSize.set(0);
    }

    public void setUnlockThresholds(int[] thresholds) {
        this.unlockThresholds = thresholds;
    }

    public void setDistThresholds(int[] thresholds) {
        this.distThresholds = thresholds;
    }
}
