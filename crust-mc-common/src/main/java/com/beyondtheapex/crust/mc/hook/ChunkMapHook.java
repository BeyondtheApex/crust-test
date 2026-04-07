package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.mc.scheduler.*;
import com.beyondtheapex.crust.bridge.native_bridge.CrustChunk;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.server.level.GenerationChunkHolder;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.util.StaticCache2D;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.ProtoChunk;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.chunk.status.ChunkStep;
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

        ChunkPos pos = chunk.getPos();

        // 清理 FlowSched ticket（无论是否绑定 C++）
        // Column 的释放由 TheSectionSystem.onItemRemoval 负责：
        //   - 如果 FlowSched 还有 DEPENDENCY ticket（邻居依赖），holder 不会被移除，
        //     column 保留供后续阶段使用
        //   - 当所有 ticket（包括 DEPENDENCY）都清除后，onItemRemoval 负责释放 column
        TheSectionSystem system = CrustWorldManager.getSectionSystem(level);
        if (system != null) {
            boolean holderStillActive = system.onChunkUnload(pos.x, pos.z);
            if (holderStillActive) {
                // FlowSched 仍有 DEPENDENCY ticket → 延迟释放 column 到 onItemRemoval
                return;
            }
        }

        // FlowSched 无活跃 holder → 立即释放 column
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

        CrustChunk.unloadChunk(worldId, pos.x, pos.z);
    }

    // ========================================================================
    // applyStep — 委托给 FlowSched 异步执行（C2ME 风格）
    // ========================================================================

    /**
     * 替代 ChunkMap.applyStep() — 委托给 FlowSched 调度器异步执行。
     *
     * <p>由 ASM 在 applyStep HEAD 注入。返回 non-null 则短路原版逻辑;
     * 返回 null 则走原版。</p>
     *
     * <h2>C2ME 风格集成</h2>
     * <ol>
     *   <li>将 vanilla 的 {@code StaticCache2D} 存入 {@link VanillaChunkCache}，
     *       供 FlowSched 后台线程访问正在生成的 chunk</li>
     *   <li>调用 {@link TheSectionSystem#requestChunkAdvanceWithFuture} 向 FlowSched 提交请求</li>
     *   <li>返回异步 {@code CompletableFuture}（不阻塞！），vanilla 的 ChunkGenerationTask
     *       天然支持异步 future</li>
     *   <li>Future 完成时清理缓存并设置 chunk 的 persistedStatus</li>
     * </ol>
     *
     * @return CompletableFuture，或 null 表示走原版
     */
    public static CompletableFuture<ChunkAccess> applyStep(
            ServerLevel level,
            GenerationChunkHolder holder,
            ChunkStep step,
            StaticCache2D<GenerationChunkHolder> cache) {

        ChunkStatus targetStatus = step.targetStatus();

        // EMPTY: 由原版 scheduleChunkLoad 创建 ProtoChunk → 走原版
        if (targetStatus == ChunkStatus.EMPTY) {
            return null;
        }

        // FULL: ProtoChunk → LevelChunk 转换 → 走原版
        if (targetStatus == ChunkStatus.FULL) {
            return null;
        }

        // 获取父状态的 chunk
        ChunkAccess chunk = holder.getChunkIfPresentUnchecked(targetStatus.getParent());
        if (chunk == null) {
            return null; // 走原版
        }

        // 如果 chunk 已完成 FULL（ImposterProtoChunk），无需再生成
        if (chunk instanceof net.minecraft.world.level.chunk.ImposterProtoChunk) {
            return CompletableFuture.completedFuture(chunk);
        }

        ChunkPos pos = holder.getPos();

        // 1. 存入 vanilla cache — FlowSched 后台线程需要
        VanillaChunkCache.put(pos.x, pos.z, targetStatus, cache, chunk, step);

        // 2. 设置线程局部世界上下文
        CrustWorldManager.setCurrentThreadLevel(level);

        // 3. 获取 FlowSched 调度系统
        TheSectionSystem system = CrustWorldManager.getSectionSystem(level);
        if (system == null) {
            // FlowSched 未初始化，回退走原版
            VanillaChunkCache.remove(pos.x, pos.z, targetStatus);
            return null;
        }

        // 4. 映射 vanilla ChunkStatus → Section 生成状态
        SectionGenerationStatus sectionStatus =
                SectionGenerationStatus.fromVanillaStatus(targetStatus);
        if (sectionStatus == null) {
            VanillaChunkCache.remove(pos.x, pos.z, targetStatus);
            return null;
        }

        // 5. 向 FlowSched 提交异步请求 (Chunk 粒度调度: 只用 y=0 holder)
        int minY = level.getMinSectionY();
        int maxY = minY + level.getSectionsCount() - 1;

        CompletableFuture<Void> flowFuture;
        try {
            flowFuture = system.requestChunkAdvanceWithFuture(
                    pos.x, pos.z, minY, maxY, sectionStatus);
        } catch (Exception e) {
            LOGGER.error("[Crust] FlowSched submit error for {} at {}: {}",
                    targetStatus, pos, e.getMessage(), e);
            VanillaChunkCache.remove(pos.x, pos.z, targetStatus);
            return CompletableFuture.failedFuture(e);
        }

        // 6. 返回异步 future — 不阻塞！vanilla ChunkGenerationTask 天然支持
        return flowFuture.thenApply(v -> {
            // 清理缓存
            VanillaChunkCache.remove(pos.x, pos.z, targetStatus);
            // 设置 persisted status
            if (chunk instanceof ProtoChunk proto) {
                proto.setPersistedStatus(targetStatus);
            }
            return chunk;
        }).exceptionally(ex -> {
            LOGGER.error("[Crust] FlowSched execution error for {} at {}: {}",
                    targetStatus, pos, ex.getMessage(), ex);
            VanillaChunkCache.remove(pos.x, pos.z, targetStatus);
            throw new RuntimeException(ex);
        });
    }

    /** 清理世界相关缓存 */
    public static void cleanupBridge(ServerLevel level) {
        SectionTaskExecutor.cleanupWorld(level);
        VanillaChunkCache.clear();
    }
}
