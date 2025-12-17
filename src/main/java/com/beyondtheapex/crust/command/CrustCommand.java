package com.beyondtheapex.crust.command;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import com.mojang.brigadier.CommandDispatcher;
import com.mojang.brigadier.context.CommandContext;
import net.minecraft.commands.CommandSourceStack;
import net.minecraft.commands.Commands;
import net.minecraft.network.chat.Component;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.RegisterCommandsEvent;

/**
 * Crust 命令 - 简化版
 * 
 * /crust          - 查看简要状态
 * /crust status   - 查看详细状态
 * /crust stats    - 查看内存统计
 */
@EventBusSubscriber(modid = Crust.MODID)
public class CrustCommand {
    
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
        );
        
        Crust.LOGGER.info("[Crust] Commands registered");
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
        
        long memoryUsage = CrustNative.getMemoryUsage();
        long totalAllocated = CrustNative.getTotalSectionsAllocated();
        
        source.sendSystemMessage(Component.literal("§6===== Crust 内存统计 ====="));
        source.sendSystemMessage(Component.literal(
            String.format("§7内存占用: §f%.2f MB", memoryUsage / (1024.0 * 1024.0))
        ));
        source.sendSystemMessage(Component.literal(
            "§7已分配 Section: §f" + totalAllocated
        ));
        
        return 1;
    }
}
