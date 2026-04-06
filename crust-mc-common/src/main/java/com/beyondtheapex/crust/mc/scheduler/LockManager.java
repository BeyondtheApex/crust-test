package com.beyondtheapex.crust.mc.scheduler;

import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.locks.ReentrantLock;

/**
 * Lock Token 管理器 (借鉴 C2ME)。
 *
 * SURFACE / CARVERS / FEATURES 阶段可能跨 chunk 边界写入方块，
 * 需要细粒度锁防止相邻 chunk 同时执行产生数据竞争。
 *
 * 两种 LockUsage:
 * - WORLDGEN: 用于 SURFACE/CARVERS/FEATURES (r=1 邻居锁)
 * - LIGHTING: 用于 LIGHT 阶段 (与 WORLDGEN 不冲突)
 *
 * 通知驱动: 释放锁时自动唤醒等待中的任务, 消除 Observable.interval 轮询。
 */
public final class LockManager {

    public enum LockUsage {
        WORLDGEN,
        LIGHTING
    }

    private record LockKey(long packedPos, LockUsage usage) {}

    private final ConcurrentHashMap<LockKey, ReentrantLock> locks = new ConcurrentHashMap<>();

    // === Per-key 等待队列 (消除 thundering herd) ===
    private final ConcurrentHashMap<LockKey, ConcurrentLinkedQueue<Runnable>> perKeyWaiters = new ConcurrentHashMap<>();

    /**
     * 获取指定 chunk 位置和用途对应的锁。
     * 锁会在首次访问时懒创建。
     */
    public ReentrantLock getLock(int chunkX, int chunkZ, LockUsage usage) {
        long packed = ((long) chunkX << 32) | (chunkZ & 0xFFFFFFFFL);
        return locks.computeIfAbsent(new LockKey(packed, usage), k -> new ReentrantLock());
    }

    /**
     * 尝试获取 chunk 及其 radius 范围邻居的所有锁。
     * radius=0: 只锁中心 (1 个)。radius=1: 3×3 (9 个)。
     * 全部获取成功返回 true，任一失败则释放已获取的锁并返回 false。
     *
     * 使用 tryLock 避免死锁 (同 C2ME 策略)。
     */
    public boolean tryAcquireLocks(int chunkX, int chunkZ, int radius, LockUsage usage) {
        return tryAcquireLocksInternal(chunkX, chunkZ, radius, usage) == null;
    }

    /**
     * 内部实现: 返回 null 表示成功, 返回阻塞的 LockKey 表示失败。
     */
    private LockKey tryAcquireLocksInternal(int chunkX, int chunkZ, int radius, LockUsage usage) {
        int side = 2 * radius + 1;
        int total = side * side;
        ReentrantLock[] acquired = new ReentrantLock[total];
        int count = 0;

        for (int dz = -radius; dz <= radius; dz++) {
            for (int dx = -radius; dx <= radius; dx++) {
                ReentrantLock lock = getLock(chunkX + dx, chunkZ + dz, usage);
                if (lock.tryLock()) {
                    acquired[count++] = lock;
                } else {
                    // 回滚已获取的锁
                    for (int i = 0; i < count; i++) {
                        acquired[i].unlock();
                    }
                    long packed = ((long) (chunkX + dx) << 32) | ((chunkZ + dz) & 0xFFFFFFFFL);
                    return new LockKey(packed, usage);
                }
            }
        }
        return null; // 全部获取成功
    }

    /**
     * 尝试获取锁; 失败时注册 retryCallback 到阻塞 key 的等待队列 (per-key, 无 thundering herd)。
     *
     * <p>返回 true 表示锁已成功获取 (调用者负责释放); false 表示失败且 callback 已注册。</p>
     *
     * <p>包含 double-check: 注册后再次检查阻塞锁是否已释放, 避免 lost wakeup。</p>
     */
    public boolean tryAcquireOrWait(int chunkX, int chunkZ, int radius, LockUsage usage,
                                     Runnable retryCallback) {
        LockKey blockerKey = tryAcquireLocksInternal(chunkX, chunkZ, radius, usage);
        if (blockerKey == null) return true; // 成功

        // 注册到阻塞 key 的等待队列
        perKeyWaiters.computeIfAbsent(blockerKey, k -> new ConcurrentLinkedQueue<>())
                .add(retryCallback);

        // Double-check: 如果阻塞锁已在注册后释放, 手动触发唤醒
        ReentrantLock lock = locks.get(blockerKey);
        if (lock != null && !lock.isLocked()) {
            wakeWaitersForKey(blockerKey);
        }

        return false;
    }

    /**
     * 释放 chunk 及其 radius 范围邻居的所有锁。
     * 释放后只唤醒等待已释放 key 的任务 (per-key, 无 thundering herd)。
     */
    public void releaseLocks(int chunkX, int chunkZ, int radius, LockUsage usage) {
        for (int dz = -radius; dz <= radius; dz++) {
            for (int dx = -radius; dx <= radius; dx++) {
                int x = chunkX + dx, z = chunkZ + dz;
                ReentrantLock lock = getLock(x, z, usage);
                if (lock.isHeldByCurrentThread()) {
                    lock.unlock();
                    long packed = ((long) x << 32) | (z & 0xFFFFFFFFL);
                    wakeWaitersForKey(new LockKey(packed, usage));
                }
            }
        }
    }

    /**
     * 唤醒等待指定 key 的所有任务, 提交到后台 executor 重试。
     */
    private void wakeWaitersForKey(LockKey key) {
        ConcurrentLinkedQueue<Runnable> waiters = perKeyWaiters.remove(key);
        if (waiters == null) return;
        Runnable r;
        while ((r = waiters.poll()) != null) {
            ChunkSystemExecutors.consolidatingBackgroundExecutor.execute(r);
        }
    }

    /**
     * 尝试获取 chunk 及其 r=1 邻居的所有锁 (共 9 个)。
     * 便捷方法, 等同于 tryAcquireLocks(cx, cz, 1, usage)。
     */
    public boolean tryAcquireNeighborLocks(int chunkX, int chunkZ, LockUsage usage) {
        return tryAcquireLocks(chunkX, chunkZ, 1, usage);
    }

    /**
     * 释放 chunk 及其 r=1 邻居的所有锁。
     * 便捷方法, 等同于 releaseLocks(cx, cz, 1, usage)。
     */
    public void releaseNeighborLocks(int chunkX, int chunkZ, LockUsage usage) {
        releaseLocks(chunkX, chunkZ, 1, usage);
    }

    /**
     * 清理指定区域的锁 (世界卸载时)。
     */
    public void clear() {
        locks.clear();
        perKeyWaiters.clear();
    }

    public int lockCount() {
        return locks.size();
    }

    /**
     * 移除指定 chunk 的所有锁 (chunk 卸载时)。
     * 假设卸载时不会有正在持锁的任务。
     */
    public void evictLocks(int chunkX, int chunkZ) {
        long packed = ((long) chunkX << 32) | (chunkZ & 0xFFFFFFFFL);
        for (LockUsage usage : LockUsage.values()) {
            locks.remove(new LockKey(packed, usage));
        }
    }
}
