package com.beyondtheapex.crust.mc.scheduler;

import com.ishland.flowsched.scheduler.ItemHolder;
import net.minecraft.core.SectionPos;

/**
 * Section 持有者
 * 
 * 类似 C2ME 的 NewChunkHolderVanillaInterface，但针对 Section。
 * 用于保存每个 Section 的额外用户数据。
 */
public class SectionHolder {
    
    private final TheSectionSystem sectionSystem;
    private final ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder;
    private final SectionPos pos;
    
    public SectionHolder(
            TheSectionSystem sectionSystem,
            ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> holder,
            SectionPos pos) {
        this.sectionSystem = sectionSystem;
        this.holder = holder;
        this.pos = pos;
    }
    
    /**
     * 获取调度系统
     */
    public TheSectionSystem getSectionSystem() {
        return sectionSystem;
    }
    
    /**
     * 获取内部持有者
     */
    public ItemHolder<SectionPos, SectionState, SectionGenContext, SectionHolder> getHolder() {
        return holder;
    }
    
    /**
     * 获取 Section 位置
     */
    public SectionPos getPos() {
        return pos;
    }
    
    /**
     * 获取当前状态
     */
    public SectionState getState() {
        return holder.getItem().get();
    }
    
    /**
     * 获取当前生成状态
     */
    public SectionGenerationStatus getStatus() {
        SectionState state = getState();
        return state != null ? state.reachedStatus() : null;
    }
}
