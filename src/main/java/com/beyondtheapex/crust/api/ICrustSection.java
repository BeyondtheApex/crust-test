package com.beyondtheapex.crust.api;

import net.minecraft.core.IdMap;
import net.minecraft.core.Holder;
import net.minecraft.world.level.biome.Biome;

/**
 * Crust Section 绑定接口
 * 
 * 用于在运行时访问 LevelChunkSectionMixin 注入的方法
 * 
 * 注意：此接口不能放在 mixin 包中，否则无法被外部代码引用
 */
public interface ICrustSection {
    
    /**
     * 绑定此 Section 到 C++ 核心
     * @param worldId 世界 ID
     * @param sectionX Section X 坐标
     * @param sectionY Section Y 坐标  
     * @param sectionZ Section Z 坐标
     */
    void ba_crust$bind(int worldId, int sectionX, int sectionY, int sectionZ);
    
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
}
