package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.core.BlockEntityCore;
import com.beyondtheapex.crust.core.BlockEntitySaveHelper;
import com.beyondtheapex.crust.api.ICrustBlockEntityAccess;
import com.beyondtheapex.crust.native_bridge.CrustBlockEntity;
import net.minecraft.core.BlockPos;
import net.minecraft.core.HolderLookup;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * BlockEntity Mixin - 绑定 Java BlockEntity 生命周期到 C++ BlockEntityRegistry
 * 
 * 只负责事件拦截和字段存储，业务逻辑委托给 BlockEntityCore。
 * 
 * 注意：只在服务端操作，客户端使用原版逻辑
 * 注意：BlockEntity 不会移动（位置固定），没有 Section 转移逻辑
 */
@Mixin(BlockEntity.class)
public abstract class BlockEntityMixin implements ICrustBlockEntityAccess {
    
    @Shadow public abstract BlockPos getBlockPos();
    @Shadow public abstract Level getLevel();
    
    /** C++ BlockEntityRegistry handle */
    @Unique
    private int ba_crust$handle = ICrustBlockEntityAccess.INVALID_HANDLE;
    
    /** 最后注册时的 Section 坐标 (用于移除时定位) */
    @Unique
    private int ba_crust$lastSectionX;
    @Unique
    private int ba_crust$lastSectionY;
    @Unique
    private int ba_crust$lastSectionZ;
    @Unique
    private int ba_crust$lastWorldId = -1;
    
    // ========================================================================
    // ICrustBlockEntityAccess 实现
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
    
    // ========================================================================
    // 生命周期拦截 - 委托给 BlockEntityCore
    // ========================================================================
    
    /**
     * BlockEntity 设置 Level 时注册到 C++
     */
    @Inject(method = "setLevel", at = @At("TAIL"))
    private void ba_crust$onSetLevel(Level level, CallbackInfo ci) {
        // 避免重复注册
        if (ba_crust$handle != ICrustBlockEntityAccess.INVALID_HANDLE) return;
        
        BlockEntity self = (BlockEntity)(Object)this;
        int handle = BlockEntityCore.onBlockEntitySetLevel(self, level);
        
        if (handle != CrustBlockEntity.INVALID_HANDLE) {
            ba_crust$handle = handle;
            // 记录 Section 坐标
            BlockPos pos = self.getBlockPos();
            ba_crust$lastWorldId = BlockEntityCore.getWorldIdForBlockEntity(self);
            ba_crust$lastSectionX = pos.getX() >> 4;
            ba_crust$lastSectionY = pos.getY() >> 4;
            ba_crust$lastSectionZ = pos.getZ() >> 4;
        }
    }
    
    /**
     * BlockEntity 被移除时从 C++ 注销
     */
    @Inject(method = "setRemoved", at = @At("HEAD"))
    private void ba_crust$onSetRemoved(CallbackInfo ci) {
        if (ba_crust$handle == ICrustBlockEntityAccess.INVALID_HANDLE) return;
        
        // 使用缓存的坐标，因为此时 BlockEntity 可能已经从世界移除
        BlockEntityCore.onBlockEntityRemovedCached(
            ba_crust$lastWorldId,
            ba_crust$lastSectionX, ba_crust$lastSectionY, ba_crust$lastSectionZ,
            ba_crust$handle
        );
        
        ba_crust$handle = ICrustBlockEntityAccess.INVALID_HANDLE;
        ba_crust$lastWorldId = -1;
    }
    
    // ========================================================================
    // NBT 保存拦截 - 将序列化结果写入 C++
    // ========================================================================
    
    /**
     * BlockEntity 保存 NBT 时，将数据写入 C++ BlobStore
     * 
     * 拦截 saveWithFullMetadata 方法的 RETURN，此时返回值已包含完整 NBT
     */
    @Inject(method = "saveWithFullMetadata", at = @At("RETURN"))
    private void ba_crust$onSaveWithFullMetadata(HolderLookup.Provider registries, 
                                                   CallbackInfoReturnable<CompoundTag> cir) {
        // 只有绑定了 handle 的 BlockEntity 才需要写入 C++
        if (ba_crust$handle == ICrustBlockEntityAccess.INVALID_HANDLE) return;
        
        BlockEntity self = (BlockEntity)(Object)this;
        CompoundTag nbt = cir.getReturnValue();
        
        BlockEntitySaveHelper.saveBlockEntityNbt(self, nbt,
            ba_crust$lastWorldId,
            ba_crust$lastSectionX, ba_crust$lastSectionY, ba_crust$lastSectionZ,
            ba_crust$handle);
    }}