package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.EntityCore;
import com.beyondtheapex.crust.core.EntitySaveHelper;
import com.beyondtheapex.crust.api.ICrustEntityAccess;
import com.beyondtheapex.crust.native_bridge.CrustEntity;
import net.minecraft.core.SectionPos;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.level.Level;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * Entity Mixin - 绑定 Java Entity 生命周期到 C++ EntityRegistry
 * 
 * 只负责事件拦截和字段存储，业务逻辑委托给 EntityCore。
 * Section 转移通过 CrustEntityEvents 事件处理器处理。
 * 
 * 注意：只在服务端操作，客户端使用原版逻辑
 */
@Mixin(Entity.class)
public abstract class EntityMixin implements ICrustEntityAccess {
    
    @Shadow public abstract Level level();
    
    /** C++ EntityRegistry handle */
    @Unique
    private int ba_crust$handle = ICrustEntityAccess.INVALID_HANDLE;
    
    /** 最后注册时的 Section 坐标 (用于移除和转移时定位) */
    @Unique
    private int ba_crust$lastSectionX;
    @Unique
    private int ba_crust$lastSectionY;
    @Unique
    private int ba_crust$lastSectionZ;
    @Unique
    private int ba_crust$lastWorldId = -1;
    
    // ========================================================================
    // ICrustEntityAccess 实现
    // ========================================================================
    
    @Override
    public int ba_crust$getHandle() {
        return ba_crust$handle;
    }
    
    @Override
    public void ba_crust$setHandle(int handle) {
        ba_crust$handle = handle;
    }
    
    @Override
    public int ba_crust$getLastWorldId() {
        return ba_crust$lastWorldId;
    }
    
    @Override
    public int ba_crust$getLastSectionX() {
        return ba_crust$lastSectionX;
    }
    
    @Override
    public int ba_crust$getLastSectionY() {
        return ba_crust$lastSectionY;
    }
    
    @Override
    public int ba_crust$getLastSectionZ() {
        return ba_crust$lastSectionZ;
    }
    
    @Override
    public void ba_crust$updateSectionCoords(int sx, int sy, int sz) {
        ba_crust$lastSectionX = sx;
        ba_crust$lastSectionY = sy;
        ba_crust$lastSectionZ = sz;
    }
    
    // ========================================================================
    // 生命周期拦截 - 委托给 EntityCore
    // ========================================================================
    
    /**
     * 实体添加到世界时注册到 C++
     */
    @Inject(method = "onAddedToLevel", at = @At("TAIL"))
    private void ba_crust$onAddedToLevel(CallbackInfo ci) {
        // 避免重复注册
        if (ba_crust$handle != ICrustEntityAccess.INVALID_HANDLE) return;
        
        Entity self = (Entity)(Object)this;
        int handle = EntityCore.onEntityAddedToLevel(self);
        
        if (handle != CrustEntity.INVALID_HANDLE) {
            ba_crust$handle = handle;
            // 记录 Section 坐标（使用原版方法确保负坐标正确）
            ba_crust$lastWorldId = EntityCore.getWorldIdForEntity(self);
            ba_crust$lastSectionX = SectionPos.blockToSectionCoord(self.getX());
            ba_crust$lastSectionY = SectionPos.blockToSectionCoord(self.getY());
            ba_crust$lastSectionZ = SectionPos.blockToSectionCoord(self.getZ());
        }
    }
    
    /**
     * 实体被移除时从 C++ 注销
     */
    @Inject(method = "setRemoved", at = @At("HEAD"))
    private void ba_crust$onSetRemoved(Entity.RemovalReason reason, CallbackInfo ci) {
        if (ba_crust$handle == ICrustEntityAccess.INVALID_HANDLE) return;
        
        EntityCore.onEntityRemoved(
            ba_crust$lastWorldId,
            ba_crust$lastSectionX, ba_crust$lastSectionY, ba_crust$lastSectionZ,
            ba_crust$handle
        );
        
        ba_crust$handle = ICrustEntityAccess.INVALID_HANDLE;
        ba_crust$lastWorldId = -1;
    }
    
    // ========================================================================
    // NBT 保存拦截 - 将序列化结果写入 C++
    // ========================================================================
    
    /**
     * 实体保存 NBT 时，将数据写入 C++ BlobStore
     * 
     * 拦截 saveWithoutId 方法的 RETURN，此时 compound 已包含完整 NBT
     */
    @Inject(method = "saveWithoutId", at = @At("RETURN"))
    private void ba_crust$onSaveWithoutId(CompoundTag compound, CallbackInfoReturnable<CompoundTag> cir) {
        // 只有绑定了 handle 的实体才需要写入 C++
        if (ba_crust$handle == ICrustEntityAccess.INVALID_HANDLE) return;
        
        Entity self = (Entity)(Object)this;
        EntitySaveHelper.saveEntityNbt(self, compound, 
            ba_crust$lastWorldId, 
            ba_crust$lastSectionX, ba_crust$lastSectionY, ba_crust$lastSectionZ,
            ba_crust$handle);
    }}