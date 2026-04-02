package com.beyondtheapex.crust.mc.native_bridge;

import com.beyondtheapex.crust.bridge.native_bridge.CrustContainer;
import net.minecraft.core.NonNullList;
import net.minecraft.core.RegistryAccess;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;

import javax.annotation.Nonnull;
import java.util.Collections;
import java.util.Objects;

/**
 * Crust Container Proxy - 代理列表
 * 
 * 继承 NonNullList<ItemStack>，所有操作都路由到 C++ 内存
 * 用于替换原版的 NonNullList<ItemStack>
 * 
 * 设计原则：
 * - Java 对象只是 C++ 数据的代理/视图
 * - get/set/size 等操作直接调用 C++ API
 * - 不持有任何 ItemStack 实例（临时创建后返回）
 */
@SuppressWarnings("preview")
public class CrustContainerProxy extends NonNullList<ItemStack> {
    
    /** 世界 ID */
    private final int worldId;
    
    /** C++ 容器页 ID */
    private final int pageId;
    
    /** 容器大小（覆盖父类的 list.size()） */
    private final int containerSize;
    
    /** 用于物品序列化的 registry 引用 */
    private RegistryAccess registries;
    
    /**
     * 创建容器代理
     * 
     * @param worldId 世界 ID
     * @param pageId C++ 容器页 ID
     * @param size 容器大小
     */
    public CrustContainerProxy(int worldId, int pageId, int size) {
        // 传入空列表和 EMPTY 作为默认值
        // 实际数据存储在 C++，这里的列表只是占位符
        super(Collections.emptyList(), ItemStack.EMPTY);
        this.worldId = worldId;
        this.pageId = pageId;
        this.containerSize = size;
    }
    
    /**
     * 创建容器代理并分配 C++ 内存
     * 
     * @param worldId 世界 ID
     * @param size 容器大小 (5/9/27/54)
     * @param ownerId 所有者 ID (用于追踪)
     * @return 代理对象，分配失败返回 null
     */
    public static CrustContainerProxy create(int worldId, int size, int ownerId) {
        int pageId = CrustContainer.allocPage(worldId, size, ownerId);
        if (pageId == CrustContainer.INVALID_PAGE_ID) {
            return null;
        }
        return new CrustContainerProxy(worldId, pageId, size);
    }
    
    /**
     * 设置 registry 引用（用于物品序列化）
     */
    public void setRegistries(RegistryAccess registries) {
        this.registries = registries;
    }
    
    public int getPageId() {
        return pageId;
    }
    
    // ========================================================================
    // NonNullList 方法覆盖 - 代理到 C++
    // ========================================================================
    
    @Override
    public int size() {
        return containerSize;
    }
    
    @Nonnull
    @Override
    public ItemStack get(int index) {
        checkIndex(index);
        
        CrustContainer.SlotData slot = CrustContainer.getSlot(worldId, pageId, index);
        if (slot == null || slot.isEmpty()) {
            return ItemStack.EMPTY;
        }
        
        return slotDataToItemStack(slot);
    }
    
    @Override
    public ItemStack set(int index, ItemStack stack) {
        Objects.requireNonNull(stack, "ItemStack cannot be null");
        checkIndex(index);
        
        // 获取旧值
        ItemStack oldStack = get(index);
        
        // 设置新值
        if (stack.isEmpty()) {
            CrustContainer.clearSlot(worldId, pageId, index);
        } else {
            itemStackToSlot(stack, index);
        }
        
        return oldStack;
    }
    
    @Override
    public void clear() {
        CrustContainer.clearAll(worldId, pageId);
    }
    
    @Override
    public boolean isEmpty() {
        for (int i = 0; i < containerSize; i++) {
            CrustContainer.SlotData slot = CrustContainer.getSlot(worldId, pageId, i);
            if (slot != null && !slot.isEmpty()) {
                return false;
            }
        }
        return true;
    }

    // ========================================================================
    // ItemStack <-> SlotData 转换
    // ========================================================================
    
    /**
     * 将 SlotData 转换为 ItemStack
     */
    private ItemStack slotDataToItemStack(CrustContainer.SlotData slot) {
        if (slot.isEmpty()) {
            return ItemStack.EMPTY;
        }
        
        // 通过 ID 获取物品类型
        Item item = BuiltInRegistries.ITEM.byId(slot.itemId());
        if (item == Items.AIR) {
            return ItemStack.EMPTY;
        }
        
        // 创建 ItemStack
        ItemStack stack = new ItemStack(item, slot.count());
        
        // 从 flags 解析 aux_type（检查 AUX_VALID 标志）
        AuxValueStrategy.AuxType auxType = AuxValueStrategy.parseAuxType(slot.flags());
        
        // 从 aux_value 恢复快速路径组件（仅当 AUX_VALID 时）
        if (auxType != AuxValueStrategy.AuxType.NONE && slot.auxValue() != 0) {
            AuxValueStrategy.applyAuxValue(stack, auxType, slot.auxValue());
        }
        
        // 从 BlobStore 恢复组件数据 (附魔, 自定义名称等)
        if ((slot.flags() & AuxValueStrategy.FLAG_HAS_DATA) != 0 && slot.extraRef() != 0 && registries != null) {
            ItemComponentSerializer.deserializeFromBlob(stack, worldId, slot.extraRef(), registries);
        }
        
        return stack;
    }
    
    /**
     * 将 ItemStack 写入槽位
     */
    private void itemStackToSlot(ItemStack stack, int slotIndex) {
        if (stack.isEmpty()) {
            CrustContainer.clearSlot(worldId, pageId, slotIndex);
            return;
        }
        
        // 获取物品 ID
        int itemId = BuiltInRegistries.ITEM.getId(stack.getItem());
        int count = stack.getCount();
        
        // 获取此物品的 aux_value 类型
        AuxValueStrategy.AuxType auxType = ItemAuxRegistry.getAuxType(stack.getItem());
        
        // 提取 aux_value（仅当物品符合预期时）
        int auxValue = 0;
        if (AuxValueStrategy.isAuxValid(stack, auxType)) {
            auxValue = AuxValueStrategy.extractAuxValue(stack, auxType);
        } else {
            // 物品被修改（如移除了 DAMAGE 组件），不使用快速路径
            auxType = AuxValueStrategy.AuxType.NONE;
        }
        
        // 序列化其他组件到 BlobStore
        int extraRef = 0;
        if (registries != null) {
            extraRef = ItemComponentSerializer.serializeToBlob(worldId, stack, registries);
        }
        
        // 构建 flags（包含 aux_type 和 AUX_VALID）
        int flags = AuxValueStrategy.buildFlags(stack, auxType, extraRef != 0);
        
        CrustContainer.setSlot(worldId, pageId, slotIndex, itemId, count, flags, auxValue, extraRef);
    }
    
    // ========================================================================
    // 生命周期管理
    // ========================================================================
    
    /**
     * 释放 C++ 资源
     * 调用者需要确保在 BlockEntity 被移除时调用此方法
     */
    public void release() {
        CrustContainer.freePage(worldId, pageId);
    }
    
    /**
     * 检查索引是否有效
     */
    private void checkIndex(int index) {
        if (index < 0 || index >= containerSize) {
            throw new IndexOutOfBoundsException("Index: " + index + ", Size: " + containerSize);
        }
    }
    
    @Override
    public String toString() {
        return "CrustContainerProxy[pageId=" + pageId + ", size=" + containerSize + "]";
    }
}