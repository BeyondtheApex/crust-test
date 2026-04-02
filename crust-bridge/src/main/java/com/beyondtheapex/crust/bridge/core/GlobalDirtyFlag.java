package com.beyondtheapex.crust.bridge.core;

import java.util.concurrent.atomic.AtomicBoolean;

/**
 * 全局脏标志管理
 * 
 * <p>简化版的 unsaved 系统：使用一个全局 boolean 代替遍历所有 Chunk。
 * C++ 端维护精确的脏 Section 列表，Java 端只需知道"是否需要保存"。</p>
 * 
 * <h2>设计理念</h2>
 * <ul>
 *   <li>Java 端只维护一个全局 AtomicBoolean</li>
 *   <li>任何 Chunk 的 setUnsaved(true) 都设置此标志</li>
 *   <li>保存时调用 C++ 的 crust_saveDirtySections()</li>
 *   <li>C++ 端使用 GlobalDirtyTracker 精确追踪脏 Section</li>
 * </ul>
 */
public final class GlobalDirtyFlag {
    
    /** 全局脏标志 - 只要有任何修改就设为 true */
    private static final AtomicBoolean dirty = new AtomicBoolean(false);
    
    private GlobalDirtyFlag() {}
    
    /**
     * 标记为脏（有数据需要保存）
     * 
     * <p>由 ChunkAccess.setUnsaved(true) 触发</p>
     */
    public static void markDirty() {
        dirty.set(true);
    }
    
    /**
     * 检查并消费脏标志
     * 
     * <p>原子性地检查是否脏并清除标志。
     * 如果返回 true，调用方应该触发保存。</p>
     * 
     * @return true 如果之前是脏的
     */
    public static boolean checkAndClear() {
        return dirty.getAndSet(false);
    }
    
    /**
     * 仅检查是否脏（不清除）
     * 
     * @return true 如果有数据需要保存
     */
    public static boolean isDirty() {
        return dirty.get();
    }
    
    /**
     * 强制清除脏标志
     * 
     * <p>保存完成后调用。注意：如果保存期间有新的修改，
     * 那些修改会重新设置脏标志，这里的清除不会影响它们。</p>
     */
    public static void clear() {
        dirty.set(false);
    }
    
    /**
     * 重置（用于世界卸载）
     */
    public static void reset() {
        dirty.set(false);
    }
}
