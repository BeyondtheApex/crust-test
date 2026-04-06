package com.beyondtheapex.crust.mc.hook;

import com.beyondtheapex.crust.mc.api.ICrustSection;
import net.minecraft.network.FriendlyByteBuf;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;

/**
 * BiomePacketHook — ClientboundChunksBiomesPacket ASM 钩子
 *
 * <p>拦截 ChunkBiomeData 中的 calculateChunkSize / extractChunkData，
 * 使用 native C++ 编码器直接写入 biome 数据，跳过 Java PalettedContainer 编码。</p>
 */
public final class BiomePacketHook {

    private BiomePacketHook() {}

    /**
     * Hook for calculateChunkSize(LevelChunk) — BoxedInt 模式
     * @return 非 null 表示拦截（native 编码大小），null 表示回退原版
     */
    public static Integer calculateChunkSize(LevelChunk chunk) {
        LevelChunkSection[] sections = chunk.getSections();
        int total = 0;
        for (LevelChunkSection section : sections) {
            if (!(section instanceof ICrustSection cs) || !cs.ba_crust$isBound()) {
                return null; // 任一 section 未绑定 → 回退原版
            }
            int size = cs.ba_crust$getBiomesNativeSerializedSize();
            if (size <= 0) return null;
            total += size;
        }
        return total;
    }

    /**
     * Hook for extractChunkData(FriendlyByteBuf, LevelChunk) — BooleanCancel 模式
     * @return true 表示已处理（cancel 原版），false 表示回退原版
     */
    public static boolean extractChunkData(FriendlyByteBuf buffer, LevelChunk chunk) {
        LevelChunkSection[] sections = chunk.getSections();
        // Pre-check: 所有 section 必须绑定
        for (LevelChunkSection section : sections) {
            if (!(section instanceof ICrustSection cs) || !cs.ba_crust$isBound()) {
                return false;
            }
        }
        // 全部绑定 → native 写入
        for (LevelChunkSection section : sections) {
            ICrustSection cs = (ICrustSection) section;
            int written = cs.ba_crust$writeBiomesNative(buffer);
            if (written <= 0) {
                throw new IllegalStateException(
                    "[Crust] Native biome encode failed for bound section");
            }
        }
        if (buffer.writerIndex() != buffer.capacity()) {
            throw new IllegalStateException(
                "Didn't fill biome buffer: expected " + buffer.capacity()
                    + " bytes, got " + buffer.writerIndex());
        }
        return true;
    }
}
