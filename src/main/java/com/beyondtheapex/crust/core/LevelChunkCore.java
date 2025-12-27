package com.beyondtheapex.crust.core;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.*;
import net.minecraft.core.BlockPos;
import net.minecraft.nbt.CompoundTag;
import net.minecraft.world.Container;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.level.Level;
import net.minecraft.world.level.block.entity.BlockEntity;
import net.minecraft.world.level.block.state.BlockState;

import java.lang.foreign.MemorySegment;

/**
 * LevelChunkCore - 区块级别操作的核心业务逻辑
 * 
 * 重构后支持：
 * 1. BlockEntity NBT 存储（不含容器物品）
 * 2. Container 数据分离存储（CrustContainer）
 * 3. 物品附魔等复杂数据使用 BlobStore
 */
public class LevelChunkCore {
    
    private int worldId = -1;
    private boolean initialized = false;
    private Level level;
    
    public void setLevel(Level level) {
        this.level = level;
    }
    
    private void ensureInit() {
        if (initialized) return;
        initialized = true;
        worldId = CrustWorldManager.getWorldId(level);
    }
    
    public boolean shouldProcess() {
        if (level == null || level.isClientSide()) return false;
        ensureInit();
        return worldId >= 0;
    }
    
    public int getWorldId() {
        ensureInit();
        return worldId;
    }
    
    // ========================================================================
    // BlockEntity 存储
    // ========================================================================
    
    /**
     * 设置 BlockEntity 到 C++ Section
     * 
     * 流程：
     * 1. 保存完整 NBT
     * 2. 使用 removeComponentsFromTag() 移除 Items 等组件
     * 3. 序列化精简 NBT → C++
     * 4. 如果有容器，同步槽位 → CrustContainer
     */
    public void setBlockEntity(BlockEntity blockEntity) {
        if (!shouldProcess()) return;
        
        BlockPos pos = blockEntity.getBlockPos();
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        // 1. 保存完整 NBT
        CompoundTag nbt = blockEntity.saveWithFullMetadata(level.registryAccess());
        
        // 2. 移除 Items/CustomName/Lock 等组件数据（原版方法）
        blockEntity.removeComponentsFromTag(nbt);
        
        // 3. 序列化精简 NBT
        int estimatedSize = DirectNbtSerializer.estimateSize(nbt);
        int bufferSize = Math.max(estimatedSize * 2, 4096);
        
        MemorySegment scratchpad = CrustBlockEntity.allocBlockEntityScratchpad(
            worldId, sx, sy, sz, bufferSize);
        
        if (scratchpad == null) {
            Crust.LOGGER.warn("[Crust] Failed to allocate scratchpad for BlockEntity at {}", pos);
            return;
        }
        
        try {
            DirectNbtSerializer serializer = new DirectNbtSerializer(scratchpad);
            int actualSize = serializer.serialize(nbt);
            
            boolean success = CrustBlockEntity.commitBlockEntity(
                worldId, sx, sy, sz, localX, localY, localZ, actualSize);
            
            if (!success) {
                Crust.LOGGER.warn("[Crust] Failed to commit BlockEntity at {}", pos);
                return;
            }
            
            // 4. 如果是容器，同步物品数据
            if (blockEntity instanceof Container container) {
                syncContainerToNative(container, worldId, sx, sy, sz, localX, localY, localZ);
            }
            
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error serializing BlockEntity at {}: {}", pos, e.getMessage());
            CrustBlockEntity.discardBlockEntityScratchpad(worldId, sx, sy, sz);
        }
    }
    
    /**
     * 从 C++ Section 移除 BlockEntity
     * 同时释放关联的容器页
     */
    public void removeBlockEntity(BlockPos pos) {
        if (!shouldProcess()) return;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        // 先释放容器页
        int pageId = CrustBlockEntity.getContainer(worldId, sx, sy, sz, localX, localY, localZ);
        if (pageId != CrustBlockEntity.INVALID_CONTAINER) {
            CrustContainer.freePage(pageId);
        }
        
        CrustBlockEntity.removeBlockEntity(worldId, sx, sy, sz, localX, localY, localZ);
    }
    
