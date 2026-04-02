package com.beyondtheapex.crust.mc.native_bridge;

import com.beyondtheapex.crust.bridge.native_bridge.CrustBlobStore;
import com.beyondtheapex.crust.bridge.native_bridge.CrustContainer;
import io.netty.buffer.ByteBuf;
import io.netty.buffer.Unpooled;
import net.minecraft.core.RegistryAccess;
import net.minecraft.core.component.DataComponentPatch;
import net.minecraft.core.component.DataComponentType;
import net.minecraft.core.component.DataComponents;
import net.minecraft.network.RegistryFriendlyByteBuf;
import net.minecraft.world.item.ItemStack;

import javax.annotation.Nullable;
import java.util.Optional;

/**
 * ItemStack 组件序列化器
 * 
 * 将 DataComponentPatch 序列化为 byte[]，存储到 C++ BlobStore
 * 使用原版网络序列化格式 (STREAM_CODEC)，确保与客户端兼容
 * 
 * 快速路径：
 * - 大部分物品（石头、木头等）没有额外组件，不需要序列化
 * - 工具/武器只有耐久度，存储在 SlotData.aux_value
 * - 只有附魔、自定义名称等才需要序列化到 BlobStore
 */
public class ItemComponentSerializer {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(ItemComponentSerializer.class);

    
    /** 空组件的 BlobStore ID */
    public static final int NO_EXTRA_DATA = 0;
    
    // ========================================================================
    // 快速路径检测 - 判断是否需要序列化到 BlobStore
    // ========================================================================
    
    /**
     * 获取应该被快速路径（aux_value）处理的组件类型
     * 根据物品类型返回对应的组件
     */
    private static DataComponentType<?> getAuxValueComponent(ItemStack stack) {
        AuxValueStrategy.AuxType auxType = ItemAuxRegistry.getAuxType(stack.getItem());
        return switch (auxType) {
            case DAMAGE -> DataComponents.DAMAGE;
            case POTION_ID -> DataComponents.POTION_CONTENTS;
            case DYED_COLOR -> DataComponents.DYED_COLOR;
            case MAP_ID -> DataComponents.MAP_ID;
            case REPAIR_COST -> DataComponents.REPAIR_COST;
            case BASE_COLOR -> DataComponents.BASE_COLOR;
            default -> null;
        };
    }
    
    /**
     * 检查 ItemStack 是否需要存储额外组件数据到 BlobStore
     * 
     * 不需要存储的情况：
     * - 组件为空（普通物品）
     * - 只有 aux_value 可以处理的组件（耐久度/药水ID等）
     * 
     * 需要存储的情况：
     * - 附魔
     * - 自定义名称
     * - 描述文本
     * - 其他任何自定义组件
     */
    public static boolean needsExtraData(ItemStack stack) {
        if (stack.isEmpty()) {
            return false;
        }
        
        DataComponentPatch patch = stack.getComponentsPatch();
        if (patch.isEmpty()) {
            return false;
        }
        
        // 获取此物品 aux_value 处理的组件类型
        DataComponentType<?> auxComponent = getAuxValueComponent(stack);
        
        // 检查每个组件
        for (var entry : patch.entrySet()) {
            DataComponentType<?> type = entry.getKey();
            Optional<?> value = entry.getValue();
            
            // 忽略已删除的组件
            if (value.isEmpty()) {
                continue;
            }
            
            // 跳过由 aux_value 处理的组件
            if (type == auxComponent) {
                continue;
            }
            
            // 任何其他组件都需要 BlobStore
            return true;
        }
        
        return false;
    }
    
    // ========================================================================
    // 序列化
    // ========================================================================
    
