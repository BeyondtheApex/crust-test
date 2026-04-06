package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.bridge.native_bridge.CrustLightEngineBridge;
import com.beyondtheapex.crust.mc.core.LightCore;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import net.minecraft.world.level.chunk.LightChunkGetter;
import net.minecraft.world.level.lighting.LayerLightEventListener;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import java.util.concurrent.ConcurrentHashMap;

/**
 * LightHook — ASM 注入的静态入口点（光照引擎拦截）
 *
 * <p>LevelLightEngine / ThreadedLevelLightEngine 的所有 ASM 拦截最终调用这里。
 * 每个方法接收 {@code Object self}（实际为 LevelLightEngine 实例）。</p>
 *
 * <h2>返回值约定</h2>
 * <ul>
 *   <li>返回 non-null   → 拦截成功，ASM 用返回值提前 RETURN</li>
 *   <li>返回 null        → 回退到原版逻辑</li>
 *   <li>boolean 方法返回 true → 取消原版 void 方法</li>
 * </ul>
 *
 * <h2>LightCore 管理</h2>
 * <p>每个 LevelLightEngine 实例对应一个 LightCore，通过 identity map 管理。
 * 在 {@link #onSetWorldId} 中创建并绑定。</p>
 */
public final class LightHook {

    private static final Logger LOGGER = LoggerFactory.getLogger(LightHook.class);

    /** LevelLightEngine instance → LightCore 映射（identity-based） */
    private static final ConcurrentHashMap<Object, LightCore> CORES = new ConcurrentHashMap<>();

    private LightHook() {}

    // ========================================================================
    // CrustLightEngineBridge 绑定
    // ========================================================================

    /**
     * 由 ASM 生成的 crust$setWorldId 方法调用。
     * 创建 LightCore 并绑定到该引擎实例。
     *
     * @param self        LevelLightEngine 实例
     * @param worldId     C++ 世界 ID
     * @param chunkSource 构造时捕获的 LightChunkGetter
     */
    public static void onSetWorldId(Object self, int worldId, Object chunkSource) {
        if (worldId < 0) {
            CORES.remove(self);
            return;
        }
        LightCore core = new LightCore();
        if (chunkSource instanceof LightChunkGetter lcg) {
            core.setChunkSource(lcg);
        }
        core.setWorldId(worldId);
        CORES.put(self, core);
        LOGGER.info("[Crust] LightHook bound engine {} to world {}", 
            Integer.toHexString(System.identityHashCode(self)), worldId);
    }

    /**
     * 由 ASM 生成的 crust$getWorldId 方法调用。
     */
    public static int onGetWorldId(Object self) {
        LightCore core = CORES.get(self);
        return core != null ? core.getWorldId() : -1;
    }

    /**
     * 引擎关闭/GC 时清理
     */
    public static void onClose(Object self) {
        CORES.remove(self);
    }

    // ========================================================================
    // LevelLightEngine 方法拦截
    // ========================================================================

    /**
     * checkBlock(BlockPos) → void
     * @return true = cancel vanilla, false = fall through
     */
    public static boolean checkBlock(Object self, BlockPos pos) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.checkBlock(pos);
            return true;
        }
        return false;
    }

    /**
     * runLightUpdates() → int
     * @return Integer if intercepted, null to fall through
     */
    public static Integer runLightUpdates(Object self) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            return core.runLightUpdates();
        }
        return null;
    }

    /**
     * hasLightWork() → boolean
     * @return Boolean if intercepted, null to fall through
     */
    public static Boolean hasLightWork(Object self) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            return core.hasLightWork();
        }
        return null;
    }

    /**
     * updateSectionStatus(SectionPos, boolean) → void
     * @return true = cancel vanilla
     */
    public static boolean updateSectionStatus(Object self, SectionPos pos, boolean isEmpty) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.updateSectionStatus(pos, isEmpty);
            return true;
        }
        return false;
    }

    /**
     * setLightEnabled(ChunkPos, boolean) → void
     * @return true = cancel vanilla
     */
    public static boolean setLightEnabled(Object self, ChunkPos pos, boolean enabled) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.setLightEnabled(pos, enabled);
            return true;
        }
        return false;
    }

    /**
     * propagateLightSources(ChunkPos) → void
     * @return true = cancel vanilla
     */
    public static boolean propagateLightSources(Object self, ChunkPos pos) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.propagateLightSources(pos);
            return true;
        }
        return false;
    }

    /**
     * getLayerListener(LightLayer) → LayerLightEventListener
     * @return non-null if intercepted, null to fall through
     */
    public static LayerLightEventListener getLayerListener(Object self, LightLayer layer) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            return core.getLayerListener(layer);
        }
        return null;
    }

    /**
     * getRawBrightness(BlockPos, int) → int
     * @return Integer if intercepted, null to fall through
     */
    public static Integer getRawBrightness(Object self, BlockPos pos, int ambientDarkness) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            return core.getRawBrightness(pos, ambientDarkness);
        }
        return null;
    }

    /**
     * queueSectionData(LightLayer, SectionPos, DataLayer) → void
     * @return true = cancel vanilla
     */
    public static boolean queueSectionData(Object self, LightLayer layer, SectionPos pos, DataLayer data) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.queueSectionData(layer, pos, data);
            return true;
        }
        return false;
    }

    /**
     * retainData(ChunkPos, boolean) → void
     * @return true = cancel vanilla
     */
    public static boolean retainData(Object self, ChunkPos pos, boolean retain) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            core.retainData(pos, retain);
            return true;
        }
        return false;
    }

    /**
     * lightOnInSection(SectionPos) → boolean
     * @return Boolean if intercepted, null to fall through
     */
    public static Boolean lightOnInSection(Object self, SectionPos pos) {
        LightCore core = CORES.get(self);
        if (core != null && core.isBound()) {
            return core.lightOnInSection(pos);
        }
        return null;
    }

    // ========================================================================
    // ThreadedLevelLightEngine 方法拦截
    // ========================================================================

    /**
     * ThreadedLevelLightEngine.initializeLight — 直接返回已完成的 future。
     * Crust 调度器自行管理 INITIALIZE_LIGHT 阶段。
     * @return true = cancel vanilla (已处理)
     */
    public static boolean initializeLight(Object self, Object chunk, boolean lightEnabled) {
        LightCore core = CORES.get(self);
        return core != null && core.isBound();
    }

    /**
     * ThreadedLevelLightEngine.lightChunk — 直接返回已完成的 future。
     * Crust 调度器自行管理 LIGHT 阶段。
     * @return true = cancel vanilla (已处理)
     */
    public static boolean lightChunk(Object self, Object chunk, boolean isLighted) {
        LightCore core = CORES.get(self);
        return core != null && core.isBound();
    }

    /**
     * ThreadedLevelLightEngine.tryScheduleUpdate — no-op。
     * Crust 不使用原版的 ConsecutiveExecutor 调度。
     * @return true = cancel vanilla
     */
    public static boolean tryScheduleUpdate(Object self) {
        LightCore core = CORES.get(self);
        return core != null && core.isBound();
    }

    // ========================================================================
    // 工具方法
    // ========================================================================

    /**
     * 获取指定引擎的 LightCore（供外部代码使用）
     */
    public static LightCore getLightCore(Object engine) {
        return CORES.get(engine);
    }
}
