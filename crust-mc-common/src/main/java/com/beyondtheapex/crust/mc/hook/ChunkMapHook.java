package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.ChunkSectionBinder;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.Optional;
import java.util.concurrent.CompletableFuture;

/**
 * ChunkMapHook — ASM 注入的静态入口点（ChunkMap I/O 拦截 + 区块生命周期）
 *
 * <h2>钩子</h2>
 * <ul>
 *   <li>{@link #readChunk} — 替代原版 readChunk，返回空 → 触发世界生成</li>
 *   <li>{@link #save} — 替代原版 save，直接返回 true → 跳过 .mca 写入</li>
 *   <li>{@link #onNonLevelChunkDrop} — scheduleUnload HEAD，清理非 LevelChunk 的 C++ Column</li>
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

    /**
     * scheduleUnload HEAD 调用：清理非 LevelChunk（ProtoChunk 等）的 C++ Column。
     *
     * <p>LevelChunk 的生命周期由 {@code setLoaded(false)} 管理；
     * ProtoChunk 没有该回调，如果不在此处清理，其 C++ Column 和 RegionTable 条目
     * 将永远留在共享内存中，导致 GUI 2D Map 上出现"边框"泄漏。</p>
     *
     * @param chunk 即将被 scheduleUnload 的非 LevelChunk（ProtoChunk / ImposterProtoChunk）
     * @param level 所属 ServerLevel
     */
    public static void onNonLevelChunkDrop(ChunkAccess chunk, ServerLevel level) {
        if (!NativeLoader.isInitialized()) return;
        if (chunk instanceof LevelChunk) return; // 安全检查 — LevelChunk 由 setLoaded(false) 处理

        // 检查 Sections 是否绑定到 C++
        LevelChunkSection[] sections = chunk.getSections();
        if (sections.length == 0) return;

        boolean hasBound = false;
        for (LevelChunkSection section : sections) {
            if (section instanceof ICrustSection cs && cs.ba_crust$isBound()) {
                hasBound = true;
                break;
            }
        }
        if (!hasBound) return;

        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) return;

        ChunkPos pos = chunk.getPos();
        CrustChunk.unloadChunk(worldId, pos.x, pos.z);
    }
}
