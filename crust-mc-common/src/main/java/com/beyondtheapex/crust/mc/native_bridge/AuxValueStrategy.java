package com.beyondtheapex.crust.mc.native_bridge;

import net.minecraft.core.component.DataComponentType;
import net.minecraft.core.component.DataComponents;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.item.Item;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.alchemy.PotionContents;
import net.minecraft.world.item.component.DyedItemColor;
import net.minecraft.world.level.saveddata.maps.MapId;

import javax.annotation.Nullable;
import java.util.*;

/**
 * AuxValueStrategy - 快速路径优先级系统
 * 
 * 决定每个物品类型的 aux_value 应该存储哪个组件值
 * 
 * aux_value 是 32 位整数，可以存储：
 * - 耐久度 (DAMAGE)
 * - 药水类型 ID
 * - 染色颜色 (RGB)
 * - 地图 ID
 * - 等等
 * 
 * 优先级规则（按重要性排序）：
 * 1. DAMAGE - 工具/武器/护甲（几乎每个可损坏物品都有）
 * 2. POTION - 药水类型 ID（药水、箭矢、滞留药水等）
 * 3. DYED_COLOR - 染色颜色（皮革护甲）
 * 4. MAP_ID - 地图编号
 */
public class AuxValueStrategy {
    
    // ========================================================================
    // SlotFlags 常量 - 必须与 C++ ContainerStorage.h 保持同步
    // ========================================================================
    
    /** 标志位：有额外数据 (extra_ref → BlobStore) */
    public static final int FLAG_HAS_DATA = 0x01;
    
    /** 标志位：嵌套容器 (extra_ref → ContainerPage) */
    public static final int FLAG_HAS_CHILD = 0x02;
    
    /** 标志位：aux_value 有效 (符合物品默认 Strategy) */
    public static final int FLAG_AUX_VALID = 0x04;
    
    /** aux_type 在 flags 中的掩码 (bits 4-6) */
    public static final int FLAG_AUX_TYPE_MASK = 0x70;
    
    /** aux_type 在 flags 中的位移量 */
    public static final int FLAG_AUX_TYPE_SHIFT = 4;
    
    // ========================================================================
    // AuxType 枚举
    // ========================================================================
    
    /** aux_value 类型枚举 - 必须与 C++ 侧保持同步 */
    public enum AuxType {
        NONE(0),           // 无快速路径
        DAMAGE(1),         // 耐久度
        POTION_ID(2),      // 药水类型 ID
        DYED_COLOR(3),     // 染色 RGB
        MAP_ID(4),         // 地图编号
        REPAIR_COST(5),    // 铁砧修复成本
        BASE_COLOR(6);     // 基础颜色 (旗帜等)
        
        public final int code;
        AuxType(int code) { this.code = code; }
        
        public static AuxType fromCode(int code) {
            for (AuxType t : values()) {
                if (t.code == code) return t;
            }
            return NONE;
        }
    }
    
    /** 优先级规则列表 */
    private static final List<AuxRule> RULES = new ArrayList<>();
    
    static {
        // 优先级从高到低注册
        // 最先匹配的规则生效
        
        // 1. 可损坏物品 → 使用 DAMAGE
        RULES.add(new AuxRule() {
            @Override
            public AuxType check(Item item) {
                // 检查物品是否可损坏
                ItemStack testStack = new ItemStack(item);
                if (testStack.isDamageableItem()) {
                    return AuxType.DAMAGE;
                }
                return null;
            }
        });
        
        // 2. 药水相关物品 → 使用 POTION_ID
        RULES.add(new AuxRule() {
            @Override
            public AuxType check(Item item) {
                // 检查物品默认是否有 POTION_CONTENTS 组件
                ItemStack testStack = new ItemStack(item);
                if (testStack.has(DataComponents.POTION_CONTENTS)) {
                    return AuxType.POTION_ID;
                }
                return null;
            }
        });
        
        // 3. 可染色物品 → 使用 DYED_COLOR
        RULES.add(new AuxRule() {
            @Override
            public AuxType check(Item item) {
                ItemStack testStack = new ItemStack(item);
                if (testStack.has(DataComponents.DYED_COLOR)) {
                    return AuxType.DYED_COLOR;
                }
                return null;
            }
        });
        
        // 4. 地图物品 → 使用 MAP_ID
        RULES.add(new AuxRule() {
            @Override
            public AuxType check(Item item) {
                ItemStack testStack = new ItemStack(item);
                if (testStack.has(DataComponents.MAP_ID)) {
                    return AuxType.MAP_ID;
                }
                return null;
            }
        });
    }
    
    /**
     * 确定物品类型的 aux_value 策略
     */
    public static AuxType determineType(Item item) {
        for (AuxRule rule : RULES) {
            AuxType type = rule.check(item);
            if (type != null) {
                return type;
            }
        }
        return AuxType.NONE;
    }
    
    /**
     * 检查物品实例是否符合其预期的 Strategy
     * 
     * 用于检测被修改的物品（如通过指令移除 DAMAGE 组件的"无敌"剑）
     * 
     * @param stack 物品堆栈
     * @param expectedType 预期的 aux_type（根据物品类型确定）
     * @return true 如果符合预期，false 如果被修改
     */
    public static boolean isAuxValid(ItemStack stack, AuxType expectedType) {
        if (expectedType == AuxType.NONE) {
            return true; // 无预期组件，始终有效
        }
        
        return switch (expectedType) {
            case DAMAGE -> stack.isDamageableItem() && stack.has(DataComponents.DAMAGE);
            case POTION_ID -> stack.has(DataComponents.POTION_CONTENTS);
            case DYED_COLOR -> stack.has(DataComponents.DYED_COLOR);
            case MAP_ID -> stack.has(DataComponents.MAP_ID);
            case REPAIR_COST -> true; // REPAIR_COST 可以是 0，始终有效
            case BASE_COLOR -> stack.has(DataComponents.BASE_COLOR);
            default -> true;
        };
    }
    
