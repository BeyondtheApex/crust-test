package com.beyondtheapex.crust.mc.core;

import com.beyondtheapex.crust.mc.native_bridge.CrustContainerProxy;

/**
 * Crust Container Access 接口
 * 
 * 用于访问 BlockEntity 的 CrustContainerProxy
 * 由 Mixin 注入到容器类型的 BlockEntity
 */
public interface CrustContainerAccess {
    
    /**
     * 获取容器代理
     * 
     * @return CrustContainerProxy，如果没有初始化返回 null
     */
    CrustContainerProxy ba_crust$getContainerProxy();
    
    /**
     * 设置容器代理
     * 
     * @param proxy 容器代理
     */
    void ba_crust$setContainerProxy(CrustContainerProxy proxy);
}
