package com.beyondtheapex.crust.neoforge;

import com.beyondtheapex.crust.mc.core.EntityCore;
import com.beyondtheapex.crust.mc.api.ICrustEntityAccess;
import com.beyondtheapex.crust.bridge.native_bridge.CrustEntity;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import net.minecraft.core.SectionPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.entity.Entity;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.entity.EntityEvent;

/**
 * Crust Entity 事件处理器
 * 
 * 处理 Entity Section 转移事件，调用 C++ EntityRegistry 的 moveEntityByHandle
 */
@EventBusSubscriber(modid = Crust.MODID)
public class CrustEntityEvents {
    
    /**
     * Entity 进入新 Section 时调用
     * 调用 C++ moveEntityByHandle 移动 Entity 到新 Section
     */
    @SubscribeEvent
    public static void onEntityEnterSection(EntityEvent.EnteringSection event) {
        if (NativeLoader.isNotInitialized()) return;
        
        Entity entity = event.getEntity();
        if (entity.level().isClientSide()) return;
        if (!(entity.level() instanceof ServerLevel serverLevel)) return;
        
        // 只处理有 handle 的 Entity
        if (!(entity instanceof ICrustEntityAccess access)) return;
        int handle = access.ba_crust$getHandle();
        if (handle == CrustEntity.INVALID_HANDLE) return;
        
        // 获取世界 ID
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) return;
        
        // 解析旧/新 Section 坐标
        long oldPacked = event.getPackedOldPos();
        long newPacked = event.getPackedNewPos();
        
        int fromSx = SectionPos.x(oldPacked);
        int fromSy = SectionPos.y(oldPacked);
        int fromSz = SectionPos.z(oldPacked);
        
        int toSx = SectionPos.x(newPacked);
        int toSy = SectionPos.y(newPacked);
        int toSz = SectionPos.z(newPacked);
        
        // 调用核心逻辑移动 Entity
        boolean success = EntityCore.onEntitySectionChanged(
            worldId, fromSx, fromSy, fromSz, toSx, toSy, toSz, handle);
        
        if (success) {
            // 更新 Mixin 中存储的 Section 坐标
            access.ba_crust$updateSectionCoords(toSx, toSy, toSz);
        }
    }
}