    /**
     * 构建 flags 值（包含 aux_type 和 AUX_VALID）
     * 
     * @param stack 物品堆栈
     * @param auxType 物品的 aux_type
     * @param hasExtraData 是否有 BlobStore 数据
     * @return flags 值
     */
    public static int buildFlags(ItemStack stack, AuxType auxType, boolean hasExtraData) {
        int flags = 0;
        
        // 设置 HAS_DATA 标志
        if (hasExtraData) {
            flags |= FLAG_HAS_DATA;
        }
        
        // 设置 AUX_VALID 和 aux_type
        if (auxType != AuxType.NONE && isAuxValid(stack, auxType)) {
            flags |= FLAG_AUX_VALID;
            flags |= (auxType.code << FLAG_AUX_TYPE_SHIFT) & FLAG_AUX_TYPE_MASK;
        }
        
        return flags;
    }
    
    /**
     * 从 flags 解析 aux_type
     */
    public static AuxType parseAuxType(int flags) {
        if ((flags & FLAG_AUX_VALID) == 0) {
            return AuxType.NONE; // aux 无效
        }
        int code = (flags & FLAG_AUX_TYPE_MASK) >> FLAG_AUX_TYPE_SHIFT;
        return AuxType.fromCode(code);
    }
    
    /**
     * 从 ItemStack 提取 aux_value
     */
    public static int extractAuxValue(ItemStack stack, AuxType type) {
        return switch (type) {
            case DAMAGE -> stack.getDamageValue();
            case POTION_ID -> extractPotionId(stack);
            case DYED_COLOR -> extractDyedColor(stack);
            case MAP_ID -> extractMapId(stack);
            case REPAIR_COST -> stack.getOrDefault(DataComponents.REPAIR_COST, 0);
            case BASE_COLOR -> extractBaseColor(stack);
            default -> 0;
        };
    }
    
    /**
     * 将 aux_value 应用到 ItemStack
     */
    public static void applyAuxValue(ItemStack stack, AuxType type, int value) {
        switch (type) {
            case DAMAGE -> stack.setDamageValue(value);
            case POTION_ID -> applyPotionId(stack, value);
            case DYED_COLOR -> applyDyedColor(stack, value);
            case MAP_ID -> applyMapId(stack, value);
            case REPAIR_COST -> {
                if (value > 0) stack.set(DataComponents.REPAIR_COST, value);
            }
            case BASE_COLOR -> applyBaseColor(stack, value);
            default -> { }
        }
    }
    
    // ========================================================================
    // 辅助方法 - 提取值
    // ========================================================================
    
    private static int extractPotionId(ItemStack stack) {
        PotionContents contents = stack.get(DataComponents.POTION_CONTENTS);
        if (contents != null && contents.potion().isPresent()) {
            // 获取药水注册表 ID
            return BuiltInRegistries.POTION.getId(contents.potion().get().value());
        }
        return 0;
    }
    
    private static int extractDyedColor(ItemStack stack) {
        DyedItemColor color = stack.get(DataComponents.DYED_COLOR);
        if (color != null) {
            return color.rgb();
        }
        return 0;
    }
    
    private static int extractMapId(ItemStack stack) {
        MapId mapId = stack.get(DataComponents.MAP_ID);
        if (mapId != null) {
            return mapId.id();
        }
        return 0;
    }
    
    private static int extractBaseColor(ItemStack stack) {
        var color = stack.get(DataComponents.BASE_COLOR);
        if (color != null) {
            return color.getId();
        }
        return 0;
    }
    
    // ========================================================================
    // 辅助方法 - 应用值
    // ========================================================================
    
    private static void applyPotionId(ItemStack stack, int potionId) {
        if (potionId > 0) {
            var potion = BuiltInRegistries.POTION.byId(potionId);  // MC 1.21.11: get by ID
            if (potion != null) {
                var holder = BuiltInRegistries.POTION.wrapAsHolder(potion);  // Wrap as Holder
                stack.set(DataComponents.POTION_CONTENTS, new PotionContents(holder));
            }
        }
    }
    
    private static void applyDyedColor(ItemStack stack, int rgb) {
        if (rgb != 0) {
            stack.set(DataComponents.DYED_COLOR, new DyedItemColor(rgb));  // MC 1.21.11: DyedItemColor only takes rgb
        }
    }
    
    private static void applyMapId(ItemStack stack, int mapId) {
        if (mapId > 0) {
            stack.set(DataComponents.MAP_ID, new MapId(mapId));
        }
    }
    
    private static void applyBaseColor(ItemStack stack, int colorId) {
        if (colorId >= 0 && colorId < 16) {
            var color = net.minecraft.world.item.DyeColor.byId(colorId);
            stack.set(DataComponents.BASE_COLOR, color);
        }
    }
    
    // ========================================================================
    // 规则接口
    // ========================================================================
    
    @FunctionalInterface
    interface AuxRule {
        /**
         * 检查物品是否匹配此规则
         * @return 匹配时返回 AuxType，不匹配返回 null
         */
        @Nullable
        AuxType check(Item item);
    }
}
