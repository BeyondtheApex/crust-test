package com.beyondtheapex.crust.mc.scheduler;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.ArrayDeque;
import java.util.Queue;
import java.util.concurrent.Executor;

/**
 * 调度执行器 — C2ME 风格 Consolidation Queue。
 *
 * <p>防止 updateChunkScheduling → FlowSched markDirty → 递归执行器调用导致 StackOverflow。</p>
 *
 * <h2>工作原理</h2>
 * <ol>
 *   <li>第一个任务提交时，设置 ThreadLocal 队列并在 backing executor 上执行</li>
 *   <li>执行过程中产生的后续任务只入队（不创建新线程）</li>
 *   <li>第一个任务完成后，drain 队列中所有积压任务</li>
 *   <li>清理 ThreadLocal</li>
 * </ol>
 *
 * <p>参考 C2ME ChunkSystemExecutors.java 的 consolidatingBackgroundExecutor。</p>
 */
public final class ChunkSystemExecutors {

    private static final Logger LOGGER = LoggerFactory.getLogger(ChunkSystemExecutors.class);

    /**
     * 线程局部合并队列。非 null 表示当前线程正在合并阶段。
     */
    public static final ThreadLocal<Queue<Runnable>> CONSOLIDATING_QUEUE = new ThreadLocal<>();

    /**
     * 全局优先级执行器 (64 桶, Semaphore 驱动, 0=最高优先级)。
     * FlowSched tick 使用 priority=15 (同 C2ME)。
     */
    private static final int THREAD_COUNT = Math.max(2, Runtime.getRuntime().availableProcessors() - 2);
    public static final PriorityExecutorManager prioritizedScheduler =
            new PriorityExecutorManager(THREAD_COUNT, "crust-worker-", Thread.NORM_PRIORITY - 1);

    /**
     * 实际的后台执行器 — 固定 priority=15 (与 C2ME 一致)。
     */
    public static final Executor backingBackgroundExecutor = prioritizedScheduler.executor(15);

    /**
     * 合并执行器：防止递归。
     *
     * <ul>
     *   <li>若当前线程已在合并阶段 → 仅入队</li>
     *   <li>否则 → 提交到 backing executor，在其中启动合并循环</li>
     * </ul>
     */
    public static final Executor consolidatingBackgroundExecutor = command -> {
        Queue<Runnable> queue = CONSOLIDATING_QUEUE.get();
        if (queue != null) {
            // 已在合并阶段，直接入队
            queue.add(command);
            return;
        }
        // 第一次进入，提交到 backing executor
        consolidatingRoot(command);
    };

    private static void consolidatingRoot(Runnable initialCommand) {
        backingBackgroundExecutor.execute(() -> {
            Queue<Runnable> queue = new ArrayDeque<>();
            queue.add(initialCommand);
            CONSOLIDATING_QUEUE.set(queue);
            try {
                while (!queue.isEmpty()) {
                    Runnable task = queue.poll();
                    try {
                        task.run();
                    } catch (Exception e) {
                        LOGGER.error("[Crust] Error in consolidating executor", e);
                    }
                }
            } finally {
                CONSOLIDATING_QUEUE.remove();
            }
        });
    }

    /**
     * 在当前线程上开始合并阶段（用于 updateChunks 场景）。
     * 返回收集到的任务队列。调用者负责在 finally 中处理队列。
     *
     * @return 合并队列，或 null 如果已经在合并阶段
     */
    public static Queue<Runnable> beginConsolidation() {
        if (CONSOLIDATING_QUEUE.get() != null) {
            return null; // 已在合并阶段
        }
        Queue<Runnable> queue = new ArrayDeque<>();
        CONSOLIDATING_QUEUE.set(queue);
        return queue;
    }

    /**
     * 结束合并阶段，将收集的任务批量提交到 backing executor。
     */
    public static void endConsolidation(Queue<Runnable> queue) {
        if (queue == null) return;
        CONSOLIDATING_QUEUE.remove();

        if (!queue.isEmpty()) {
            backingBackgroundExecutor.execute(() -> {
                while (!queue.isEmpty()) {
                    Runnable task = queue.poll();
                    try {
                        task.run();
                    } catch (Exception e) {
                        LOGGER.error("[Crust] Error flushing consolidation queue", e);
                    }
                }
            });
        }
    }

    private ChunkSystemExecutors() {}
}
