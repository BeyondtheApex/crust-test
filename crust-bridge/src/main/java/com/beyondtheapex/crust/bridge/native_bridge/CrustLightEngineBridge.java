package com.beyondtheapex.crust.bridge.native_bridge;

/**
 * 光照引擎桥接接口
 * 
 * LevelLightEngineMixin 实现此接口，允许外部（CrustWorldManager）
 * 在世界注册时设置 worldId
 */
public interface CrustLightEngineBridge {
    
    /**
     * 绑定光照引擎到指定的世界 ID
     * 
     * 由 CrustWorldManager.registerWorld() 在世界注册时调用
     * 
     * @param worldId C++ 核心的世界 ID
     */
    void crust$setWorldId(int worldId);
    
    /**
     * 获取当前绑定的世界 ID
     * 
     * @return worldId，未绑定时返回 -1
     */
    int crust$getWorldId();
}