    /**
     * 从 C++ 加载 BlockEntity
     * 同时恢复容器物品数据
     */
    public BlockEntity loadBlockEntityFromNative(BlockPos pos, BlockState state) {
        if (worldId < 0) return null;
        
        int sx = pos.getX() >> 4;
        int sy = pos.getY() >> 4;
        int sz = pos.getZ() >> 4;
        int localX = pos.getX() & 0xF;
        int localY = pos.getY() & 0xF;
        int localZ = pos.getZ() & 0xF;
        
        MemorySegment nbtData = CrustBlockEntity.getBlockEntityNbt(
            worldId, sx, sy, sz, localX, localY, localZ);
        
        if (nbtData == null) return null;
        
        try {
            CompoundTag nbt = DirectNbtDeserializer.fromMemorySegment(nbtData);
            BlockEntity be = BlockEntity.loadStatic(pos, state, nbt, level.registryAccess());
            
            // 恢复容器物品
            if (be instanceof Container container) {
                int pageId = CrustBlockEntity.getContainer(worldId, sx, sy, sz, localX, localY, localZ);
                if (pageId != CrustBlockEntity.INVALID_CONTAINER) {
                    syncContainerFromNative(pageId, container);
                }
            }
            
            return be;
        } catch (Exception e) {
            Crust.LOGGER.error("[Crust] Error loading BlockEntity at {}: {}", pos, e.getMessage());
            return null;
        }
    }
    
    // ========================================================================
    // Container 同步
    // ========================================================================
    
    /**
     * 同步 Minecraft Container → Native
     */
    private void syncContainerToNative(Container container, int worldId, 
                                        int sx, int sy, int sz,
                                        int localX, int localY, int localZ) {
        int size = container.getContainerSize();
        if (size <= 0) return;
        
        // 获取或分配容器页
        int pageId = CrustBlockEntity.getContainer(worldId, sx, sy, sz, localX, localY, localZ);
        if (pageId == CrustBlockEntity.INVALID_CONTAINER) {
            // 计算合适的页大小
            int pageSize = getContainerPageSize(size);
            pageId = CrustContainer.allocPage(pageSize, 0);
            if (pageId == CrustContainer.INVALID_PAGE_ID) {
                Crust.LOGGER.warn("[Crust] Failed to allocate container page for size {}", size);
                return;
            }
            CrustBlockEntity.setContainer(worldId, sx, sy, sz, localX, localY, localZ, pageId);
        }
        
        // 同步每个槽位
        for (int i = 0; i < size; i++) {
            ItemStack stack = container.getItem(i);
            syncItemStackToSlot(stack, pageId, i);
        }
    }
    
    /**
     * 同步 Native Container → Minecraft
     */
    private void syncContainerFromNative(int pageId, Container container) {
        int size = container.getContainerSize();
        for (int i = 0; i < size; i++) {
            CrustContainer.SlotData slot = CrustContainer.getSlot(pageId, i);
            ItemStack stack = slotDataToItemStack(slot);
            container.setItem(i, stack);
        }
    }
    
    // ========================================================================
    // ItemStack ↔ SlotData 转换
    // ========================================================================
    
    /**
     * ItemStack → SlotData
     * 
     * TODO: 完善物品 ID 映射和组件数据处理
     */
    private void syncItemStackToSlot(ItemStack stack, int pageId, int slotIndex) {
        if (stack.isEmpty()) {
            CrustContainer.clearSlot(pageId, slotIndex);
            return;
        }
        
        // TODO: 使用注册表获取真正的 item ID
        int itemId = net.minecraft.core.registries.BuiltInRegistries.ITEM.getId(stack.getItem());
        int count = stack.getCount();
        int flags = 0;
        int auxValue = 0;
        int extraRef = CrustContainer.INVALID_PAGE_ID;
        
        // 处理耐久值
        if (stack.isDamageableItem()) {
            flags |= 0x04; // IS_DAMAGED
            auxValue = stack.getDamageValue();
        }
        
        // TODO: 处理附魔等组件数据 → BlobStore
        // 暂时不处理，后续完善
        
        CrustContainer.setSlot(pageId, slotIndex, itemId, count, flags, auxValue, extraRef);
    }
    
    /**
     * SlotData → ItemStack
     * 
     * TODO: 完善物品 ID 映射和组件数据恢复
     */
    private ItemStack slotDataToItemStack(CrustContainer.SlotData slot) {
        if (slot == null || slot.isEmpty()) {
            return ItemStack.EMPTY;
        }
        
        // TODO: 使用注册表获取物品
        var item = net.minecraft.core.registries.BuiltInRegistries.ITEM.byId(slot.itemId());
        ItemStack stack = new ItemStack(item, slot.count());
        
        // 恢复耐久值
        if ((slot.flags() & 0x04) != 0 && stack.isDamageableItem()) {
            stack.setDamageValue(slot.auxValue());
        }
        
        // TODO: 恢复附魔等组件数据
        // 暂时不处理，后续完善
        
        return stack;
    }
    
    /**
     * 根据容器大小选择合适的页大小
     */
    private int getContainerPageSize(int containerSize) {
        if (containerSize <= 5) return 5;   // 漏斗
        if (containerSize <= 9) return 9;   // 发射器
        if (containerSize <= 27) return 27; // 箱子
        return 54;                           // 大箱子
    }
}
