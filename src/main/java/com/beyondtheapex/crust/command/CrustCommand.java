package com.beyondtheapex.crust.command;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import com.mojang.brigadier.CommandDispatcher;
import com.mojang.brigadier.context.CommandContext;
import net.minecraft.commands.CommandSourceStack;
import net.minecraft.commands.Commands;
import net.minecraft.network.chat.Component;
import net.minecraft.server.level.ServerPlayer;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.RegisterCommandsEvent;
import net.neoforged.neoforge.event.tick.ServerTickEvent;

import java.util.HashSet;
import java.util.Set;
import java.util.UUID;

/**
 * Crust 命令 - 简化版
 * 
 * /crust          - 查看简要状态
 * /crust status   - 查看详细状态
 * /crust stats    - 查看内存统计
 * /crust watcher  - 切换实时统计监控（Action Bar）
 */
@EventBusSubscriber(modid = Crust.MODID)
public class CrustCommand {
    
    // 正在监控的玩家 UUID 集合
    private static final Set<UUID> watchingPlayers = new HashSet<>();
    
    @SubscribeEvent
    public static void onRegisterCommands(RegisterCommandsEvent event) {
        CommandDispatcher<CommandSourceStack> dispatcher = event.getDispatcher();
        
        dispatcher.register(
            Commands.literal("crust")
                .executes(CrustCommand::briefStatus)
                .then(Commands.literal("status")
                    .executes(CrustCommand::status))
                .then(Commands.literal("stats")
                    .executes(CrustCommand::memStats))
                .then(Commands.literal("watcher")
                    .executes(CrustCommand::toggleWatcher))
        );
        
        Crust.LOGGER.info("[Crust] Commands registered");
    }
    
    /**
     * 服务器 Tick 事件 - 每秒更新一次监控显示
     */
    @SubscribeEvent
    public static void onServerTick(ServerTickEvent.Post event) {
        // 每 20 tick (1秒) 更新一次
        if (event.getServer().getTickCount() % 20 != 0) return;
        if (watchingPlayers.isEmpty()) return;
        if (!CrustNative.isInitialized()) return;
        
        // 获取统计快照
        CrustNative.CrustStats stats = CrustNative.getStats();
        
        // 格式化统计信息
        String message = String.format(
            "§6Crust §7| §fMem: %.1fMB §7| §fSec: %d §7(I:%d) §7| §fCoW: %d §7| §fInf: %d Def: %d",
            stats.memoryTotal / (1024.0 * 1024.0),
            stats.sectionsTotal,
            stats.sectionsInflated,
            stats.cowTriggers,
            stats.totalInflates,
            stats.totalDeflates
        );
        
        // 发送给所有监控中的玩家
        for (UUID uuid : new HashSet<>(watchingPlayers)) {
            ServerPlayer player = event.getServer().getPlayerList().getPlayer(uuid);
            if (player != null) {
                player.displayClientMessage(Component.literal(message), true);
            } else {
                // 玩家已离线，移除
                watchingPlayers.remove(uuid);
            }
        }
    }
    
    /**
     * /crust - 简要状态
     */
    private static int briefStatus(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        boolean nativeOk = CrustNative.isInitialized();
        boolean managerOk = CrustWorldManager.isEnabled();
        int worldCount = CrustWorldManager.getRegisteredWorldCount();
        
        String status = (nativeOk && managerOk) ? "§a运行中" : "§c未就绪";
        source.sendSystemMessage(Component.literal(
            String.format("§6[Crust] %s §7| 世界: %d | 版本: %s", 
                status, worldCount, CrustNative.getVersionString())
        ));
        
        return 1;
    }
    
    /**
     * /crust status - 详细状态
     */
    private static int status(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        source.sendSystemMessage(Component.literal("§6===== Crust 状态 ====="));
        source.sendSystemMessage(Component.literal(
            "§7原生库: " + (CrustNative.isInitialized() ? "§a已加载" : "§c未加载")
        ));
        source.sendSystemMessage(Component.literal(
            "§7世界管理: " + (CrustWorldManager.isEnabled() ? "§a已启用" : "§c未启用")
        ));
        source.sendSystemMessage(Component.literal(
            "§7注册世界数: §f" + CrustWorldManager.getRegisteredWorldCount()
        ));
        
        if (CrustNative.isInitialized()) {
            source.sendSystemMessage(Component.literal(
                "§7原生库版本: §f" + CrustNative.getVersionString()
            ));
            
            // 当前世界的 Section 数
            if (source.getLevel() != null) {
                int worldId = CrustWorldManager.getWorldId(source.getLevel());
                if (worldId >= 0) {
                    int sectionCount = CrustNative.getSectionCount(worldId);
                    source.sendSystemMessage(Component.literal(
                        "§7当前世界 Section 数: §f" + sectionCount
                    ));
                }
            }
        }
        
        return 1;
    }
    
    /**
     * /crust stats - 内存统计
     */
    private static int memStats(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!CrustNative.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        // 获取完整统计快照
        CrustNative.CrustStats stats = CrustNative.getStats();
        
        source.sendSystemMessage(Component.literal("§6===== Crust 内存统计 ====="));
        
        // 内存使用
        source.sendSystemMessage(Component.literal(
            String.format("§7总内存: §f%.2f MB §7(句柄: %.2f KB, 数据: %.2f MB)",
                stats.memoryTotal / (1024.0 * 1024.0),
                stats.memoryHandles / 1024.0,
                stats.memorySectionData / (1024.0 * 1024.0))
        ));
        
        // Section 状态分布
        source.sendSystemMessage(Component.literal(
            String.format("§7Section 总数: §f%d §7(EMPTY=%d, UNIFORM=%d, LOD=%d, INFLATED=%d)",
                stats.sectionsTotal, stats.sectionsEmpty, stats.sectionsUniform,
                stats.sectionsLodOnly, stats.sectionsInflated)
        ));
        
        // SectionData 分配
        source.sendSystemMessage(Component.literal(
            String.format("§7SectionData: §f%d §7个 (累计分配=%d, 释放=%d)",
                stats.sectionDataAllocated, stats.sectionDataCumulative, stats.sectionDataReleased)
        ));
        
        // 操作统计
        source.sendSystemMessage(Component.literal(
            String.format("§7操作统计: §fInflate=%d, Deflate=%d, CoW=%d",
                stats.totalInflates, stats.totalDeflates, stats.cowTriggers)
        ));
        
        // 当前世界
        if (stats.worldCount > 0) {
            source.sendSystemMessage(Component.literal(
                String.format("§7活动世界: §f%d 个", stats.worldCount)
            ));
        }
        
        return 1;
    }
    
    /**
     * /crust watcher - 切换实时监控
     */
    private static int toggleWatcher(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!CrustNative.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        if (source.getEntity() instanceof ServerPlayer player) {
            UUID uuid = player.getUUID();
            if (watchingPlayers.contains(uuid)) {
                watchingPlayers.remove(uuid);
                source.sendSystemMessage(Component.literal("§6[Crust] §7实时监控 §c已关闭"));
            } else {
                watchingPlayers.add(uuid);
                source.sendSystemMessage(Component.literal("§6[Crust] §7实时监控 §a已开启 §7(每秒更新)"));
            }
        } else {
            source.sendSystemMessage(Component.literal("§c[Crust] 该命令只能由玩家执行"));
            return 0;
        }
        
        return 1;
    }
}
