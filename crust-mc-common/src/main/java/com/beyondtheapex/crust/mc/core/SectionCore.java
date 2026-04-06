package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.bridge.native_bridge.*;
import com.beyondtheapex.crust.mc.native_bridge.CrustNetworkCodec;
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

/**
 * SectionCore - Section 操作的核心业务逻辑（简化版）
 * 
 * 设计原则：
 * 1. 不存储坐标 - Section 通过 C++ 指针直接访问
 * 2. 不存储句柄 - 使用 Direct API，指针由 Chunk 生命周期管理
 * 3. 惰性膨胀 - SectionData 在需要时才获取
 * 
 * 生命周期：
 * - 由 LevelChunk 构造时批量绑定
 * - 由 LevelChunk 卸载时批量释放
 */
@SuppressWarnings("preview")
public class SectionCore {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(SectionCore.class);

    
    // ========================================================================
    // 状态字段（简化）
    // ========================================================================
    
    /** C++ ChunkColumn 指针 (用于 Column-based API) */
    private MemorySegment columnPtr = null;
    
    /** C++ Section 对象指针 (64 字节头部) */
    private MemorySegment sectionPtr = null;
    
    /** C++ SectionData 指针 (12KB, 惰性获取) */
    private MemorySegment dataSegment = null;
    
    /** Biome ID 映射 */
    private IdMap<Holder<Biome>> biomeIdMap = null;
    
    // 坐标（用于网络编码和调试）
    private int worldId = -1;
    private int sectionX = 0;
    private int sectionY = 0;
    private int sectionZ = 0;

    /**
     * bulkMode: 生成阶段直接通过 FFM 裸指针读写内存，跳过 native downcall / 计数器 / 锁。
     * 在 FEATURES 入口处关闭并触发 rescan。
     * 
     * 注意：bulkMode 期间跳过 lock，因为 generation 是单线程写同一 chunk。
     * 后续如果引入并行生成需要重新审视。
     */
    private boolean bulkMode = false;
    
    /**
     * bulkMode 期间首次写入非空方块时置 true。
     * 用于延迟写入 C++ lod_.nonEmptyCount = 1，使 syncCountersFromCore 返回正确值，
     * 防止 ProtoChunk.getBlockState() 因 hasOnlyAir()==true 短路返回 AIR。
     */
    private boolean bulkHasNonAir = false;
    
    // ========================================================================
    // 绑定/释放
    // ========================================================================
    
    /**
     * 直接绑定到 C++ Section 指针（新方式）
     * 
     * 由 Chunk 批量获取指针后调用。
     * 注意：此方式不存储坐标，网络编码时需要通过其他方式获取。
     * 
     * @param sectionPtr Section 指针（从 CrustChunk.ensureColumnAndGetSections 获取）
     */
    public void bindDirect(MemorySegment sectionPtr) {
        this.sectionPtr = sectionPtr;
        this.dataSegment = null;  // 惰性获取
    }
    
    /**
     * 直接绑定到 C++ Section 指针，同时存储坐标和 Column 指针
     * 
     * @param columnPtr Column 指针（用于 Column-based API）
     * @param sectionPtr Section 指针
     * @param worldId 世界 ID
     * @param sx Section X
     * @param sy Section Y  
     * @param sz Section Z
     */
    public void bindDirectWithCoords(MemorySegment columnPtr, MemorySegment sectionPtr, int worldId, int sx, int sy, int sz) {
        this.columnPtr = columnPtr;
        this.sectionPtr = sectionPtr;
        this.dataSegment = null;
        this.worldId = worldId;
        this.sectionX = sx;
        this.sectionY = sy;
        this.sectionZ = sz;
    }
    
    public boolean isBound() {
        return columnPtr != null && columnPtr.address() != 0L &&
               sectionPtr != null && sectionPtr.address() != 0L;
    }
    
    public void release() {
        this.columnPtr = null;
        this.sectionPtr = null;
        this.dataSegment = null;
        this.biomeIdMap = null;
        this.worldId = -1;
        this.sectionX = 0;
        this.sectionY = 0;
        this.sectionZ = 0;
        this.bulkMode = false;
        this.bulkHasNonAir = false;
    }
    
    /**
     * 获取绑定的 Section 指针 (供调度器任务使用)
     */
    public MemorySegment getDirectPointer() {
        return sectionPtr;
    }
    
    /**
     * 获取绑定的世界 ID
     */
    public int getWorldId() {
        return worldId;
    }
    
    /**
     * 获取 Section 坐标
     */
    public int[] getCoords() {
        if (!isBound()) return null;
        return new int[] { worldId, sectionX, sectionY, sectionZ };
    }
    
