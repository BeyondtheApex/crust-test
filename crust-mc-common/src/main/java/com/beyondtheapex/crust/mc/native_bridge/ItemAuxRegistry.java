package com.beyondtheapex.crust.mc.native_bridge;

import com.beyondtheapex.crust.bridge.native_bridge.CrustContainer;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.world.item.Item;

import java.util.HashMap;
import java.util.Map;

/**
 * ItemAuxRegistry - 物品 aux_value 类型注册表
 * 
 * 在游戏启动时扫描所有注册物品，确定每个物品的 aux_value 策略，
 * 然后将映射表传递给 C++ 侧供运行时查询。
 * 
 * 生命周期：
 * 1. 游戏启动，物品注册完成后调用 scanAndRegister()
 * 2. 扫描结果缓存在 Java 和 C++ 两侧
 * 3. 运行时通过 item_id 直接查表获取 aux_type
 */
public class ItemAuxRegistry {
    private static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger(ItemAuxRegistry.class);

    
    /** Java 侧缓存：item_id → AuxType */
    private static final Map<Integer, AuxValueStrategy.AuxType> itemAuxTypes = new HashMap<>();
    
    /** 是否已初始化 */
    private static boolean initialized = false;
    
    /**
     * 扫描所有注册物品并构建映射表
     * 应在物品注册完成后调用（如 FMLCommonSetupEvent）
     */
    public static void scanAndRegister() {
        if (initialized) {
            LOGGER.warn("[Crust] ItemAuxRegistry already initialized");
            return;
        }
        
        long startTime = System.nanoTime();
        int totalItems = 0;
        int[] typeCounts = new int[AuxValueStrategy.AuxType.values().length];
        
        // 扫描所有注册物品
        for (Item item : BuiltInRegistries.ITEM) {
            int itemId = BuiltInRegistries.ITEM.getId(item);
            AuxValueStrategy.AuxType auxType = AuxValueStrategy.determineType(item);
            
            itemAuxTypes.put(itemId, auxType);
            typeCounts[auxType.ordinal()]++;
            totalItems++;
        }
        
        // 将映射表传递给 C++
        registerToCpp();
        
        long elapsed = (System.nanoTime() - startTime) / 1_000_000;
        
        // 输出统计信息
        LOGGER.info("[Crust] ItemAuxRegistry scanned {} items in {}ms", totalItems, elapsed);
        for (AuxValueStrategy.AuxType type : AuxValueStrategy.AuxType.values()) {
            if (typeCounts[type.ordinal()] > 0) {
                LOGGER.info("[Crust]   {}: {} items", type.name(), typeCounts[type.ordinal()]);
            }
        }
        
        initialized = true;
    }
    
    /**
     * 获取物品的 aux_type
     */
    public static AuxValueStrategy.AuxType getAuxType(int itemId) {
        return itemAuxTypes.getOrDefault(itemId, AuxValueStrategy.AuxType.NONE);
    }
    
    /**
     * 获取物品的 aux_type
     */
    public static AuxValueStrategy.AuxType getAuxType(Item item) {
        int itemId = BuiltInRegistries.ITEM.getId(item);
        return getAuxType(itemId);
    }
    
    /**
     * 将映射表传递给 C++
     */
    private static void registerToCpp() {
        if (NativeLoader.isNotInitialized()) {
            LOGGER.warn("[Crust] Native library not loaded, skipping C++ registration");
            return;
        }
        
        // 构建数组格式: [item_id, aux_type, item_id, aux_type, ...]
        // 只包含非 NONE 的条目
        int nonNoneCount = 0;
        for (var entry : itemAuxTypes.entrySet()) {
            if (entry.getValue() != AuxValueStrategy.AuxType.NONE) {
                nonNoneCount++;
            }
        }
        
        int[] data = new int[nonNoneCount * 2];
        int idx = 0;
        for (var entry : itemAuxTypes.entrySet()) {
            if (entry.getValue() != AuxValueStrategy.AuxType.NONE) {
                data[idx++] = entry.getKey();
                data[idx++] = entry.getValue().code;
            }
        }
        
        // 调用 C++ API 注册
        CrustContainer.registerItemAuxTypes(data);
    }
    
    /**
     * 检查是否已初始化
     */
    public static boolean isInitialized() {
        return initialized;
    }
}
