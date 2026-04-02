package com.beyondtheapex.crust.mc.hook;

import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Optional;
import java.util.concurrent.CompletableFuture;

/**
 * ChunkMapHook — ASM 注入的静态入口点（ChunkMap I/O 拦截）
 *
 * <p>当前阶段：跳过 .mca 读写，所有区块强制重新生成。</p>
 *
 * <h2>钩子</h2>
 * <ul>
 *   <li>{@link #readChunk} — 替代原版 readChunk，返回空 → 触发世界生成</li>
 *   <li>{@link #save} — 替代原版 save，直接返回 true → 跳过 .mca 写入</li>
 * </ul>
 */
public final class ChunkMapHook {

    private static final Logger LOGGER = LoggerFactory.getLogger(ChunkMapHook.class);
    private static boolean loggedOnce = false;

    private ChunkMapHook() {}

    /**
     * 替代 ChunkMap.readChunk(ChunkPos)。
     * 始终返回空 Optional → 触发世界重新生成。
     */
    public static CompletableFuture<Optional<CompoundTag>> readChunk(Object self, ChunkPos pos) {
        if (!loggedOnce) {
            LOGGER.info("[Crust] ChunkMap.readChunk intercepted — skipping .mca, forcing regeneration");
            loggedOnce = true;
        }
        return CompletableFuture.completedFuture(Optional.empty());
    }

    /**
     * 替代 ChunkMap.save(ChunkAccess)。
     * 直接返回 true → 跳过 .mca 写入。
     */
    public static boolean save(Object self, ChunkAccess chunk) {
        // 标记 chunk 已保存，防止重复尝试
        chunk.tryMarkSaved();
        return true;
    }
}
