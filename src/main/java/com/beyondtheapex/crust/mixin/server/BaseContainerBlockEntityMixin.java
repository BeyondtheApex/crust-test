package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.core.CrustContainerAccess;
import com.beyondtheapex.crust.native_bridge.CrustContainerProxy;
import net.minecraft.core.BlockPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.Container;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BaseContainerBlockEntity;
import net.minecraft.world.level.block.entity.BlockEntity;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

/**
 * BaseContainerBlockEntity Mixin - 将所有容器操作重定向到 C++
 * 
 * 覆盖的方法：
 * - getItem(slot) - 获取物品
 * - setItem(slot, stack) - 设置物品
 * - removeItem(slot, amount) - 移除指定数量物品
 * - removeItemNoUpdate(slot) - 移除整个槽位物品
 * - isEmpty() - 检查是否为空
 * - clearContent() - 清空容器
 * 
 * 所有原版和大多数 Mod 容器都继承 BaseContainerBlockEntity，
 * 因此这一个 Mixin 可以覆盖绝大多数容器。
 */
@Mixin(BaseContainerBlockEntity.class)
public abstract class BaseContainerBlockEntityMixin implements CrustContainerAccess {
    
    @Unique
    private CrustContainerProxy ba_crust$containerProxy;
    
    @Unique
    private boolean ba_crust$proxyInitialized = false;
    
    /**
     * 检查是否应该使用 C++ 代理
     * 只在服务端使用代理，客户端使用原版逻辑
     */
    @Unique
    private boolean ba_crust$shouldUseProxy() {
        BlockEntity self = (BlockEntity)(Object)this;
        Level level = self.getLevel();
        // level 可能为 null（加载早期）
        // 如果 level 为 null，暂不使用代理
        // 如果是客户端，不使用代理
        return level != null && !level.isClientSide();
    }
    
    /**
     * 懒初始化容器代理（仅服务端）
     */
    @Unique
    private void ba_crust$ensureProxyInitialized() {
        if (!ba_crust$proxyInitialized && ba_crust$shouldUseProxy()) {
            ba_crust$proxyInitialized = true;
            
            Container container = (Container)(Object)this;
            int size = container.getContainerSize();
            
            if (size > 0) {
                BlockEntity self = (BlockEntity)(Object)this;
                Level level = self.getLevel();
                if (level instanceof ServerLevel serverLevel) {
                    int worldId = CrustWorldManager.getWorldId(serverLevel);
                    if (worldId >= 0) {
                        BlockPos pos = self.getBlockPos();
                        int ownerId = pos != null ? pos.hashCode() : 0;
                        
                        ba_crust$containerProxy = CrustContainerProxy.create(worldId, size, ownerId);
                    }
                }
            }
        }
    }
    
    // ========================================================================
    // Container 方法拦截 - 重定向到 C++（仅服务端）
    // ========================================================================
    
    /**
     * getItem(slot) - 获取指定槽位的物品
     */
    @Inject(method = "getItem", at = @At("HEAD"), cancellable = true)
    private void onGetItem(int slot, CallbackInfoReturnable<ItemStack> cir) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            cir.setReturnValue(ba_crust$containerProxy.get(slot));
        }
    }
    
    /**
     * setItem(slot, stack) - 设置指定槽位的物品
     */
    @Inject(method = "setItem", at = @At("HEAD"), cancellable = true)
    private void onSetItem(int slot, ItemStack stack, CallbackInfo ci) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            ba_crust$containerProxy.set(slot, stack);
            ((BlockEntity)(Object)this).setChanged();
            ci.cancel();
        }
    }
    
    /**
     * removeItem(slot, amount) - 从槽位移除指定数量的物品
     */
    @Inject(method = "removeItem", at = @At("HEAD"), cancellable = true)
    private void onRemoveItem(int slot, int amount, CallbackInfoReturnable<ItemStack> cir) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            ItemStack current = ba_crust$containerProxy.get(slot);
            if (current.isEmpty() || amount <= 0) {
                cir.setReturnValue(ItemStack.EMPTY);
                return;
            }
            
            // 分割物品堆
            ItemStack removed = current.split(amount);
            
            // 更新槽位
            if (current.isEmpty()) {
                ba_crust$containerProxy.set(slot, ItemStack.EMPTY);
            } else {
                ba_crust$containerProxy.set(slot, current);
            }
            
            if (!removed.isEmpty()) {
                ((BlockEntity)(Object)this).setChanged();
            }
            
            cir.setReturnValue(removed);
        }
    }
    
    /**
     * removeItemNoUpdate(slot) - 移除整个槽位的物品（不触发更新）
     */
    @Inject(method = "removeItemNoUpdate", at = @At("HEAD"), cancellable = true)
    private void onRemoveItemNoUpdate(int slot, CallbackInfoReturnable<ItemStack> cir) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            ItemStack current = ba_crust$containerProxy.get(slot);
            if (current.isEmpty()) {
                cir.setReturnValue(ItemStack.EMPTY);
                return;
            }
            
            // 清空槽位并返回原物品
            ba_crust$containerProxy.set(slot, ItemStack.EMPTY);
            cir.setReturnValue(current);
        }
    }
    
    /**
     * isEmpty() - 检查容器是否为空
     */
    @Inject(method = "isEmpty", at = @At("HEAD"), cancellable = true)
    private void onIsEmpty(CallbackInfoReturnable<Boolean> cir) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            cir.setReturnValue(ba_crust$containerProxy.isEmpty());
        }
    }
    
    /**
     * clearContent() - 清空容器
     */
    @Inject(method = "clearContent", at = @At("HEAD"), cancellable = true)
    private void onClearContent(CallbackInfo ci) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端使用原版逻辑
        ba_crust$ensureProxyInitialized();
        if (ba_crust$containerProxy != null) {
            ba_crust$containerProxy.clear();
            ci.cancel();
        }
    }
    
    // ========================================================================
    // CrustContainerAccess 接口实现
    // ========================================================================
    
    @Override
    public CrustContainerProxy ba_crust$getContainerProxy() {
        if (!ba_crust$shouldUseProxy()) return null; // 客户端返回 null
        ba_crust$ensureProxyInitialized();
        return ba_crust$containerProxy;
    }
    
    @Override
    public void ba_crust$setContainerProxy(CrustContainerProxy proxy) {
        if (!ba_crust$shouldUseProxy()) return; // 客户端忽略
        this.ba_crust$containerProxy = proxy;
        this.ba_crust$proxyInitialized = true;
    }
}