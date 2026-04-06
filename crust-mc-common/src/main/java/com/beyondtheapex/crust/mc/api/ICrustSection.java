package com.beyondtheapex.crust.mc.api;

import net.minecraft.core.IdMap;
import net.minecraft.core.Holder;
import net.minecraft.world.level.biome.Biome;

import java.lang.foreign.MemorySegment;

/**
 * Crust Section 绑定接口
 * 
 * 用于在运行时访问 LevelChunkSectionMixin 注入的方法
 * 
 * 注意：此接口不能放在 mixin 包中，否则无法被外部代码引用
 */
@SuppressWarnings("preview")
public interface ICrustSection {
    
    /**
     * [新] 直接绑定到 C++ Section 指针（带坐标和 Column 指针）
     * 
     * 这是推荐的绑定方式，由 Chunk 批量获取指针后调用。
     * Column 指针用于 Column-based API 调用。
     * 坐标用于网络编码时获取 sectionHandle。
     * 
     * @param columnPtr C++ Column 指针（从 CrustChunk.bindChunk 获取）
     * @param sectionPtr C++ Section 指针
     * @param worldId 世界 ID
     * @param sx Section X
     * @param sy Section Y
     * @param sz Section Z
     */
    void ba_crust$bindDirectWithCoords(MemorySegment columnPtr, MemorySegment sectionPtr, int worldId, int sx, int sy, int sz);
    
    /**
     * [新] 直接绑定到 C++ Section 指针（无坐标）
     * 
     * 注意：此方式不存储坐标，网络编码可能无法工作。
     * 仅用于不需要网络编码的场景。
     * 
     * @param sectionPtr C++ Section 指针（从 CrustChunk.ensureColumnAndGetSections 获取）
     */
    void ba_crust$bindDirect(MemorySegment sectionPtr);
    
    /**
     * 设置 Biome 注册表 ID 映射（用于 Biome ID <-> Holder 转换）
     * @param biomeHolderIdMap Biome 的 ID 映射
     */
    void ba_crust$setBiomeIdMap(IdMap<Holder<Biome>> biomeHolderIdMap);
    
    /**
     * 检查是否已绑定到 C++ 核心
     */
    boolean ba_crust$isBound();
    
    /**
     * 释放 Section，使其不再访问 C++ 内存
     * 在区块卸载时调用，防止悬垂指针
     */
    void ba_crust$release();
    
    /**
     * 从 C++ 核心同步计数器（FFM 直接内存访问）
     */
    void ba_crust$syncCountersFromCore();
    
    /**
     * 将原版 PalettedContainer biome 数据同步到 C++
     */
    void ba_crust$syncBiomesToCpp();
    
    /**
     * 获取绑定的 C++ Section 指针
     * 
     * 用于调度器任务执行时获取指针。调度器不应存储此指针，
     * 而是每次执行时从 Mixin 获取，以保证生命周期正确。
     * 
     * @return Section 指针（MemorySegment），未绑定返回 null
     */
    MemorySegment ba_crust$getDirectPointer();
    
    /**
     * 获取绑定的世界 ID
     * @return 世界 ID，未绑定返回 -1
     */
    int ba_crust$getWorldId();
    
    /**
     * 获取 Section 坐标
     * @return [worldId, sx, sy, sz]，未绑定返回 null
     */
    int[] ba_crust$getCoords();

    /**
     * 查询是否处于 bulkMode（生成阶段跳过 native downcall，直接 FFM 读写内存）
     */
    boolean ba_crust$isBulkMode();

    /**
     * 设置 bulkMode
     * true = 直接 FFM 内存读写，跳过计数器/锁
     * false = 正常 native downcall 路径
     */
    void ba_crust$setBulkMode(boolean bulk);

    /**
     * 使用 native C++ 编码器写入 biome 数据到 ByteBuf
     * (用于 ClientboundChunksBiomesPacket)
     * @param buf Netty ByteBuf
     * @return 写入字节数，失败返回 -1
     */
    int ba_crust$writeBiomesNative(io.netty.buffer.ByteBuf buf);

    /**
     * 获取 native biome 编码后的大小
     * (用于 ClientboundChunksBiomesPacket)
     * @return 编码大小，失败返回 -1
     */
    int ba_crust$getBiomesNativeSerializedSize();
}
