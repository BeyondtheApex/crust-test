package com.beyondtheapex.crust.bridge.native_bridge;

import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

import com.beyondtheapex.crust.bridge.generated.CrustNative;

import java.lang.foreign.*;

/**
 * Crust Native Bridge - Container Storage API
 * 
 * 提供容器页 (Container Page) 和槽位 (Slot) 的操作
 * 支持 5/9/27/54 槽容器（漏斗、发射器、箱子、大箱子）
 */
@SuppressWarnings("preview")
public class CrustContainer {
    private static final Logger LOGGER = LoggerFactory.getLogger(CrustContainer.class);

    
    /** 无效容器页 ID */
    public static final int INVALID_PAGE_ID = 0xFFFFFFFF;
    
    // ========================================================================
    // 页分配与释放
    // ========================================================================
    
    /**
     * 分配容器页
     * 
     * @param worldId 世界 ID
     * @param slotCount 槽位数量 (5/9/27/54)
     * @param ownerId 所有者 ID (用于追踪)
     * @return 容器页 ID，失败返回 INVALID_PAGE_ID
     */
    public static int allocPage(int worldId, int slotCount, int ownerId) {
        if (NativeLoader.isNotInitialized()) return INVALID_PAGE_ID;
        try {
            return CrustNative.crust_allocContainerPage(worldId, (byte) slotCount, ownerId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] allocContainerPage failed: {}", e.getMessage());
            return INVALID_PAGE_ID;
        }
    }
    
