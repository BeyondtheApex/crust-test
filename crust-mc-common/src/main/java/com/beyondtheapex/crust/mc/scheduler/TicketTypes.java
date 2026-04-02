package com.beyondtheapex.crust.mc.scheduler;

import com.ishland.flowsched.scheduler.ItemTicket;

/**
 * Ticket 类型定义
 * 
 * 用于 FlowSched 的票据系统，控制 Section 的生命周期。
 * 使用 FlowSched 的 ItemTicket.TicketType 作为类型。
 */
public final class TicketTypes {
    
    /**
     * 加载票据
     * 用于 Holder 初始化时的加载请求
     */
    public static final ItemTicket.TicketType LOAD = new ItemTicket.TicketType("crust:load");
    
    /**
     * 生成请求票据
     * 用于请求将 Section 推进到某个状态
     */
    public static final ItemTicket.TicketType GENERATION = new ItemTicket.TicketType("crust:generation");
    
    /**
     * 玩家加载票据
     * 用于玩家视距范围内的 Section
     */
    public static final ItemTicket.TicketType PLAYER = new ItemTicket.TicketType("crust:player");
    
    /**
     * 强制加载票据
     * 用于强制保持 Section 加载
     */
    public static final ItemTicket.TicketType FORCED = new ItemTicket.TicketType("crust:forced");
    
    /**
     * 传送门票据
     * 用于传送门触发的加载
     */
    public static final ItemTicket.TicketType PORTAL = new ItemTicket.TicketType("crust:portal");
    
    /**
     * 实体票据
     * 用于实体跨 Section 移动时的加载
     */
    public static final ItemTicket.TicketType ENTITY = new ItemTicket.TicketType("crust:entity");
    
    private TicketTypes() {}
}
