package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.bridge.CrustConfig;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.mc.api.ICrustChunk;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.ChunkSectionBinder;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.mc.core.GlobalDirtyFlag;
import com.beyondtheapex.crust.mc.core.LevelChunkCore;
import com.beyondtheapex.crust.mc.scheduler.TheSectionSystem;
import com.beyondtheapex.crust.bridge.native_bridge.CrustSection;
import net.minecraft.core.BlockPos;
import net.minecraft.core.Registry;
import net.minecraft.core.registries.Registries;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.LevelHeightAccessor;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.chunk.ChunkAccess;
import net.minecraft.world.level.chunk.ImposterProtoChunk;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

/**
 * ChunkHook — ASM 注入的静态入口点（ChunkAccess + LevelChunk）
 *
 * <h2>ChunkAccess 钩子</h2>
 * <ul>
 *   <li>{@link #onChunkAccessInit} — 构造函数末尾，绑定 Section</li>
 *   <li>{@link #onMarkUnsaved} — markUnsaved() 时设置全局脏标志</li>
 *   <li>{@link #isUnsavedOverride} — isUnsaved() 额外检查 C++ 侧脏数据</li>
 * </ul>
 *
 * <h2>LevelChunk 钩子</h2>
 * <ul>
 *   <li>{@link #onSetBlockEntity} — setBlockEntity 前委托给 Core</li>
 *   <li>{@link #onRemoveBlockEntity} — removeBlockEntity 前委托给 Core</li>
 *   <li>{@link #onSetLoaded} — setLoaded 时绑定/卸载 chunk</li>
 * </ul>
 */
public final class ChunkHook {

    private static final Logger LOGGER = LoggerFactory.getLogger(ChunkHook.class);

    private ChunkHook() {}

    // ========================================================================
    // ChunkAccess hooks
    // ========================================================================

    /**
     * ChunkAccess 构造函数末尾调用。绑定所有 Section 到 C++。
     * 从 heightAccessor（通常是 Level）提取 biome 注册表。
     *
     * @param self           ChunkAccess 实例
     * @param chunkPos       区块位置
     * @param sections       Section 数组
     * @param heightAccessor 高度访问器（通常是 Level/ServerLevel）
     */
    public static void onChunkAccessInit(ChunkAccess self,
                                         ChunkPos chunkPos,
                                         LevelChunkSection[] sections,
                                         LevelHeightAccessor heightAccessor) {
        // 跳过 ImposterProtoChunk（只是包装器）
        if (self instanceof ImposterProtoChunk) {
            return;
        }

        // 检查第一个 Section 是否已绑定（复用 ProtoChunk 的 Section）
        if (sections.length > 0 && sections[0] != null
                && sections[0] instanceof ICrustSection cs && cs.ba_crust$isBound()) {
            return;
        }

        // 从 Level 获取 biome 注册表
        Registry<Biome> biomeRegistry = null;
        if (heightAccessor instanceof Level level) {
            biomeRegistry = level.registryAccess().lookupOrThrow(Registries.BIOME);
        }
        if (biomeRegistry == null) {
            LOGGER.warn("[Crust] Cannot resolve biome registry from heightAccessor: {}",
                    heightAccessor.getClass().getName());
            return;
        }

        ChunkSectionBinder.bindSectionsOnConstruct(
                sections, chunkPos, heightAccessor, biomeRegistry);

        // ProtoChunk 生成阶段启用 bulkMode：直接 FFM 内存读写，跳过 native downcall
        if (!(self instanceof LevelChunk)) {
            for (LevelChunkSection section : sections) {
                if (section instanceof ICrustSection cs && cs.ba_crust$isBound()) {
                    cs.ba_crust$setBulkMode(true);
                }
            }
        }
    }

    /**
     * markUnsaved() 时设置全局脏标志。
     */
    public static void onMarkUnsaved() {
        GlobalDirtyFlag.markDirty();
    }

    /**
     * isUnsaved() 覆盖：如果 Java 的 unsaved=false，
     * 额外检查 C++ 是否有未保存的 Section。
     *
     * @return Boolean.TRUE 强制返回 true，null 不干预
     */
    public static Boolean isUnsavedOverride(ChunkAccess self,
                                            boolean javaUnsaved,
                                            ChunkPos chunkPos,
                                            LevelHeightAccessor heightAccessor) {
        if (self instanceof ImposterProtoChunk) return null;
        if (javaUnsaved) return null; // Java 已经 true，不需要额外检查

        int worldId = ChunkSectionBinder.getWorldIdFromHeightAccessor(heightAccessor);
        if (worldId >= 0
                && CrustSection.chunkHasUnsavedSections(worldId, chunkPos.x, chunkPos.z)) {
            return Boolean.TRUE;
        }
        return null;
    }

    // ========================================================================
    // LevelChunk hooks
    // ========================================================================

    /**
     * setBlockEntity 前委托给 LevelChunkCore。
     */
    public static void onSetBlockEntity(LevelChunk self, BlockEntity blockEntity) {
        LevelChunkCore core = getOrInitCore(self);
        if (core != null) {
            core.setBlockEntity(blockEntity);
        }
    }

    /**
     * removeBlockEntity 前委托给 LevelChunkCore。
     */
    public static void onRemoveBlockEntity(LevelChunk self, BlockPos pos) {
        LevelChunkCore core = getOrInitCore(self);
        if (core != null) {
            core.removeBlockEntity(pos);
        }
    }

    /**
     * setLoaded 钩子：
     *   loaded=true  → 绑定 chunk（如果尚未绑定）
     *   loaded=false → 保存并卸载
     */
    public static void onSetLoaded(LevelChunk self, boolean loaded, Level level) {
        if (loaded) {
            if (self instanceof ICrustChunk chunk && !chunk.ba_crust$isBound()) {
                if (level instanceof ServerLevel) {
                    int worldId = CrustWorldManager.getWorldId(level);
                    if (worldId >= 0) {
                        ChunkPos pos = self.getPos();
                        chunk.ba_crust$bind(worldId, pos.x, pos.z);
                    }
                }
            }
        } else {
            // 清理 FlowSched ticket
            if (level instanceof ServerLevel serverLevel) {
                TheSectionSystem system = CrustWorldManager.getSectionSystem(serverLevel);
                if (system != null) {
                    ChunkPos pos = self.getPos();
                    system.onChunkUnload(pos.x, pos.z);
                }
            }
            if (self instanceof ICrustChunk chunk && chunk.ba_crust$isBound()) {
                ChunkPos chunkPos = new ChunkPos(
                        chunk.ba_crust$getChunkX(), chunk.ba_crust$getChunkZ());
                ChunkSectionBinder.saveAndUnloadOnDispose(level, chunkPos);
                chunk.ba_crust$release();
            }
        }
    }

    // ========================================================================
    // Internal — LevelChunkCore 管理
    // ========================================================================

    private static LevelChunkCore getOrInitCore(LevelChunk self) {
        if (!(self instanceof ChunkCoreHolder holder)) return null;
        LevelChunkCore core = holder.ba_crust$getChunkCore();
        if (core == null) return null;
        Level level = self.getLevel();
        if (level == null || level.isClientSide()) return null;
        core.setLevel(level);
        return core;
    }

    /**
     * 内部接口：ASM 在 LevelChunk 上生成的 core getter。
     */
    public interface ChunkCoreHolder {
        LevelChunkCore ba_crust$getChunkCore();
    }
}
