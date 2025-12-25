package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.native_bridge.*;
import net.minecraft.core.Holder;
import net.minecraft.core.IdMap;
import net.minecraft.network.FriendlyByteBuf;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeResolver;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.FluidState;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.HashSet;
import java.util.Set;
import java.util.function.Predicate;

/**
 * SectionCore - Section 操作的核心业务逻辑
 * 
 * 从 LevelChunkSectionMixin 抽取，提供纯业务逻辑。
 * 不包含客户端/服务端判断（由调用方处理）。
 */
@SuppressWarnings("preview")
public class SectionCore {
    
    // ========================================================================
    // 状态字段
    // ========================================================================
    
    /** C++ Section 数据段 */
    private MemorySegment dataSegment = null;
    
    /** 世界 ID */
    private int worldId = -1;
    
    /** Section 坐标 */
    private int sectionX, sectionY, sectionZ;
    
    /** Section 句柄（用于 C++ API 调用）*/
    private int sectionHandle = -1;
    
    /** Biome ID 映射 */
    private IdMap<Holder<Biome>> biomeIdMap = null;
    
    /** Biome 脏标记 */
    private boolean biomeDirty = false;
    
    /** 已释放标记 */
    private volatile boolean released = false;
    
    // ========================================================================
    // 绑定/释放
    // ========================================================================
    
    /**
     * 绑定到 C++ Section
     */
    public void bind(int worldId, int sectionX, int sectionY, int sectionZ) {
        // 防止重复绑定
        if (dataSegment != null && !released) {
            if (this.worldId == worldId && 
                this.sectionX == sectionX && 
                this.sectionY == sectionY && 
                this.sectionZ == sectionZ) {
                return;
            }
        }
        
        this.worldId = worldId;
        this.sectionX = sectionX;
        this.sectionY = sectionY;
        this.sectionZ = sectionZ;
        
        this.dataSegment = CrustSection.getSectionData(worldId, sectionX, sectionY, sectionZ);
        this.sectionHandle = CrustSection.getSectionHandle(worldId, sectionX, sectionY, sectionZ);
        this.released = false;
    }
    
    public boolean isBound() {
        return dataSegment != null && !released;
    }
    
    public void release() {
        this.released = true;
        this.dataSegment = null;
        this.biomeIdMap = null;
    }
    
    public void setBiomeIdMap(IdMap<Holder<Biome>> biomeHolderIdMap) {
        this.biomeIdMap = biomeHolderIdMap;
    }
    
    // ========================================================================
    // 方块读取
    // ========================================================================
    
    /**
     * 获取方块状态
     * @return 方块状态，如果未绑定返回 null（让 Mixin 走原版逻辑）
     */
    public BlockState getBlockState(int x, int y, int z) {
        if (!isBound()) return null;
        
        int blockStateId = CrustMemory.readBlockId(dataSegment, x, y, z);
        return Block.stateById(blockStateId);
    }
    
    /**
     * 获取流体状态
     */
    public FluidState getFluidState(int x, int y, int z) {
        if (!isBound()) return null;
        
        int blockStateId = CrustMemory.readBlockId(dataSegment, x, y, z);
        BlockState state = Block.stateById(blockStateId);
        return state.getFluidState();
    }
    
    // ========================================================================
    // 方块写入
    // ========================================================================
    
    /**
     * 设置方块状态
     * @return 旧状态，如果未绑定返回 null
     */
    public BlockState setBlockState(int x, int y, int z, BlockState newState) {
        if (!isBound() || sectionHandle < 0) return null;
        
        // 读取旧状态
        int oldBlockStateId = CrustMemory.readBlockId(dataSegment, x, y, z);
        BlockState oldState = Block.stateById(oldBlockStateId);
        
        int newBlockStateId = Block.getId(newState);
        if (oldBlockStateId == newBlockStateId) {
            return oldState;
        }
        
        // 写入 C++ 内存
        CrustMemory.writeBlockId(dataSegment, x, y, z, newBlockStateId);
        
        // 更新计数器和 mask
        CrustBlockRegistry.updateCountersAndMask(worldId, 
            sectionX, sectionY, sectionZ,
            (short) oldBlockStateId, (short) newBlockStateId);
        
        // 更新高度图
        int worldY = (sectionY << 4) | y;
        CrustHeightmap.updateHeight(worldId, 
            (sectionX << 4) | x, worldY, (sectionZ << 4) | z, 
            (short) newBlockStateId);
        
        return oldState;
    }
    
    // ========================================================================
    // Biome 操作
    // ========================================================================
    
    public Holder<Biome> getNoiseBiome(int x, int y, int z) {
        if (!isBound() || biomeIdMap == null) return null;
        
        short biomeId = CrustBiome.getSectionBiome(dataSegment, x, y, z);
        return biomeIdMap.byId(biomeId);
    }
    
    /**
     * 从噪声填充 Biome
     * @return true 如果处理了，false 走原版
     */
    public boolean fillBiomesFromNoise(BiomeResolver resolver, Climate.Sampler sampler, 
                                        int x, int y, int z) {
        if (!isBound() || biomeIdMap == null) return false;
        
        for (int j = 0; j < 4; j++) {
            for (int k = 0; k < 4; k++) {
                for (int l = 0; l < 4; l++) {
                    var biomeHolder = resolver.getNoiseBiome(x + l, y + j, z + k, sampler);
                    int biomeId = biomeIdMap.getId(biomeHolder);
                    CrustBiome.setSectionBiome(dataSegment, l, j, k, (short) biomeId);
                }
            }
        }
        biomeDirty = true;
        return true;
    }
    
