package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.mc.scheduler.VanillaChunkCache;
import net.minecraft.server.level.ServerChunkCache;
import net.minecraft.server.level.ChunkHolder;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.status.ChunkStatus;

/**
 * ServerChunkCache 短路 Hook — 防止非主线程 getChunk 递归导致 StackOverflow
 *
 * <p>问题场景：FlowSched 后台线程调用 level.getChunk() → ServerChunkCache.getChunk()
 * → supplyAsync 到主线程 + join() 阻塞；主线程在 managedBlock 中处理这些请求时递归。</p>
 *
 * <p>解决方案（参考 C2ME shortcutGetChunk）：</p>
 * <ol>
 *   <li>非主线程调用时，先从 ChunkHolder (visibleChunkMap) 查找</li>
 *   <li>找不到时，从 VanillaChunkCache 查找（正在生成的 chunk）</li>
 *   <li>仍找不到时，<b>返回空 ChunkAccess 而非回退到原版路径</b>（原版会 supplyAsync+join 导致递归）</li>
 * </ol>
 */
public final class ServerChunkCacheHook {

    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(ServerChunkCacheHook.class);

    private ServerChunkCacheHook() {}

    /**
     * 非主线程 getChunk 完全替换。
     *
     * <p>由 ASM 注入：非主线程时直接 return 此方法的返回值（即使 null），
     * 永不走原版 supplyAsync+join 路径，彻底防止递归 StackOverflow。</p>
     *
     * @param self        ServerChunkCache 实例
     * @param mainThread  ServerChunkCache.mainThread (unused, kept for signature compat)
     * @param x           chunk X
     * @param z           chunk Z
     * @param status      请求的最低 ChunkStatus
     * @return ChunkAccess，或 null 如果不可用（调用者需处理 null）
     */
    public static ChunkAccess shortcircuitGetChunk(
            Object self, Thread mainThread, int x, int z, ChunkStatus status) {

        try {
            ServerChunkCache cache = (ServerChunkCache) self;

            // 1. 从 visibleChunkMap 查找
            ChunkHolder holder = cache.chunkMap.getVisibleChunkIfPresent(ChunkPos.asLong(x, z));
            if (holder != null) {
                ChunkAccess chunk = holder.getChunkIfPresentUnchecked(status);
                if (chunk != null) {
                    return chunk;
                }
                // 降级：即使状态不够，返回已有的 EMPTY 级 chunk
                chunk = holder.getChunkIfPresentUnchecked(ChunkStatus.EMPTY);
                if (chunk != null) {
                    return chunk;
                }
            }

            // 2. 从 VanillaChunkCache 查找（正在 FlowSched 生成的 chunk）
            ChunkAccess cached = VanillaChunkCache.findBestChunk(x, z);
            if (cached != null) {
                return cached;
            }
        } catch (Throwable ignored) {
            // 不中断
        }

        // 3. 找不到 — 返回 null（ASM 保证非主线程不走原版 supplyAsync 路径）
        return null;
    }
}
