package com.beyondtheapex.crust.mc.scheduler;

import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.Executor;
import java.util.concurrent.Semaphore;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicIntegerArray;

/**
 * 简化版全局优先级执行器 (借鉴 C2ME ExecutorManager)。
 *
 * <p>使用 64 优先级桶 + Semaphore 驱动的工作线程:
 * <ul>
 *   <li>0=最高优先级, 63=最低</li>
 *   <li>工作线程始终从最高优先级取任务</li>
 *   <li>Semaphore 唤醒机制 (无轮询)</li>
 * </ul>
 */
public final class PriorityExecutorManager {

    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(PriorityExecutorManager.class);
    private static final int PRIORITY_COUNT = 64;

    @SuppressWarnings("unchecked")
    private final ConcurrentLinkedQueue<Runnable>[] buckets = new ConcurrentLinkedQueue[PRIORITY_COUNT];
    private final AtomicIntegerArray bucketCounts = new AtomicIntegerArray(PRIORITY_COUNT);
    private final Semaphore waitObj = new Semaphore(0);
    private final Thread[] workers;
    private volatile boolean shutdown = false;

    public PriorityExecutorManager(int workerCount, String namePrefix, int threadPriority) {
        for (int i = 0; i < PRIORITY_COUNT; i++) {
            buckets[i] = new ConcurrentLinkedQueue<>();
        }
        workers = new Thread[workerCount];
        AtomicInteger counter = new AtomicInteger(0);
        for (int i = 0; i < workerCount; i++) {
            Thread t = new Thread(this::workerLoop, namePrefix + counter.getAndIncrement());
            t.setDaemon(true);
            t.setPriority(threadPriority);
            t.start();
            workers[i] = t;
        }
        LOGGER.info("[Crust] PriorityExecutorManager started: {} workers, priority {}", workerCount, threadPriority);
    }

    private void workerLoop() {
        while (!shutdown) {
            waitObj.acquireUninterruptibly();
            if (shutdown) break;

            Runnable task = dequeue();
            if (task != null) {
                try {
                    task.run();
                } catch (Throwable t) {
                    LOGGER.error("[Crust] Uncaught exception in priority executor", t);
                }
            }
        }
    }

    private Runnable dequeue() {
        for (int i = 0; i < PRIORITY_COUNT; i++) {
            if (bucketCounts.get(i) == 0) continue;
            Runnable r = buckets[i].poll();
            if (r != null) {
                bucketCounts.decrementAndGet(i);
                return r;
            }
        }
        return null;
    }

    /**
     * 提交任务到指定优先级桶。
     */
    public void schedule(Runnable runnable, int priority) {
        buckets[priority].add(runnable);
        bucketCounts.incrementAndGet(priority);
        waitObj.release(1);
    }

    /**
     * 返回固定优先级的 Executor 视图。
     */
    public Executor executor(int priority) {
        return runnable -> schedule(runnable, priority);
    }

    public void shutdown() {
        shutdown = true;
        waitObj.release(workers.length * 128);
    }
}
