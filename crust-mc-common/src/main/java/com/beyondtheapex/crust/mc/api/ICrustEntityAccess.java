package com.beyondtheapex.crust.mc.api;

/**
 * ICrustEntityAccess - Entity 访问接口
 * 
 * 由 EntityMixin 实现，提供访问 C++ EntityRegistry handle 的方法
 */
public interface ICrustEntityAccess {
    
    /** 无效 Handle 常量 */
    int INVALID_HANDLE = 0xFFFFFFFF;
    
    /**
     * 获取 C++ EntityRegistry handle
     * @return handle，未绑定返回 INVALID_HANDLE
     */
    int ba_crust$getHandle();
    
    /**
     * 设置 C++ EntityRegistry handle
     * @param handle 新的 handle 值
     */
    void ba_crust$setHandle(int handle);
    
    /**
     * 检查是否已绑定到 C++
     * @return true 如果已绑定
     */
    default boolean ba_crust$isBound() {
        return ba_crust$getHandle() != INVALID_HANDLE;
    }
    
    /**
     * 获取最后注册时的世界 ID
     * @return worldId，未绑定返回 -1
     */
    int ba_crust$getLastWorldId();
    
    /**
     * 获取最后注册时的 Section X 坐标
     */
    int ba_crust$getLastSectionX();
    
    /**
     * 获取最后注册时的 Section Y 坐标
     */
    int ba_crust$getLastSectionY();
    
    /**
     * 获取最后注册时的 Section Z 坐标
     */
    int ba_crust$getLastSectionZ();
    
    /**
     * 更新 Section 坐标（在 Section 转移后调用）
     */
    void ba_crust$updateSectionCoords(int sx, int sy, int sz);
}