    public void setBiomeIdMap(IdMap<Holder<Biome>> biomeHolderIdMap) {
        this.biomeIdMap = biomeHolderIdMap;
    }

    public boolean isBulkMode() {
        return bulkMode;
    }

    public void setBulkMode(boolean bulk) {
        this.bulkMode = bulk;
        if (!bulk) {
            this.bulkHasNonAir = false;
        }
    }
    
    // ========================================================================
    // 数据访问
    // ========================================================================
    
    /**
     * 确保 SectionData 已膨胀并返回
     */
    private MemorySegment ensureData() {
        if (dataSegment == null && columnPtr != null) {
            dataSegment = CrustChunk.inflateColumnSection(columnPtr, sectionY);
        }
        return dataSegment;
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
        
        MemorySegment data = ensureData();
        if (data == null) return null;
        int index = (y << 8) | (z << 4) | x;
        int blockStateId = Short.toUnsignedInt(
            data.get(ValueLayout.JAVA_SHORT, CrustMemory.OFFSET_BLOCK_DATA + (long) index * 2));
        return Block.stateById(blockStateId);
    }
    
    /**
     * 获取流体状态
     */
    public FluidState getFluidState(int x, int y, int z) {
        if (!isBound()) return null;
        
        MemorySegment data = ensureData();
        if (data == null) return null;
        int index = (y << 8) | (z << 4) | x;
        int blockStateId = Short.toUnsignedInt(
            data.get(ValueLayout.JAVA_SHORT, CrustMemory.OFFSET_BLOCK_DATA + (long) index * 2));
        return Block.stateById(blockStateId).getFluidState();
    }
    
    // ========================================================================
    // 方块写入
    // ========================================================================
    
    /**
     * 设置方块状态
     * @return 旧状态，如果未绑定返回 null
     */
    public BlockState setBlockState(int x, int y, int z, BlockState newState) {
        if (!isBound()) return null;
        
        int newBlockStateId = Block.getId(newState);
        
        if (bulkMode) {
            // 直接 FFM 裸指针读写，零 native downcall / 零 counter / 零 lock
            MemorySegment data = ensureData();
            if (data == null) return null;
            int index = (y << 8) | (z << 4) | x;
            long offset = CrustMemory.OFFSET_BLOCK_DATA + (long) index * 2;
            int oldBlockStateId = Short.toUnsignedInt(data.get(ValueLayout.JAVA_SHORT, offset));
            if (oldBlockStateId == newBlockStateId) {
                return Block.stateById(oldBlockStateId);
            }
            data.set(ValueLayout.JAVA_SHORT, offset, (short) newBlockStateId);
            
            // 首次写入非空方块时，标记 C++ Section.lod_.nonEmptyCount = 1
            // 使 syncCountersFromCore 读到正值，防止 hasOnlyAir() 短路
            if (newBlockStateId != 0 && !bulkHasNonAir) {
                bulkHasNonAir = true;
                sectionPtr.set(ValueLayout.JAVA_SHORT,
                        CrustMemory.SECTION_OFFSET_NON_EMPTY_COUNT, (short) 1);
            }
            
            return Block.stateById(oldBlockStateId);
        }
        
        // 读取旧状态 (FFM 直读)
        MemorySegment data = ensureData();
        if (data == null) return null;
        int index = (y << 8) | (z << 4) | x;
        int oldBlockStateId = Short.toUnsignedInt(
            data.get(ValueLayout.JAVA_SHORT, CrustMemory.OFFSET_BLOCK_DATA + (long) index * 2));
        BlockState oldState = Block.stateById(oldBlockStateId);
        
        if (oldBlockStateId == newBlockStateId) {
            return oldState;
        }
        
        // 使用 Column-based API 写入方块
        CrustChunk.setColumnBlock(columnPtr, sectionY, x, y, z, newBlockStateId);
        
        return oldState;
    }
    
    // ========================================================================
    // Biome 操作
    // ========================================================================
    
    public Holder<Biome> getNoiseBiome(int x, int y, int z) {
        if (!isBound() || biomeIdMap == null) return null;
        
        MemorySegment data = ensureData();
        if (data == null) return null;
        
        int biomeId = CrustMemory.readBiomeIdFast(data, x, y, z);
        return biomeIdMap.byId(biomeId);
    }
    
