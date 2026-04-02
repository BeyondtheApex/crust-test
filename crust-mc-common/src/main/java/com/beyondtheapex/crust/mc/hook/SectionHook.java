package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.beyondtheapex.crust.mc.core.SectionCore;
import net.minecraft.core.Holder;
import net.minecraft.network.FriendlyByteBuf;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeResolver;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.material.FluidState;

/**
 * SectionHook — ASM 注入的静态入口点
 *
 * <p>LevelChunkSection 的所有 ASM 拦截最终调用这里的静态方法。
 * 每个方法接收 {@code LevelChunkSection self} 作为第一个参数，
 * 通过 {@link ICrustSection} 接口获取关联的 {@link SectionCore}。</p>
 *
 * <h2>返回值约定</h2>
 * <ul>
 *   <li>返回 non-null → 拦截成功，ASM 用返回值提前 RETURN</li>
 *   <li>返回 null → 回退到原版逻辑</li>
 *   <li>返回 Boolean.TRUE (void 方法) → cancel 原版</li>
 *   <li>返回 Boolean.FALSE / null (void 方法) → 继续原版</li>
 * </ul>
 */
public final class SectionHook {

    private SectionHook() {}

    // ========================================================================
    // Block read/write
    // ========================================================================

    public static BlockState getBlockState(LevelChunkSection self, int x, int y, int z) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.getBlockState(x, y, z);
    }

    public static FluidState getFluidState(LevelChunkSection self, int x, int y, int z) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.getFluidState(x, y, z);
    }

    /**
     * @return old BlockState if intercepted, null to fall through
     */
    public static BlockState setBlockState(LevelChunkSection self,
                                           int x, int y, int z,
                                           BlockState state, boolean useLocks) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.setBlockState(x, y, z, state);
    }

    // ========================================================================
    // Biome
    // ========================================================================

    public static Holder<Biome> getNoiseBiome(LevelChunkSection self, int x, int y, int z) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.getNoiseBiome(x, y, z);
    }

    /**
     * @return true to cancel vanilla, false to fall through
     */
    public static boolean fillBiomesFromNoise(LevelChunkSection self,
                                              BiomeResolver resolver,
                                              Climate.Sampler sampler,
                                              int x, int y, int z) {
        SectionCore core = getCore(self);
        if (core == null) return false;
        return core.fillBiomesFromNoise(resolver, sampler, x, y, z);
    }

    public static void onGetBiomes(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core != null) core.onGetBiomes();
    }

    public static void onReadBiomesReturn(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core != null) core.onReadBiomesReturn();
    }

    // ========================================================================
    // Serialization
    // ========================================================================

    /**
     * @return encoded size if intercepted, null to fall through
     */
    public static Integer getSerializedSize(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.getSerializedSize();
    }

    /**
     * @return true to cancel vanilla write, false to fall through
     */
    public static boolean write(LevelChunkSection self, FriendlyByteBuf buffer) {
        SectionCore core = getCore(self);
        if (core == null) return false;
        return core.write(buffer);
    }

    public static void onReadReturn(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core != null) core.onReadReturn();
    }

    // ========================================================================
    // Counting / query
    // ========================================================================

    /**
     * @return true to cancel vanilla recalc, false to fall through
     */
    public static boolean recalcBlockCounts(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core == null) return false;
        return core.recalcBlockCounts();
    }

    /**
     * @return Boolean result if intercepted, null to fall through
     */
    public static Boolean maybeHas(LevelChunkSection self,
                                   java.util.function.Predicate<BlockState> predicate) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.maybeHas(predicate);
    }

    // ========================================================================
    // Counter sync (called by generated syncCountersFromCore)
    // ========================================================================

    /**
     * @return short[3] { nonEmpty, ticking, fluid } or null if not bound
     */
    public static short[] syncCountersFromCore(LevelChunkSection self) {
        SectionCore core = getCore(self);
        if (core == null) return null;
        return core.syncCountersFromCore();
    }

    // ========================================================================
    // Internal
    // ========================================================================

    private static SectionCore getCore(LevelChunkSection self) {
        if (self instanceof ICrustSection cs && cs.ba_crust$isBound()) {
            return ((SectionCoreHolder) self).ba_crust$getCore();
        }
        return null;
    }

    /**
     * 内部接口：ASM 在 LevelChunkSection 上生成的 core getter。
     * 与 ICrustSection 分开以避免暴露 SectionCore 类型到公共 API。
     */
    public interface SectionCoreHolder {
        SectionCore ba_crust$getCore();
    }
}
