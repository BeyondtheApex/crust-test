package com.beyondtheapex.crust.mc.scheduler;

import com.beyondtheapex.crust.bridge.generated.CrustNative;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ConcurrentLinkedQueue;

/**
 * 光照 Batch 调度器。
 *
 * 收集 INIT_LIGHT 完成且 r=1 邻居全部就绪的 chunk,
 * 批量调用 crust_lightChunkBatch() 触发 9色棋盘格并行 BFS。
 */
public final class LightBatchScheduler {

    private static final Logger LOGGER = LoggerFactory.getLogger("Crust/LightBatchScheduler");

    private final ConcurrentLinkedQueue<int[]> readyQueue = new ConcurrentLinkedQueue<>();
    private final int worldId;

    public LightBatchScheduler(int worldId) {
        this.worldId = worldId;
    }

    /**
     * 当某 chunk 完成 INIT_LIGHT 时调用。
     * 检查该 chunk 及其邻居是否也已完成 INIT_LIGHT,
     * 将就绪的加入 readyQueue。
     *
     * @param chunkX chunk X
     * @param chunkZ chunk Z
     * @param neighborChecker 检查某 chunk 是否达到指定状态的回调
     */
    public void onInitLightComplete(int chunkX, int chunkZ, NeighborStatusChecker neighborChecker) {
        // 检查自身和 8 邻居
        for (int dz = -1; dz <= 1; dz++) {
            for (int dx = -1; dx <= 1; dx++) {
                int tx = chunkX + dx;
                int tz = chunkZ + dz;
                if (allNeighborsReady(tx, tz, neighborChecker)) {
                    readyQueue.offer(new int[]{tx, tz});
                }
            }
        }
    }

    private boolean allNeighborsReady(int cx, int cz, NeighborStatusChecker checker) {
        for (int dz = -1; dz <= 1; dz++) {
            for (int dx = -1; dx <= 1; dx++) {
                if (!checker.hasReachedInitLight(cx + dx, cz + dz)) {
                    return false;
                }
            }
        }
        return true;
    }

    /**
     * 刷新就绪队列, 批量提交光照计算。
     *
     * @return 提交的 chunk 数
     */
    public int flush() {
        // drain all ready entries into a local list
        var batch = new ArrayList<int[]>();
        int[] item;
        while ((item = readyQueue.poll()) != null) {
            batch.add(item);
        }
        if (batch.isEmpty()) return 0;

        int count = batch.size();

        try (Arena arena = Arena.ofConfined()) {
            // 交错坐标数组 [x0,z0, x1,z1, ...]
            MemorySegment coords = arena.allocateArray(ValueLayout.JAVA_INT, count * 2);
            for (int i = 0; i < count; i++) {
                int[] xz = batch.get(i);
                coords.setAtIndex(ValueLayout.JAVA_INT, i * 2, xz[0]);
                coords.setAtIndex(ValueLayout.JAVA_INT, i * 2 + 1, xz[1]);
            }
            CrustNative.crust_lightChunkBatch(worldId, coords, count);
        }

        return count;
    }

    public int pendingCount() {
        return readyQueue.size();
    }

    public void clear() {
        readyQueue.clear();
    }

    /**
     * 邻居状态检查回调接口。
     */
    @FunctionalInterface
    public interface NeighborStatusChecker {
        boolean hasReachedInitLight(int chunkX, int chunkZ);
    }
}