    /**
     * 从噪声填充 Biome
     * @return true 如果处理了，false 走原版
     */
    public boolean fillBiomesFromNoise(BiomeResolver resolver, Climate.Sampler sampler, 
                                        int x, int y, int z) {
        if (!isBound() || biomeIdMap == null) return false;
        
        MemorySegment data = ensureData();
        if (data == null) return false;
        
        for (int j = 0; j < 4; j++) {
            for (int k = 0; k < 4; k++) {
                for (int l = 0; l < 4; l++) {
                    var biomeHolder = resolver.getNoiseBiome(x + l, y + j, z + k, sampler);
                    int biomeId = biomeIdMap.getId(biomeHolder);
                    CrustBiome.setSectionBiome(data, l, j, k, (short) biomeId);
                }
            }
        }
        
        // 标记全局脏状态
        GlobalDirtyFlag.markDirty();
        
        return true;
    }
    
    public void syncBiomesToCpp() {
        // 实际同步逻辑由调用方提供 biomes 容器
    }
    
    public void onGetBiomes() {
        // 惰性同步钩子，由调用方处理
    }
    
    public void onReadBiomesReturn() {
        // 反序列化后同步钩子
        syncBiomesToCpp();
    }
    
    /**
     * 网络包反序列化后钩子（read方法）
     */
    public void onReadReturn() {
        // 反序列化后同步钩子
    }
    
    // ========================================================================
    // 序列化（使用 Column 基础 API）
    // ========================================================================
    
    /**
     * 获取序列化大小
     * @return 大小，null 表示走原版
     */
    public Integer getSerializedSize() {
        if (!isBound() || columnPtr == null) return null;
        
        int size = CrustNetworkCodec.calculateColumnSectionEncodedSize(columnPtr, sectionY);
        return size > 0 ? size : null;
    }
    
    /**
     * 写入网络流
     * @return true 如果处理了
     */
    public boolean write(FriendlyByteBuf buffer) {
        if (!isBound() || columnPtr == null) return false;
        
        // 使用 Column 基础编码
        io.netty.buffer.ByteBuf nettybuf = buffer;
        
        int bytesWritten = CrustNetworkCodec.encodeColumnSectionToNetty(columnPtr, sectionY, nettybuf);
        if (bytesWritten > 0) {
            return true;
        }
        
        LOGGER.error("[Crust] Section encode failed for column={}, sectionY={}", columnPtr, sectionY);
        return false;
    }
    
    // ========================================================================
    // Biome-only 序列化 (用于 ClientboundChunksBiomesPacket)
    // ========================================================================
    
    /**
     * 使用 native 编码器写入 biome 数据到 ByteBuf
     * @return 写入字节数，失败返回 -1
     */
    public int writeBiomesNative(io.netty.buffer.ByteBuf buf) {
        if (!isBound() || columnPtr == null) return -1;
        return CrustNetworkCodec.encodeColumnSectionBiomesToNetty(columnPtr, sectionY, buf);
    }
    
    /**
     * 获取 native biome 编码后的大小
     * @return 编码大小，失败返回 -1
     */
    public int getBiomesNativeSerializedSize() {
        if (!isBound() || columnPtr == null) return -1;
        return CrustNetworkCodec.calculateColumnSectionBiomesEncodedSize(columnPtr, sectionY);
    }
    
    // ========================================================================
    // 计数器同步
    // ========================================================================
    
    /**
     * 从 C++ 同步计数器
     * @return [nonEmpty, ticking, fluid]
     */
    public short[] syncCountersFromCore() {
        if (!isBound()) return new short[]{0, 0, 0};
        
        short nonEmpty = sectionPtr.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_NON_EMPTY_COUNT);
        short ticking = sectionPtr.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_TICKING_COUNT);
        short fluid = sectionPtr.get(ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_FLUID_COUNT);
        return new short[]{nonEmpty, ticking, fluid};
    }
    
    // ========================================================================
    // 其他操作
    // ========================================================================
    
    public boolean recalcBlockCounts() {
        if (!isBound()) return false;
        return true;
    }
    
    /**
     * 检查 Section 是否可能包含匹配的方块
     * @return null 表示走原版，true/false 表示结果
     */
    public Boolean maybeHas(java.util.function.Predicate<BlockState> predicate) {
        if (!isBound()) return null;
        
        // TODO: 优化 - 目前走原版
        // 理想情况下应该扫描 C++ 的方块数据
        return null;
    }
    
    // ========================================================================
    // Getters
    // ========================================================================
    
    public MemorySegment getSectionPtr() { return sectionPtr; }
    public MemorySegment getColumnPtr() { return columnPtr; }
    public MemorySegment getDataSegment() { return dataSegment; }
    public int getSectionX() { return sectionX; }
    public int getSectionY() { return sectionY; }
    public int getSectionZ() { return sectionZ; }
}
