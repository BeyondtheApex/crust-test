package com.beyondtheapex.crust.native_bridge;

import net.minecraft.core.SectionPos;
import net.minecraft.world.level.LightLayer;
import net.minecraft.world.level.chunk.DataLayer;
import org.jetbrains.annotations.Nullable;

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
    
    /**
     * 客户端接收光照数据（来自服务器的数据包）
     * 
     * 此方法由 ClientPacketListenerMixin 调用，用于处理客户端接收到的光照数据。
     * 
     * @param lightType 光照类型（BLOCK 或 SKY）
     * @param pos Section 坐标
     * @param nibble 光照数据（可能为 null）
     */
    void crust$clientUpdateLight(LightLayer lightType, SectionPos pos, @Nullable DataLayer nibble);
}
