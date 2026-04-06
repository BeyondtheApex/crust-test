package com.beyondtheapex.crust.mc.scheduler;

import net.minecraft.server.level.GenerationChunkHolder;
import net.minecraft.util.StaticCache2D;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.chunk.status.ChunkStep;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.concurrent.ConcurrentHashMap;

/**
 * 线程安全缓存：存储 vanilla applyStep 传入的 StaticCache2D 和 ChunkAccess。
 *
 * <p>FlowSched 后台线程需要访问正在生成的 chunk，但这些 chunk 可能还不在
 * ChunkMap.visibleChunkMap 中。此缓存将 vanilla 的 cache 从 applyStep 主线程
 * 透传到 FlowSched 工作线程。</p>
 *
 * <p>生命周期：applyStep() 入口 put → FlowSched 任务读取 → future 完成时 remove。</p>
 */
public final class VanillaChunkCache {

    private static final Logger LOGGER = LoggerFactory.getLogger(VanillaChunkCache.class);

    /**
     * 一个生成请求的完整上下文。
     */
    public record CacheEntry(
            StaticCache2D<GenerationChunkHolder> cache,
            ChunkAccess centerChunk,
            ChunkStep step
    ) {}

    /**
     * Key: ChunkPos.asLong(x, z) | ((long) targetStatus.getIndex() << 48)
     * 这样同一个 chunk 的不同状态请求不会冲突。
     */
    private static final ConcurrentHashMap<Long, CacheEntry> entries = new ConcurrentHashMap<>();

    private VanillaChunkCache() {}

    private static long makeKey(int chunkX, int chunkZ, ChunkStatus targetStatus) {
        long posKey = ChunkPos.asLong(chunkX, chunkZ);
        long statusBits = ((long) targetStatus.getIndex()) << 48;
        return posKey | statusBits;
    }

    /**
     * 存入 vanilla 的 cache（由 ChunkMapHook.applyStep 调用）。
     */
    public static void put(int chunkX, int chunkZ, ChunkStatus targetStatus,
                           StaticCache2D<GenerationChunkHolder> cache,
                           ChunkAccess centerChunk, ChunkStep step) {
        long key = makeKey(chunkX, chunkZ, targetStatus);
        entries.put(key, new CacheEntry(cache, centerChunk, step));
    }

    /**
     * 获取缓存条目。
     */
    public static CacheEntry get(int chunkX, int chunkZ, ChunkStatus targetStatus) {
        long key = makeKey(chunkX, chunkZ, targetStatus);
        return entries.get(key);
    }

    /**
     * 获取中心 chunk（简便方法，FlowSched 任务最常用）。
     */
    public static ChunkAccess getChunk(int chunkX, int chunkZ, ChunkStatus targetStatus) {
        CacheEntry entry = get(chunkX, chunkZ, targetStatus);
        return entry != null ? entry.centerChunk() : null;
    }

    /**
     * 获取指定位置的 ChunkAccess（从 cache 的邻居中查找）。
     */
    public static ChunkAccess getChunkFromCache(int chunkX, int chunkZ, ChunkStatus targetStatus,
                                                 int queryX, int queryZ, ChunkStatus queryStatus) {
        CacheEntry entry = get(chunkX, chunkZ, targetStatus);
        if (entry == null) return null;

        try {
            GenerationChunkHolder holder = entry.cache().get(queryX, queryZ);
            if (holder != null) {
                return holder.getChunkIfPresentUnchecked(queryStatus);
            }
        } catch (Exception e) {
            // cache 范围外
        }
        return null;
    }

    /**
     * 移除条目（生成完成后由 applyStep 的 future 回调调用）。
     */
    public static void remove(int chunkX, int chunkZ, ChunkStatus targetStatus) {
        long key = makeKey(chunkX, chunkZ, targetStatus);
        entries.remove(key);
    }

    /**
     * 查找指定 chunk 最高可用的 cache entry。
     * FlowSched 任务可能在不知道确切 targetStatus 的情况下需要 chunk。
     */
    public static ChunkAccess findBestChunk(int chunkX, int chunkZ) {
        ChunkAccess best = null;
        int bestStatus = -1;

        for (var entry : entries.entrySet()) {
            long key = entry.getKey();
            int ex = ChunkPos.getX(key);
            int ez = ChunkPos.getZ(key);
            if (ex == chunkX && ez == chunkZ) {
                CacheEntry ce = entry.getValue();
                if (ce.centerChunk() != null) {
                    int idx = ce.centerChunk().getPersistedStatus() != null
                            ? ce.centerChunk().getPersistedStatus().getIndex() : 0;
                    if (idx > bestStatus) {
                        bestStatus = idx;
                        best = ce.centerChunk();
                    }
                }
            }
        }
        return best;
    }

    /**
     * 清空所有缓存（世界卸载时调用）。
     */
    public static void clear() {
        entries.clear();
    }

    public static int size() {
        return entries.size();
    }
}