    /**
     * 序列化 ItemStack 的组件到 byte[]
     * 
     * @param stack 物品堆栈
     * @param registries Registry 引用（用于网络编码）
     * @return 序列化后的字节数组，无额外组件返回 null
     */
    @Nullable
    public static byte[] serialize(ItemStack stack, RegistryAccess registries) {
        if (!needsExtraData(stack)) {
            return null;
        }
        
        try {
            // 获取组件补丁（不包括默认值）
            DataComponentPatch patch = stack.getComponentsPatch();
            
            // 获取此物品 aux_value 处理的组件类型
            DataComponentType<?> auxComponent = getAuxValueComponent(stack);
            
            // 创建过滤后的补丁（排除 aux_value 已处理的组件）
            DataComponentPatch.Builder filteredBuilder = DataComponentPatch.builder();
            
            for (var entry : patch.entrySet()) {
                DataComponentType<?> type = entry.getKey();
                Optional<?> value = entry.getValue();
                
                // 跳过由 aux_value 处理的组件
                if (type == auxComponent) {
                    continue;
                }
                
                if (value.isPresent()) {
                    // 有值 - 添加到补丁
                    addToBuilder(filteredBuilder, type, value.get());
                } else {
                    // 删除标记
                    filteredBuilder.remove(type);
                }
            }
            
            DataComponentPatch filteredPatch = filteredBuilder.build();
            if (filteredPatch.isEmpty()) {
                return null;
            }
            
            // 使用 Netty ByteBuf 进行序列化
            ByteBuf byteBuf = Unpooled.buffer();
            try {
                RegistryFriendlyByteBuf buffer = new RegistryFriendlyByteBuf(byteBuf, registries);
                
                // 使用原版网络编码器
                DataComponentPatch.STREAM_CODEC.encode(buffer, filteredPatch);
                
                // 提取字节数组
                byte[] result = new byte[buffer.readableBytes()];
                buffer.readBytes(result);
                return result;
            } finally {
                byteBuf.release();
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to serialize item components: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 辅助方法：将类型化的值添加到 Builder
     */
    @SuppressWarnings("unchecked")
    private static <T> void addToBuilder(DataComponentPatch.Builder builder, 
                                          DataComponentType<T> type, Object value) {
        builder.set(type, (T) value);
    }    
    // ========================================================================
    // 反序列化
    // ========================================================================
    
    /**
     * 从 byte[] 反序列化组件数据并应用到 ItemStack
     * 
     * @param stack 目标物品堆栈
     * @param data 序列化的组件数据
     * @param registries Registry 引用
     * @return 成功返回 true
     */
    public static boolean deserialize(ItemStack stack, byte[] data, RegistryAccess registries) {
        if (data == null || data.length == 0) {
            return true; // 无额外数据，不需要处理
        }
        
        try {
            ByteBuf byteBuf = Unpooled.wrappedBuffer(data);
            try {
                RegistryFriendlyByteBuf buffer = new RegistryFriendlyByteBuf(byteBuf, registries);
                
                // 使用原版网络解码器
                DataComponentPatch patch = DataComponentPatch.STREAM_CODEC.decode(buffer);
                
                // 应用组件到 ItemStack
                stack.applyComponentsAndValidate(patch);
                
                return true;
            } finally {
                byteBuf.release();
            }
        } catch (Exception e) {
            LOGGER.error("[Crust] Failed to deserialize item components: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 从 BlobStore ID 反序列化组件数据并应用到 ItemStack
     * 
     * @param stack 目标物品堆栈
     * @param worldId 世界 ID
     * @param blobId BlobStore 中的 ID
     * @param registries Registry 引用
     * @return 成功返回 true
     */
    public static boolean deserializeFromBlob(ItemStack stack, int worldId, int blobId, RegistryAccess registries) {
        if (blobId == NO_EXTRA_DATA || blobId == CrustContainer.INVALID_PAGE_ID) {
            return true; // 无额外数据
        }
        
        byte[] data = CrustBlobStore.getBytes(worldId, blobId);
        if (data == null) {
            LOGGER.warn("[Crust] BlobStore entry not found: {}", blobId);
            return false;
        }
        
        return deserialize(stack, data, registries);
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 将组件数据存入 BlobStore 并返回 ID
     * 
     * @param worldId 世界 ID
     * @param stack 物品堆栈
     * @param registries Registry 引用
     * @return BlobStore ID，无需存储返回 NO_EXTRA_DATA
     */
    public static int serializeToBlob(int worldId, ItemStack stack, RegistryAccess registries) {
        byte[] data = serialize(stack, registries);
        if (data == null) {
            return NO_EXTRA_DATA;
        }
        
        return CrustBlobStore.intern(worldId, data);
    }
}