    public void syncBiomesToCpp() {
        if (!isBound() || biomeIdMap == null) return;
        // 实际同步逻辑由调用方提供 biomes 容器
        biomeDirty = false;
    }
    
    public void onGetBiomes() {
        // 惰性同步钩子，由调用方处理
    }
    
    public void onReadBiomesReturn() {
        // 反序列化后同步钩子
        syncBiomesToCpp();
    }
    
    // ========================================================================
    // 序列化
    // ========================================================================
    
    /**
     * 获取序列化大小
     * @return 大小，null 表示走原版
     */
    public Integer getSerializedSize() {
        if (!isBound() || sectionHandle < 0) return null;
        
        int size = CrustNetworkCodec.calculateSectionEncodedSize(sectionHandle);
        if (size > 0) {
            return size;
        }
        Crust.LOGGER.error("[Crust] getSerializedSize failed for handle {}", sectionHandle);
        return null;
    }
    
    /**
     * 写入网络流
     * @return true 如果处理了
     */
    public boolean write(FriendlyByteBuf buffer) {
        if (!isBound() || sectionHandle < 0) return false;
        
        io.netty.buffer.ByteBuf nettybuf = buffer;
        
        int estimatedSize = CrustNetworkCodec.calculateSectionEncodedSize(sectionHandle);
        if (estimatedSize <= 0) {
            Crust.LOGGER.error("[Crust] Failed to calculate section size for handle {}", sectionHandle);
            return false;
        }
        
        nettybuf.ensureWritable(estimatedSize);
        int writerIndex = nettybuf.writerIndex();
        
        if (nettybuf.hasMemoryAddress()) {
            // 直接缓冲区：零拷贝写入
            long memoryAddress = nettybuf.memoryAddress() + writerIndex;
            MemorySegment segment = MemorySegment.ofAddress(memoryAddress)
                .reinterpret(nettybuf.writableBytes());
            
            int bytesWritten = CrustNetworkCodec.encodeSectionDirect(segment, sectionHandle);
            if (bytesWritten > 0) {
                nettybuf.writerIndex(writerIndex + bytesWritten);
                return true;
            }
        } else {
            // 堆缓冲区
            try (var arena = java.lang.foreign.Arena.ofConfined()) {
                MemorySegment segment = arena.allocate(estimatedSize);
                int bytesWritten = CrustNetworkCodec.encodeSectionDirect(segment, sectionHandle);
                if (bytesWritten > 0) {
                    for (int i = 0; i < bytesWritten; i++) {
                        nettybuf.writeByte(segment.get(ValueLayout.JAVA_BYTE, i));
                    }
                    return true;
                }
            }
        }
        
        Crust.LOGGER.error("[Crust] encodeSectionDirect failed for handle {}", sectionHandle);
        return false;
    }
    
    // ========================================================================
    // 其他操作
    // ========================================================================
    
    /**
     * 重新计算方块计数
     * @return true 如果处理了
     */
    public boolean recalcBlockCounts() {
        if (!isBound()) return false;
        // 计数器由 C++ 维护，直接返回（同步由 syncCounters 处理）
        return true;
    }
    
    /**
     * 检查是否可能存在匹配的方块
     * @return 结果，null 走原版
     */
    public Boolean maybeHas(Predicate<BlockState> predicate) {
        if (!isBound()) return null;
        
        Set<Integer> checkedIds = new HashSet<>();
        
        for (int i = 0; i < 4096; i++) {
            int blockStateId = CrustMemory.readBlockId(dataSegment, i);
            
            if (checkedIds.contains(blockStateId)) continue;
            checkedIds.add(blockStateId);
            
            BlockState state = Block.stateById(blockStateId);
            if (predicate.test(state)) {
                return true;
            }
        }
        return false;
    }
    
    public void onReadReturn() {
        // 反序列化后同步钩子
    }
    
    // ========================================================================
    // 计数器同步（供外部调用）
    // ========================================================================
    
    /**
     * 从 C++ 同步计数器
     * @return [nonEmpty, ticking, fluid]
     */
    public short[] syncCountersFromCore() {
        if (dataSegment == null || dataSegment.address() == 0L) {
            return null;
        }
        
        try {
            short nonEmpty = dataSegment.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_NON_EMPTY_COUNT);
            short ticking = dataSegment.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_TICKING_COUNT);
            short fluid = dataSegment.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_FLUID_COUNT);
            return new short[]{nonEmpty, ticking, fluid};
        } catch (Exception e) {
            // 回退到 C API
            short nonEmpty = CrustSection.getSectionNonEmptyCount(worldId, sectionX, sectionY, sectionZ);
            short ticking = CrustSection.getSectionTickingCount(worldId, sectionX, sectionY, sectionZ);
            short fluid = CrustSection.getSectionFluidCount(worldId, sectionX, sectionY, sectionZ);
            return new short[]{nonEmpty, ticking, fluid};
        }
    }
    
    // ========================================================================
    // Getters
    // ========================================================================
    
    public int getWorldId() { return worldId; }
    public int getSectionX() { return sectionX; }
    public int getSectionY() { return sectionY; }
    public int getSectionZ() { return sectionZ; }
    public int getSectionHandle() { return sectionHandle; }
    public MemorySegment getDataSegment() { return dataSegment; }
}
