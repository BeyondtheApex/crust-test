package com.beyondtheapex.crust.neoforge.command;

import com.beyondtheapex.crust.neoforge.Crust;
import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.NativeLoader;
import com.beyondtheapex.crust.bridge.native_bridge.CrustStats;
import com.beyondtheapex.crust.bridge.native_bridge.CrustSection;
import com.beyondtheapex.crust.bridge.native_bridge.CrustMemory;
import com.beyondtheapex.crust.mc.native_bridge.DensityIRValidator;
import com.beyondtheapex.crust.neoforge.benchmark.BiomeNoiseBenchmark;
import com.beyondtheapex.crust.mc.api.ICrustSection;
import com.mojang.brigadier.CommandDispatcher;
import com.mojang.brigadier.arguments.IntegerArgumentType;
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
                .then(Commands.literal("export")
                    .executes(CrustCommand::exportEverything))
                .then(Commands.literal("benchmark")
                    .executes(ctx -> runBenchmark(ctx, 4, 3, false))
                    .then(Commands.argument("radius", IntegerArgumentType.integer(1, 128))
                        .executes(ctx -> runBenchmark(ctx, IntegerArgumentType.getInteger(ctx, "radius"), 3, false))
                        .then(Commands.argument("iterations", IntegerArgumentType.integer(1, 100))
                            .executes(ctx -> runBenchmark(ctx, 
                                IntegerArgumentType.getInteger(ctx, "radius"),
                                IntegerArgumentType.getInteger(ctx, "iterations"), false)))))
                .then(Commands.literal("benchmark_parallel")
                    .executes(ctx -> runBenchmark(ctx, 4, 3, true))
                    .then(Commands.argument("radius", IntegerArgumentType.integer(1, 128))
                        .executes(ctx -> runBenchmark(ctx, IntegerArgumentType.getInteger(ctx, "radius"), 3, true))
                        .then(Commands.argument("iterations", IntegerArgumentType.integer(1, 100))
                            .executes(ctx -> runBenchmark(ctx, 
                                IntegerArgumentType.getInteger(ctx, "radius"),
                                IntegerArgumentType.getInteger(ctx, "iterations"), true)))))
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
        
        // 获取当前世界的内存使用
        int worldId = CrustWorldManager.getRegisteredWorldCount() > 0 ? 0 : -1;
        long memoryUsage = CrustStats.getMemoryUsage(worldId);
        
        // 格式化统计信息 (简化版)
        String message = String.format(
            "§6Crust §7| §fMem: %.1fMB §7| §fWorlds: %d §7| §fVer: %s",
            memoryUsage / (1024.0 * 1024.0),
            CrustWorldManager.getRegisteredWorldCount(),
            CrustStats.getVersionString()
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
     * /crust stats - 内存统计 (简化版)
     */
    private static int memStats(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (!NativeLoader.isInitialized()) {
            source.sendSystemMessage(Component.literal("§c[Crust] 原生库未加载"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§6===== Crust 状态 ====="));
        
        // 版本信息
        source.sendSystemMessage(Component.literal(
            String.format("§7版本: §f%s", CrustStats.getVersionString())
        ));
        
        // 注册世界数
        int worldCount = CrustWorldManager.getRegisteredWorldCount();
        source.sendSystemMessage(Component.literal(
            String.format("§7活动世界: §f%d 个", worldCount)
        ));
        
        // 当前世界的内存使用
        if (source.getLevel() != null) {
            int worldId = CrustWorldManager.getWorldId(source.getLevel());
            if (worldId >= 0) {
                long memoryUsage = CrustStats.getMemoryUsage(worldId);
                source.sendSystemMessage(Component.literal(
                    String.format("§7当前世界内存: §f%.2f MB", memoryUsage / (1024.0 * 1024.0))
                ));
                
                int sectionCount = CrustSection.getSectionCount(worldId);
                source.sendSystemMessage(Component.literal(
                    String.format("§7当前世界 Section 数: §f%d", sectionCount)
                ));
            }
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
        ServerLevel serverLevel = player.level();  // MC 1.21.11: serverLevel() -> level()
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
            com.beyondtheapex.crust.mc.native_bridge.DensityIRValidator validator = 
                new com.beyondtheapex.crust.mc.native_bridge.DensityIRValidator();
            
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
            
            com.beyondtheapex.crust.mc.native_bridge.DensityIRValidator validator = 
                new com.beyondtheapex.crust.mc.native_bridge.DensityIRValidator();
            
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
     * /crust export - 导出所有 IR 数据和测试用例到磁盘
     * 
     * 导出内容:
     *   - NoiseRouter 函数 (15个)
     *   - BiomeSearchTree 数据
     *   - PerlinSimplexNoise (装饰阶段噪声)
     *   - EndIslandDensityFunction (末地岛屿噪声)
     * 
     * 导出目录: run/crust_dumps/ir_export/
     */
    private static int exportEverything(CommandContext<CommandSourceStack> context) {
        CommandSourceStack source = context.getSource();
        
        if (source.getServer() == null) {
            source.sendSystemMessage(Component.literal("§c[Crust] 需要服务器实例才能导出"));
            return 0;
        }
        
        source.sendSystemMessage(Component.literal("§e[Crust] 开始导出所有 IR 数据..."));
        source.sendSystemMessage(Component.literal("§7[Crust] 包括: NoiseRouter, BiomeSearchTree, PerlinSimplexNoise, EndIsland"));
        source.sendSystemMessage(Component.literal("§7[Crust] 这可能需要一些时间，请稍候..."));
        
        try {
            com.beyondtheapex.crust.mc.native_bridge.DensityIRExporter exporter = 
                new com.beyondtheapex.crust.mc.native_bridge.DensityIRExporter();
            
            int totalSuccess = exporter.exportEverything(source.getServer(), (name, message) -> {
                source.sendSystemMessage(Component.literal("§7[Crust] " + message));
            });
            
            // 显示结果摘要
            var results = exporter.getResults();
            int totalIrBytes = results.stream().filter(r -> r.success).mapToInt(r -> r.irBytes).sum();
            int totalTestCases = results.stream().filter(r -> r.success).mapToInt(r -> r.testCases).sum();
            
            source.sendSystemMessage(Component.literal(""));
            source.sendSystemMessage(Component.literal("§6===== 导出完成 ====="));
            source.sendSystemMessage(Component.literal(
                String.format("§a成功导出: %d 项", totalSuccess)));
            source.sendSystemMessage(Component.literal(
                String.format("§7IR 总大小: %.2f KB", totalIrBytes / 1024.0)));
            source.sendSystemMessage(Component.literal(
                String.format("§7测试用例总数: %d", totalTestCases)));
            source.sendSystemMessage(Component.literal(
                "§7导出目录: §fcrust_dumps/ir_export/"));
            
            // 列出失败的项
            var failed = results.stream().filter(r -> !r.success).toList();
            if (!failed.isEmpty()) {
                source.sendSystemMessage(Component.literal("§c失败项:"));
                for (var r : failed) {
                    source.sendSystemMessage(Component.literal("§c  - " + r.name + ": " + r.error));
                }
            }
            
            return totalSuccess > 0 ? 1 : 0;
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] 导出出错: " + e.getMessage()));
            Crust.LOGGER.error("Export error", e);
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
     * /crust benchmark [radius] [iterations] - 基准测试 BIOMES + NOISE 阶段 (单线程)
     * /crust benchmark_parallel [radius] [iterations] - 基准测试 BIOMES + NOISE 阶段 (并行，模拟游戏)
     * 
     * 测试当前世界的原版地形生成吞吐量
     * - radius: 区块半径 (1-128)，默认 4
     * - iterations: 迭代次数 (1-100)，默认 3
     * - parallel: 是否使用并行模式 (模拟游戏的 Util.backgroundExecutor + 节流)
     */
    private static int runBenchmark(CommandContext<CommandSourceStack> context, int radius, int iterations, boolean parallel) {
        CommandSourceStack source = context.getSource();
        
        if (!(source.getEntity() instanceof ServerPlayer player)) {
            source.sendSystemMessage(Component.literal("§c[Crust] 需要玩家执行此命令"));
            return 0;
        }
        
        ServerLevel level = (ServerLevel) player.level();
        BlockPos playerPos = player.blockPosition();
        int centerChunkX = playerPos.getX() >> 4;
        int centerChunkZ = playerPos.getZ() >> 4;
        
        int totalChunks = (2 * radius + 1) * (2 * radius + 1);
        
        String modeStr = parallel ? "并行 (模拟游戏)" : "单线程";
        source.sendSystemMessage(Component.literal("§e[Crust] 开始 BIOMES + NOISE 基准测试 (" + modeStr + ")..."));
        source.sendSystemMessage(Component.literal(String.format(
            "§7[Crust] 中心: (%d, %d), 半径: %d chunks, 共 %d chunks",
            centerChunkX, centerChunkZ, radius, totalChunks)));
        source.sendSystemMessage(Component.literal(String.format(
            "§7[Crust] 迭代次数: %d", iterations)));
        if (parallel) {
            source.sendSystemMessage(Component.literal("§7[Crust] 并行配置: maxConcurrency=4, executor=Util.backgroundExecutor"));
        }
        
        try {
            BiomeNoiseBenchmark benchmark = new BiomeNoiseBenchmark(
                level, centerChunkX, centerChunkZ, radius, iterations);
            
            BiomeNoiseBenchmark.BenchmarkResult result = parallel ? benchmark.runParallel() : benchmark.run();
            
            // 显示结果
            source.sendSystemMessage(Component.literal(""));
            source.sendSystemMessage(Component.literal("§6===== BIOMES + NOISE 基准测试结果 (" + modeStr + ") ====="));
            source.sendSystemMessage(Component.literal(String.format(
                "§7总区块数: %d, 迭代次数: %d", result.totalChunks, result.iterations)));
            
            if (parallel && result.isParallel) {
                source.sendSystemMessage(Component.literal(String.format(
                    "§7并行配置: maxConcurrency=%d, workerThreads=%d", 
                    result.maxConcurrency, result.workerThreads)));
                source.sendSystemMessage(Component.literal(""));
                
                // 并行特有指标
                source.sendSystemMessage(Component.literal("§e--- 并行执行 (Wall Time) ---"));
                source.sendSystemMessage(Component.literal(String.format(
                    "§a总 Wall Time: %.2f ms", result.totalWallTimeMs)));
                source.sendSystemMessage(Component.literal(String.format(
                    "§a实际吞吐量: §b%.2f chunks/s", result.effectiveChunksPerSec)));
            }
            
            source.sendSystemMessage(Component.literal(""));
            
            // Biome 采样结果
            String biomeLabel = parallel ? "Biome 采样 (单线程等效总和)" : "Biome 采样";
            source.sendSystemMessage(Component.literal("§e--- " + biomeLabel + " ---"));
            source.sendSystemMessage(Component.literal(String.format(
                "§a总时间: %.2f ms", result.biomeTimeMs)));
            source.sendSystemMessage(Component.literal(String.format(
                "§a单线程等效吞吐量: %.2f chunks/s", result.biomeChunksPerSec)));
            
            source.sendSystemMessage(Component.literal(""));
            
            // Block 生成结果
            String blockLabel = parallel ? "Block 生成 (单线程等效总和)" : "Block 生成";
            source.sendSystemMessage(Component.literal("§e--- " + blockLabel + " ---"));
            source.sendSystemMessage(Component.literal(String.format(
                "§a总时间: %.2f ms", result.blockTimeMs)));
            source.sendSystemMessage(Component.literal(String.format(
                "§a单线程等效吞吐量: %.2f chunks/s", result.blockChunksPerSec)));
            
            source.sendSystemMessage(Component.literal(""));
            source.sendSystemMessage(Component.literal(String.format(
                "§6数据已导出到: %s", result.exportPath)));
            
            return 1;
            
        } catch (Exception e) {
            source.sendSystemMessage(Component.literal("§c[Crust] 基准测试出错: " + e.getMessage()));
            Crust.LOGGER.error("Benchmark error", e);
            return 0;
        }
    }
}
