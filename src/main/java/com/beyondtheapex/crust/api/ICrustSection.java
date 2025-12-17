package com.beyondtheapex.crust.api;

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
}