    /**
     * 释放容器页
     * @param worldId 世界 ID
     */
    public static void freePage(int worldId, int pageId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_freeContainerPage(worldId, pageId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] freeContainerPage failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取容器页的槽位数量
     * @param worldId 世界 ID
     */
    public static int getSlotCount(int worldId, int pageId) {
        if (NativeLoader.isNotInitialized()) return 0;
        try {
            return CrustNative.crust_getContainerSlotCount(worldId, pageId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getContainerSlotCount failed: {}", e.getMessage());
            return 0;
        }
    }
    
    // ========================================================================
    // 槽位读写
    // ========================================================================
    
    /**
     * 设置槽位数据
     * 
     * @param worldId 世界 ID
     * @param pageId 容器页 ID
     * @param slotIndex 槽位索引
     * @param itemId 物品类型 ID
     * @param count 堆叠数量
     * @param flags 标志位
     * @param auxValue 辅助值 (耐久/药水ID等)
     * @param extraRef BlobStore 引用或子容器 ID
     * @return 成功返回 true
     */
    public static boolean setSlot(int worldId, int pageId, int slotIndex,
                                   int itemId, int count, int flags,
                                   int auxValue, int extraRef) {
        if (NativeLoader.isNotInitialized()) return false;
        try {
            int result = CrustNative.crust_setContainerSlot(
                worldId, pageId, (byte) slotIndex,
                (short) itemId, (byte) count, (byte) flags,
                auxValue, extraRef);
            return result != 0;
        } catch (Throwable e) {
            LOGGER.error("[Crust] setContainerSlot failed: {}", e.getMessage());
            return false;
        }
    }
    
    /**
     * 槽位数据结构
     */
    public record SlotData(int itemId, int count, int flags, int auxValue, int extraRef) {
        public boolean isEmpty() {
            return itemId == 0;
        }
    }
    
    /**
     * 获取槽位数据
     * 
     * @param worldId 世界 ID
     * @param pageId 容器页 ID
     * @param slotIndex 槽位索引
     * @return 槽位数据，失败返回 null
     */
    public static SlotData getSlot(int worldId, int pageId, int slotIndex) {
        if (NativeLoader.isNotInitialized()) return null;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outItemId = arena.allocate(ValueLayout.JAVA_SHORT);
            MemorySegment outCount = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outFlags = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment outAuxValue = arena.allocate(ValueLayout.JAVA_INT);
            MemorySegment outExtraRef = arena.allocate(ValueLayout.JAVA_INT);
            
            int result = CrustNative.crust_getContainerSlot(
                worldId, pageId, (byte) slotIndex,
                outItemId, outCount, outFlags, outAuxValue, outExtraRef);
            
            if (result == 0) return null;
            
            return new SlotData(
                Short.toUnsignedInt(outItemId.get(ValueLayout.JAVA_SHORT, 0)),
                Byte.toUnsignedInt(outCount.get(ValueLayout.JAVA_BYTE, 0)),
                Byte.toUnsignedInt(outFlags.get(ValueLayout.JAVA_BYTE, 0)),
                outAuxValue.get(ValueLayout.JAVA_INT, 0),
                outExtraRef.get(ValueLayout.JAVA_INT, 0)
            );
        } catch (Throwable e) {
            LOGGER.error("[Crust] getContainerSlot failed: {}", e.getMessage());
            return null;
        }
    }
    
    /**
     * 清空单个槽位
     * @param worldId 世界 ID
     */
    public static void clearSlot(int worldId, int pageId, int slotIndex) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_clearContainerSlot(worldId, pageId, (byte) slotIndex);
        } catch (Throwable e) {
            LOGGER.error("[Crust] clearContainerSlot failed: {}", e.getMessage());
        }
    }
    
    /**
     * 清空整个容器
     * @param worldId 世界 ID
     */
    public static void clearAll(int worldId, int pageId) {
        if (NativeLoader.isNotInitialized()) return;
        try {
            CrustNative.crust_clearContainer(worldId, pageId);
        } catch (Throwable e) {
            LOGGER.error("[Crust] clearContainer failed: {}", e.getMessage());
        }
    }
    
    /**
     * 获取槽位原始内存指针 (高性能场景)
     * 
     * @param worldId 世界 ID
     * @param pageId 容器页 ID
     * @return MemorySegment，失败返回 null
     */
    public static MemorySegment getSlotsPtr(int worldId, int pageId) {
        if (NativeLoader.isNotInitialized()) return null;
        try (Arena arena = Arena.ofConfined()) {
            MemorySegment outSlotCount = arena.allocate(ValueLayout.JAVA_BYTE);
            MemorySegment ptr = CrustNative.crust_getContainerSlotsPtr(worldId, pageId, outSlotCount);
            if (ptr.address() == 0) return null;
            int slotCount = Byte.toUnsignedInt(outSlotCount.get(ValueLayout.JAVA_BYTE, 0));
            // SlotData 是 16 字节
            return ptr.reinterpret((long) slotCount * 16);
        } catch (Throwable e) {
            LOGGER.error("[Crust] getContainerSlotsPtr failed: {}", e.getMessage());
            return null;
        }
    }
    
    // ========================================================================
    // ItemAux 类型注册
    // ========================================================================
    
    /**
     * 注册物品 aux_type 映射表到 C++
     * 
     * 注意: C++ API 尚未实现，暂时只在 Java 侧缓存
     * 
     * @param data 数组格式: [item_id, aux_type, item_id, aux_type, ...]
     */
    public static void registerItemAuxTypes(int[] data) {
        // TODO: 当 C++ API 实现后取消注释
        // if (NativeLoader.isNotInitialized()) return;
        // if (data == null || data.length == 0) return;
        // 
        // try (Arena arena = Arena.ofConfined()) {
        //     MemorySegment segment = arena.allocate(ValueLayout.JAVA_INT, data.length);
        //     for (int i = 0; i < data.length; i++) {
        //         segment.setAtIndex(ValueLayout.JAVA_INT, i, data[i]);
        //     }
        //     CrustNative.crust_registerItemAuxTypes(segment, data.length / 2);
        //     LOGGER.debug("[Crust] Registered {} item aux types to C++", data.length / 2);
        // } catch (Throwable e) {
        //     LOGGER.error("[Crust] registerItemAuxTypes failed: {}", e.getMessage());
        // }
        
        // 暂时只记录日志
        LOGGER.debug("[Crust] ItemAux types ready: {} entries (C++ registration pending)", data.length / 2);
    }
    
    /**
     * 从 C++ 获取物品的 aux_type
     * 
     * 注意: C++ API 尚未实现，暂时使用 Java 侧缓存
     * 
     * @param itemId 物品 ID
     * @return aux_type 代码
     */
    public static int getItemAuxType(int itemId) {
        // TODO: 当 C++ API 实现后使用
        // if (NativeLoader.isNotInitialized()) return 0;
        // try {
        //     return CrustNative.crust_getItemAuxType((short) itemId);
        // } catch (Throwable e) {
        //     LOGGER.error("[Crust] getItemAuxType failed: {}", e.getMessage());
        //     return 0;
        // }
        
        // 暂时返回 0，使用 Java 侧 ItemAuxRegistry 查询
        return 0;
    }
}
