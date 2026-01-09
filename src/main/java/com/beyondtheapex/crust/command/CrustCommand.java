package com.beyondtheapex.crust.command;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.CrustWorldManager;
import com.beyondtheapex.crust.native_bridge.NativeLoader;
import com.beyondtheapex.crust.native_bridge.CrustStats;
import com.beyondtheapex.crust.native_bridge.CrustSection;
import com.beyondtheapex.crust.native_bridge.CrustMemory;
import com.beyondtheapex.crust.native_bridge.DensityIRValidator;
import com.beyondtheapex.crust.api.ICrustSection;
import com.mojang.brigadier.CommandDispatcher;
import com.mojang.brigadier.arguments.StringArgumentType;
import com.mojang.brigadier.context.CommandContext;
import net.minecraft.commands.CommandSourceStack;
import net.minecraft.commands.Commands;
import net.minecraft.core.BlockPos;
import net.minecraft.core.SectionPos;
import net.minecraft.network.chat.Component;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunk;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.neoforged.bus.api.SubscribeEvent;
import net.neoforged.fml.common.EventBusSubscriber;
import net.neoforged.neoforge.event.RegisterCommandsEvent;
import net.neoforged.neoforge.event.tick.ServerTickEvent;

import java.lang.foreign.MemorySegment;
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
 * /crust checklight - 检查当前 Section 的 C++ 光照数据
 * /crust checkblock - 检查玩家脚下方块的 C++ 数据 vs 服务端 API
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
                .then(Commands.literal("checklight")
                    .executes(CrustCommand::checkLight))
                .then(Commands.literal("checkblock")
                    .executes(CrustCommand::checkBlock))
                .then(Commands.literal("dump")
                    .executes(CrustCommand::dumpStatus)
                    .then(Commands.literal("pos1")
                        .executes(CrustCommand::dumpPos1))
                    .then(Commands.literal("pos2")
                        .executes(CrustCommand::dumpPos2))
                    .then(Commands.literal("save")
                        .executes(ctx -> dumpSave(ctx, null))
                        .then(Commands.argument("name", StringArgumentType.word())
                            .executes(ctx -> dumpSave(ctx, StringArgumentType.getString(ctx, "name")))))
                    .then(Commands.literal("registry")
                        .executes(ctx -> dumpRegistry(ctx, null))
                        .then(Commands.argument("name", StringArgumentType.word())
                            .executes(ctx -> dumpRegistry(ctx, StringArgumentType.getString(ctx, "name")))))
                    .then(Commands.literal("clear")
                        .executes(CrustCommand::dumpClear)))
                .then(Commands.literal("validateir")
                    .executes(CrustCommand::validateIR))
                .then(Commands.literal("validatebeard")
                    .executes(CrustCommand::validateBeardifier))
                .then(Commands.literal("validatebiome")
                    .executes(CrustCommand::validateBiome))
                .then(Commands.literal("exportir")
                    .executes(CrustCommand::exportIR))
                .then(Commands.literal("exportbiome")
                    .executes(CrustCommand::exportBiome))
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
        if (!NativeLoader.isInitialized()) return;
        
        // 获取统计快照
        CrustStats.Snapshot stats = CrustStats.getStats();
        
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
        
        boolean nativeOk = NativeLoader.isInitialized();
        boolean managerOk = CrustWorldManager.isEnabled();
        int worldCount = CrustWorldManager.getRegisteredWorldCount();
        
        String status = (nativeOk && managerOk) ? "§a运行中" : "§c未就绪";
        source.sendSystemMessage(Component.literal(
            String.format("§6[Crust] %s §7| 世界: %d | 版本: %s", 
                status, worldCount, CrustStats.getVersionString())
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
            "§7原生库: " + (NativeLoader.isInitialized() ? "§a已加载" : "§c未加载")
        ));
        source.sendSystemMessage(Component.literal(
            "§7世界管理: " + (CrustWorldManager.isEnabled() ? "§a已启用" : "§c未启用")
        ));
        source.sendSystemMessage(Component.literal(
            "§7注册世界数: §f" + CrustWorldManager.getRegisteredWorldCount()
        ));
        
        if (NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal(
                "§7原生库版本: §f" + CrustStats.getVersionString()
            ));
            
            // 当前世界的 Section 数
            if (source.getLevel() != null) {
                int worldId = CrustWorldManager.getWorldId(source.getLevel());
                if (worldId >= 0) {
                    int sectionCount = CrustSection.getSectionCount(worldId);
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
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        // 获取完整统计快照
        CrustStats.Snapshot stats = CrustStats.getStats();
        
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
        
        if (!NativeLoader.isInitialized()) {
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
    
    /**
     * /crust checklight - 调试光照数据
     * 直接从 C++ 内存读取当前玩家所在 Section 的光照数据，绕过客户端
     */
    private static int checkLight(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c[Crust] 该命令只能由玩家执行"));
            return 0;
        }
        
        // 获取世界ID
        int worldId = CrustWorldManager.getWorldId(player.level());
        if (worldId < 0) {
            source.sendSystemMessage(Component.literal("§c[Crust] 当前世界未注册"));
            return 0;
        }
        
        // 获取玩家位置
        BlockPos pos = player.blockPosition();
        int sx = SectionPos.blockToSectionCoord(pos.getX());
        int sy = SectionPos.blockToSectionCoord(pos.getY());
        int sz = SectionPos.blockToSectionCoord(pos.getZ());
        
        source.sendSystemMessage(Component.literal(
            String.format("§6===== 光照数据调试 (World=%d) =====", worldId)
        ));
        source.sendSystemMessage(Component.literal(
            String.format("§7玩家位置: §f(%d, %d, %d)", pos.getX(), pos.getY(), pos.getZ())
        ));
        source.sendSystemMessage(Component.literal(
            String.format("§7Section: §f(%d, %d, %d)", sx, sy, sz)
        ));
        
        // 直接从 C++ 读取光照指针
        MemorySegment blockLightPtr = CrustSection.getSectionBlockLightPtr(worldId, sx, sy, sz);
        MemorySegment skyLightPtr = CrustSection.getSectionSkyLightPtr(worldId, sx, sy, sz);
        
        boolean hasBlockLight = blockLightPtr != null && blockLightPtr.address() != 0L;
        boolean hasSkyLight = skyLightPtr != null && skyLightPtr.address() != 0L;
        
        source.sendSystemMessage(Component.literal(
            String.format("§7方块光数据: %s §7(ptr=%s)", 
                hasBlockLight ? "§a存在" : "§c不存在",
                hasBlockLight ? String.format("0x%X", blockLightPtr.address()) : "null")
        ));
        source.sendSystemMessage(Component.literal(
            String.format("§7天空光数据: %s §7(ptr=%s)", 
                hasSkyLight ? "§a存在" : "§c不存在",
                hasSkyLight ? String.format("0x%X", skyLightPtr.address()) : "null")
        ));
        
        // 读取玩家脚下位置的光照值
        int localX = pos.getX() & 15;
        int localY = pos.getY() & 15;
        int localZ = pos.getZ() & 15;
        int lightIndex = (localY * 16 * 16 + localZ * 16 + localX) / 2;
        
        if (hasBlockLight) {
            byte packed = blockLightPtr.get(java.lang.foreign.ValueLayout.JAVA_BYTE, lightIndex);
            int light1 = packed & 0xF;
            int light2 = (packed >> 4) & 0xF;
            source.sendSystemMessage(Component.literal(
                String.format("§7玩家位置方块光: §f%d §7(index=%d, packed=0x%02X, [%d,%d])",
                    (localX & 1) == 0 ? light1 : light2, lightIndex, packed & 0xFF, light1, light2)
            ));
        }
        
        if (hasSkyLight) {
            byte packed = skyLightPtr.get(java.lang.foreign.ValueLayout.JAVA_BYTE, lightIndex);
            int light1 = packed & 0xF;
            int light2 = (packed >> 4) & 0xF;
            source.sendSystemMessage(Component.literal(
                String.format("§7玩家位置天空光: §f%d §7(index=%d, packed=0x%02X, [%d,%d])",
                    (localX & 1) == 0 ? light1 : light2, lightIndex, packed & 0xFF, light1, light2)
            ));
        }
        
        // 统计非零光照方块数量
        if (hasBlockLight) {
            int nonZeroCount = 0;
            int lightSourceCount = 0;  // 光源数量 (level=14)
            
            for (int i = 0; i < 2048; i++) {
                byte packed = blockLightPtr.get(java.lang.foreign.ValueLayout.JAVA_BYTE, i);
                if (packed != 0) {
                    nonZeroCount++;
                    // 检查是否有光源 (level=14)
                    int low = packed & 0xF;
                    int high = (packed >> 4) & 0xF;
                    if (low == 14) lightSourceCount++;
                    if (high == 14) lightSourceCount++;
                }
            }
            source.sendSystemMessage(Component.literal(
                String.format("§7Section 方块光统计: §f%d§7/2048 bytes 非零, §f%d §7个光源(lv14)", 
                    nonZeroCount, lightSourceCount)
            ));
        }
        
        source.sendSystemMessage(Component.literal(
            "§7提示: 此数据直接从 C++ 内存读取，绕过客户端渲染"
        ));
        
        return 1;
    }
    
    /**
     * /crust checkblock - 调试方块数据
     * 直接从 C++ 内存读取当前玩家脚下位置的方块数据
     * 对比 C++ 内存、Java Section、和服务端 getBlockState() 的结果
     */
    private static int checkBlock(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c[Crust] 该命令只能由玩家执行"));
            return 0;
        }
        
        // 获取世界ID
        ServerLevel serverLevel = player.serverLevel();
        int worldId = CrustWorldManager.getWorldId(serverLevel);
        if (worldId < 0) {
            source.sendSystemMessage(Component.literal("§c[Crust] 当前世界未注册"));
            return 0;
        }
        
        // 获取玩家脚下位置
        BlockPos pos = player.blockPosition().below();
        int chunkX = SectionPos.blockToSectionCoord(pos.getX());
        int sy = SectionPos.blockToSectionCoord(pos.getY());
        int chunkZ = SectionPos.blockToSectionCoord(pos.getZ());
        
        int localX = pos.getX() & 15;
        int localY = pos.getY() & 15;
        int localZ = pos.getZ() & 15;
        
        source.sendSystemMessage(Component.literal(
            String.format("§6===== 方块数据调试 (World=%d) =====", worldId)
        ));
        source.sendSystemMessage(Component.literal(
            String.format("§7玩家脚下位置: §f(%d, %d, %d)", pos.getX(), pos.getY(), pos.getZ())
        ));
        source.sendSystemMessage(Component.literal(
            String.format("§7Section: §f(%d, %d, %d) §7Local: §f(%d, %d, %d)", 
                chunkX, sy, chunkZ, localX, localY, localZ)
        ));
        
        // 1. 从服务端 API 获取方块状态 (通过 Mixin 拦截)
        BlockState serverApiState = serverLevel.getBlockState(pos);
        int serverApiId = Block.getId(serverApiState);
        source.sendSystemMessage(Component.literal(
            String.format("§7[1] 服务端 API: §f%s §7(id=%d)", 
                serverApiState.getBlock().getDescriptionId(), serverApiId)
        ));
        
        // 2. 直接从 C++ Section 内存读取
        MemorySegment sectionData = CrustSection.getSectionData(worldId, chunkX, sy, chunkZ);
        if (sectionData != null && sectionData.address() != 0L) {
            int cppBlockId = CrustMemory.readBlockId(sectionData, localX, localY, localZ);
            BlockState cppState = Block.stateById(cppBlockId);
            source.sendSystemMessage(Component.literal(
                String.format("§7[2] C++ 内存: §f%s §7(id=%d, ptr=0x%X)", 
                    cppState.getBlock().getDescriptionId(), cppBlockId, sectionData.address())
            ));
            
            // 对比是否一致
            if (cppBlockId != serverApiId) {
                source.sendSystemMessage(Component.literal(
                    "§c[警告] C++ 内存与服务端 API 不一致!"
                ));
            } else {
                source.sendSystemMessage(Component.literal(
                    "§a[OK] C++ 内存与服务端 API 一致"
                ));
            }
        } else {
            source.sendSystemMessage(Component.literal(
                "§c[2] C++ 内存: §4不可用 §7(Section 未加载或未初始化)"
            ));
        }
        
        // 3. 获取 Section 绑定状态
        LevelChunk chunk = serverLevel.getChunk(chunkX, chunkZ);
        int sectionIndex = serverLevel.getSectionIndexFromSectionY(sy);
        if (sectionIndex >= 0 && sectionIndex < chunk.getSections().length) {
            LevelChunkSection section = chunk.getSections()[sectionIndex];
            if (section instanceof ICrustSection crustSection) {
                boolean bound = crustSection.ba_crust$isBound();
                source.sendSystemMessage(Component.literal(
                    String.format("§7[3] Section 绑定状态: %s", 
                        bound ? "§a已绑定" : "§c未绑定")
                ));
            } else {
                source.sendSystemMessage(Component.literal(
                    "§c[3] Section 不是 ICrustSection"
                ));
            }
        } else {
            source.sendSystemMessage(Component.literal(
                "§c[3] Section 索引无效"
            ));
        }
        
        // 4. Section 句柄信息
        int handle = CrustSection.getSectionHandle(worldId, chunkX, sy, chunkZ);
        boolean handleValid = handle >= 0 && CrustSection.isHandleValid(handle);
        source.sendSystemMessage(Component.literal(
            String.format("§7[4] C++ Handle: §f%d §7(%s)", 
                handle, handleValid ? "§a有效" : "§c无效")
        ));
        
        // 5. 计数器检查 - 关键！
        short cppNonEmpty = CrustSection.getSectionNonEmptyCount(worldId, chunkX, sy, chunkZ);
        short cppTicking = CrustSection.getSectionTickingCount(worldId, chunkX, sy, chunkZ);
        short cppFluid = CrustSection.getSectionFluidCount(worldId, chunkX, sy, chunkZ);
        source.sendSystemMessage(Component.literal(
            String.format("§7[5] C++ 计数器: §fnonEmpty=%d §7ticking=%d fluid=%d", 
                cppNonEmpty, cppTicking, cppFluid)
        ));
        
        // 6. Java Section 的 hasOnlyAir 状态
        if (sectionIndex >= 0 && sectionIndex < chunk.getSections().length) {
            LevelChunkSection section = chunk.getSections()[sectionIndex];
            boolean hasOnlyAir = section.hasOnlyAir();
            source.sendSystemMessage(Component.literal(
                String.format("§7[6] Java hasOnlyAir(): %s", 
                    hasOnlyAir ? "§ctrue (阻止放置!)" : "§afalse")
            ));
            
            // 如果 C++ 显示全是空气但 hasOnlyAir 返回 false，说明计数器不一致
            // 如果 C++ 计数器是 0 但 hasOnlyAir 返回 false，说明 Java 计数器没同步
            if (cppNonEmpty == 0 && !hasOnlyAir) {
                source.sendSystemMessage(Component.literal(
                    "§e[提示] C++ nonEmpty=0 但 hasOnlyAir()=false，可能是计数器同步问题"
                ));
            }
            if (cppNonEmpty > 0 && hasOnlyAir) {
                source.sendSystemMessage(Component.literal(
                    "§c[警告] C++ nonEmpty>0 但 hasOnlyAir()=true! 计数器未同步!"
                ));
            }
        }
        
        return 1;
    }
    
    // ========================================================================
    // /crust dump 子命令 - 区域转储功能
    // ========================================================================
    
    /**
     * /crust dump - 显示选区状态
     */
    private static int dumpStatus(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c该命令只能由玩家执行"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal(RegionDumper.getStatus(player)));
        return 1;
    }
    
    /**
     * /crust dump pos1 - 标记第一个点
     */
    private static int dumpPos1(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c该命令只能由玩家执行"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal(RegionDumper.setPos1(player)));
        return 1;
    }
    
    /**
     * /crust dump pos2 - 标记第二个点
     */
    private static int dumpPos2(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c该命令只能由玩家执行"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal(RegionDumper.setPos2(player)));
        return 1;
    }
    
    /**
     * /crust dump save [name] - 保存选区
     */
    private static int dumpSave(CommandContext<CommandSourceStack> context, String name) {
        CommandSourceStack source = context.getSource();
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c该命令只能由玩家执行"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§7正在导出区域..."));
        
        // 异步执行导出（避免卡顿）
        String result = RegionDumper.saveRegion(player, name);
        source.sendSystemMessage(Component.literal(result));
        
        return 1;
    }
    
    /**
     * /crust dump clear - 清除选区
     */
    private static int dumpClear(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c该命令只能由玩家执行"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal(RegionDumper.clearSelection(player)));
        return 1;
    }
    
    /**
     * /crust dump registry [name] - 导出方块注册表
     */
    private static int dumpRegistry(CommandContext<CommandSourceStack> context, String name) {
        CommandSourceStack source = context.getSource();
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§7正在导出方块注册表..."));
        
        String result = RegionDumper.saveBlockRegistry(name);
        source.sendSystemMessage(Component.literal(result));
        
        return 1;
    }
    
    /**
     * /crust validateir - 验证 DensityIR 与原版行为一致性
     */
    private static int validateIR(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始验证 DensityIR..."));
        
        try {
            com.beyondtheapex.crust.native_bridge.DensityIRValidator validator = 
                new com.beyondtheapex.crust.native_bridge.DensityIRValidator();
            
            // 如果有服务器实例，运行完整测试（包括全面的 NoiseRouter 测试）
            if (source.getServer() != null) {
                source.sendSystemMessage(Component.literal("§e[Crust] 运行完整测试（包括全面 NoiseRouter 验证）..."));
                boolean allPassed = validator.runAllTestsWithServer(source.getServer());
                
                // 显示全面测试结果
                var results = validator.getComprehensiveResults();
                if (!results.isEmpty()) {
                    int passedFuncs = (int) results.stream().filter(r -> r.passed).count();
                    source.sendSystemMessage(Component.literal(
                        String.format("§7[Crust] 全面测试: %d/%d 函数通过", passedFuncs, results.size())));
                }
                
                if (allPassed) {
                    source.sendSystemMessage(Component.literal("§a[Crust] 所有 IR 验证测试通过！"));
                } else {
                    source.sendSystemMessage(Component.literal("§c[Crust] 部分 IR 验证测试失败，请查看日志"));
                }
                
                return allPassed ? 1 : 0;
            } else {
                // 仅运行基础测试
                boolean allPassed = validator.runAllTests();
                
                if (allPassed) {
                    source.sendSystemMessage(Component.literal("§a[Crust] 基础 IR 验证测试通过！"));
                } else {
                    source.sendSystemMessage(Component.literal("§c[Crust] 部分 IR 验证测试失败，请查看日志"));
                }
                
                return allPassed ? 1 : 0;
            }
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] IR 验证出错: " + e.getMessage()));
            Crust.LOGGER.error("IR validation error", e);
            return 0;
        }
    }
    
    /**
     * /crust validatebeard - 验证 Beardifier 可与纯噪声分离计算
     * 
     * 核心验证: pure_noise + beardifier == combined
     * 成功则证明 GPU 计算纯噪声 + CPU 计算 Beardifier 的混合方案可行
     */
    private static int validateBeardifier(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始验证 Beardifier 分离..."));
        source.sendSystemMessage(Component.literal("§7[Crust] 目的: 验证 GPU+CPU 混合方案可行性"));
        
        try {
            ServerLevel level = source.getLevel();
            if (level == null) {
                source.sendSystemMessage(Component.literal("§c[Crust] 需要在世界中执行此命令"));
                return 0;
            }
            
            com.beyondtheapex.crust.native_bridge.DensityIRValidator validator = 
                new com.beyondtheapex.crust.native_bridge.DensityIRValidator();
            
            var result = validator.validateBeardifierSeparation(level);
            
            // 显示结果
            source.sendSystemMessage(Component.literal(String.format(
                "§7[Crust] 测试区块: [%d, %d]", result.chunkPos.x, result.chunkPos.z)));
            source.sendSystemMessage(Component.literal(String.format(
                "§7[Crust] 总测试点: %d, 通过: %d", result.totalPoints, result.passedPoints)));
            source.sendSystemMessage(Component.literal(String.format(
                "§7[Crust] Beardifier 生效点: %d (max=%.4f)", 
                result.pointsWithBeardifier, result.maxBeardifierValue)));
            source.sendSystemMessage(Component.literal(String.format(
                "§7[Crust] 最大误差: %.2e", result.maxError)));
            
            if (result.pointsWithBeardifier == 0) {
                source.sendSystemMessage(Component.literal(
                    "§c[Crust] 警告: 未找到结构影响! 尝试在有村庄的区域测试"));
                return 0;
            } else if (result.passed) {
                source.sendSystemMessage(Component.literal(
                    "§a[Crust] ✓ 成功! Beardifier 分离可行, GPU+CPU 混合方案确认!"));
                return 1;
            } else {
                source.sendSystemMessage(Component.literal(
                    "§c[Crust] ✗ 失败! 分离计算不一致, 请查看日志"));
                return 0;
            }
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] 验证出错: " + e.getMessage()));
            Crust.LOGGER.error("Beardifier validation error", e);
            return 0;
        }
    }
    
    /**
     * /crust exportir - 导出 NoiseRouter IR 和测试用例到磁盘
     * 
     * 导出目录: run/crust_dumps/ir_export/
     *   - {function_name}.bin  : IR 二进制文件
     *   - {function_name}.csv  : 测试用例 (x,y,z,expected)
     *   - metadata.json        : 元数据
     */
    private static int exportIR(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (source.getServer() == null) {
            source.sendSystemMessage(Component.literal("§c[Crust] 需要服务器实例才能导出 IR"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始导出 NoiseRouter IR..."));
        source.sendSystemMessage(Component.literal("§7[Crust] 这可能需要一些时间，请稍候..."));
        
        try {
            com.beyondtheapex.crust.native_bridge.DensityIRExporter exporter = 
                new com.beyondtheapex.crust.native_bridge.DensityIRExporter();
            
            // 导出所有 NoiseRouter 函数
            int successCount = exporter.exportAll(source.getServer(), (name, message) -> {
                // 进度回调 - 可以发送消息给玩家
                source.sendSystemMessage(Component.literal("§7[Crust] " + message));
            });
            
            // 显示结果摘要
            var results = exporter.getResults();
            int totalIrBytes = results.stream().filter(r -> r.success).mapToInt(r -> r.irBytes).sum();
            int totalTestCases = results.stream().filter(r -> r.success).mapToInt(r -> r.testCases).sum();
            
            source.sendSystemMessage(Component.literal(""));
            source.sendSystemMessage(Component.literal("§6===== 导出完成 ====="));
            source.sendSystemMessage(Component.literal(
                String.format("§a成功: %d/15 个函数", successCount)));
            source.sendSystemMessage(Component.literal(
                String.format("§7IR 总大小: %.2f KB", totalIrBytes / 1024.0)));
            source.sendSystemMessage(Component.literal(
                String.format("§7测试用例总数: %d", totalTestCases)));
            source.sendSystemMessage(Component.literal(
                "§7导出目录: §fcrust_dumps/ir_export/"));
            
            // 列出失败的函数
            var failed = results.stream().filter(r -> !r.success).toList();
            if (!failed.isEmpty()) {
                source.sendSystemMessage(Component.literal("§c失败的函数:"));
                for (var r : failed) {
                    source.sendSystemMessage(Component.literal("§c  - " + r.name + ": " + r.error));
                }
            }
            
            return successCount > 0 ? 1 : 0;
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] 导出 IR 出错: " + e.getMessage()));
            Crust.LOGGER.error("IR export error", e);
            return 0;
        }
    }
    
    /**
     * /crust validatebiome - 验证 C++ IR 的 biome 气候参数采样
     * 
     * 测试 NoiseRouter 的 6 个气候函数通过 C++ IR 计算的结果
     * 与 Java 原版结果的一致性。这是验证整个 biome 选择流程的基础。
     */
    private static int validateBiome(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (source.getServer() == null) {
            source.sendSystemMessage(Component.literal("§c[Crust] 需要服务器实例才能验证 biome 采样"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始验证 Biome 气候参数采样..."));
        source.sendSystemMessage(Component.literal("§7[Crust] 测试 NoiseRouter 的 6 个气候函数: temperature, vegetation, continents, erosion, depth, ridges"));
        
        try {
            DensityIRValidator validator = new DensityIRValidator();
            DensityIRValidator.BiomeClimateValidationResult result = 
                validator.validateBiomeClimateSampling(source.getServer());
            
            // 显示结果
            source.sendSystemMessage(Component.literal(""));
            source.sendSystemMessage(Component.literal("§6===== Biome 气候参数验证结果 ====="));
            source.sendSystemMessage(Component.literal(String.format(
                "§7测试点数: %d", result.totalPoints)));
            
            // 显示每个函数的结果
            for (var entry : result.functionResults.entrySet()) {
                String name = entry.getKey();
                var funcResult = entry.getValue();
                String status = funcResult.passed ? "§a✓" : "§c✗";
                source.sendSystemMessage(Component.literal(String.format(
                    "%s %s: 最大误差 %.2e, %s",
                    status, name, funcResult.maxError,
                    funcResult.passed ? "通过" : "失败")));
            }
            
            source.sendSystemMessage(Component.literal(""));
            if (result.allPassed) {
                source.sendSystemMessage(Component.literal(
                    "§a[Crust] ✓ 全部通过! C++ IR 可以正确计算 biome 气候参数"));
                return 1;
            } else {
                source.sendSystemMessage(Component.literal(
                    "§c[Crust] ✗ 部分函数失败! 请查看日志获取详细信息"));
                return 0;
            }
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] Biome 验证出错: " + e.getMessage()));
            Crust.LOGGER.error("Biome climate validation error", e);
            return 0;
        }
    }
    
    /**
     * /crust exportbiome - 导出 BiomeSearchTree 数据和测试用例
     * 
     * 导出目录: run/crust_dumps/ir_export/
     *   - biomeSearchTree.bin : BiomeEntry 二进制数据
     *   - biomeSearchTree.csv : 测试用例 (气候参数 -> biome ID)
     *   - biomeRegistry.csv   : biome ID -> 名称映射
     */
    private static int exportBiome(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (source.getServer() == null) {
            source.sendSystemMessage(Component.literal("§c[Crust] 需要服务器实例才能导出 BiomeSearchTree"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始导出 BiomeSearchTree..."));
        
        try {
            com.beyondtheapex.crust.native_bridge.DensityIRExporter exporter = 
                new com.beyondtheapex.crust.native_bridge.DensityIRExporter();
            
            boolean success = exporter.exportBiomeSearchTree(source.getServer(), (name, message) -> {
                source.sendSystemMessage(Component.literal("§7[Crust] " + message));
            });
            
            if (success) {
                source.sendSystemMessage(Component.literal("§a[Crust] BiomeSearchTree 导出完成！"));
                source.sendSystemMessage(Component.literal("§7导出目录: §fcrust_dumps/ir_export/"));
                source.sendSystemMessage(Component.literal("§7  - biomeSearchTree.bin"));
                source.sendSystemMessage(Component.literal("§7  - biomeSearchTree.csv"));
                source.sendSystemMessage(Component.literal("§7  - biomeRegistry.csv"));
            } else {
                source.sendSystemMessage(Component.literal("§c[Crust] BiomeSearchTree 导出失败，请查看日志"));
            }
            
            return success ? 1 : 0;
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] 导出 BiomeSearchTree 出错: " + e.getMessage()));
            Crust.LOGGER.error("BiomeSearchTree export error", e);
            return 0;
        }
    }
}
