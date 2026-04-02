package com.beyondtheapex.crust.neoforge.command;

import com.beyondtheapex.crust.mc.core.CrustWorldManager;
import com.beyondtheapex.crust.bridge.native_bridge.CrustRegionIO;
import net.minecraft.core.BlockPos;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.world.level.ChunkPos;
import net.neoforged.fml.loading.FMLPaths;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.UUID;

/**
 * 区域转储器 - 用于导出游戏区块数据到测试文件
 * 
 * 使用流程:
 * 1. /crust dump pos1 - 标记第一个角点
 * 2. /crust dump pos2 - 标记第二个角点
 * 3. /crust dump save [name] - 保存选定区域
 * 4. /crust dump clear - 清除标记
 * 
 * 所有序列化工作由 C++ 原生端完成，Java 端只负责坐标选择和路径管理。
 */
public class RegionDumper {
    
    // 玩家选区记录
    private static final Map<UUID, BlockPos> pos1Map = new HashMap<>();
    private static final Map<UUID, BlockPos> pos2Map = new HashMap<>();
    
    /**
     * 标记第一个点
     */
    public static String setPos1(ServerPlayer player) {
        BlockPos pos = player.blockPosition();
        pos1Map.put(player.getUUID(), pos);
        
        // 计算区块坐标
        ChunkPos chunkPos = new ChunkPos(pos);
        return String.format("§a第一个点已设置: §f(%d, %d, %d) §7[区块 %d, %d]",
            pos.getX(), pos.getY(), pos.getZ(), chunkPos.x, chunkPos.z);
    }
    
    /**
     * 标记第二个点
     */
    public static String setPos2(ServerPlayer player) {
        BlockPos pos = player.blockPosition();
        pos2Map.put(player.getUUID(), pos);
        
        ChunkPos chunkPos = new ChunkPos(pos);
        
        // 如果两个点都设置了，显示选区信息
        if (pos1Map.containsKey(player.getUUID())) {
            BlockPos p1 = pos1Map.get(player.getUUID());
            ChunkPos c1 = new ChunkPos(p1);
            
            int minCx = Math.min(c1.x, chunkPos.x);
            int maxCx = Math.max(c1.x, chunkPos.x);
            int minCz = Math.min(c1.z, chunkPos.z);
            int maxCz = Math.max(c1.z, chunkPos.z);
            
            int chunkCount = (maxCx - minCx + 1) * (maxCz - minCz + 1);
            
            return String.format("§a第二个点已设置: §f(%d, %d, %d) §7[区块 %d, %d]\n" +
                "§7选区: §f%d×%d §7区块 (%d 个) | §f/crust dump save [名称] §7保存",
                pos.getX(), pos.getY(), pos.getZ(), chunkPos.x, chunkPos.z,
                maxCx - minCx + 1, maxCz - minCz + 1, chunkCount);
        }
        
        return String.format("§a第二个点已设置: §f(%d, %d, %d) §7[区块 %d, %d]",
            pos.getX(), pos.getY(), pos.getZ(), chunkPos.x, chunkPos.z);
    }
    
    /**
     * 清除选区
     */
    public static String clearSelection(ServerPlayer player) {
        pos1Map.remove(player.getUUID());
        pos2Map.remove(player.getUUID());
        return "§7选区已清除";
    }
    
    /**
     * 获取选区状态
     */
    public static String getStatus(ServerPlayer player) {
        UUID uuid = player.getUUID();
        BlockPos p1 = pos1Map.get(uuid);
        BlockPos p2 = pos2Map.get(uuid);
        
        if (p1 == null && p2 == null) {
            return "§7未设置选区。使用 §f/crust dump pos1 §7和 §f/crust dump pos2 §7标记区域";
        }
        
        StringBuilder sb = new StringBuilder("§6===== 选区状态 =====\n");
        
        if (p1 != null) {
            ChunkPos c1 = new ChunkPos(p1);
            sb.append(String.format("§7点1: §f(%d, %d, %d) §7[区块 %d, %d]\n",
                p1.getX(), p1.getY(), p1.getZ(), c1.x, c1.z));
        } else {
            sb.append("§7点1: §c未设置\n");
        }
        
        if (p2 != null) {
            ChunkPos c2 = new ChunkPos(p2);
            sb.append(String.format("§7点2: §f(%d, %d, %d) §7[区块 %d, %d]",
                p2.getX(), p2.getY(), p2.getZ(), c2.x, c2.z));
            
            if (p1 != null) {
                ChunkPos c1 = new ChunkPos(p1);
                int chunkCount = (Math.abs(c2.x - c1.x) + 1) * (Math.abs(c2.z - c1.z) + 1);
                sb.append(String.format("\n§7选区: §f%d §7个区块",  chunkCount));
            }
        } else {
            sb.append("§7点2: §c未设置");
        }
        
        return sb.toString();
    }
    
    /**
     * 保存选区到文件 - 直接调用 C++ 原生 API 进行高效转储
     */
    public static String saveRegion(ServerPlayer player, String name) {
        UUID uuid = player.getUUID();
        BlockPos p1 = pos1Map.get(uuid);
        BlockPos p2 = pos2Map.get(uuid);
        
        if (p1 == null || p2 == null) {
            return "§c请先使用 /crust dump pos1 和 /crust dump pos2 设置选区";
        }
        
        // 计算区块范围
        ChunkPos c1 = new ChunkPos(p1);
        ChunkPos c2 = new ChunkPos(p2);
        int minCx = Math.min(c1.x, c2.x);
        int maxCx = Math.max(c1.x, c2.x);
        int minCz = Math.min(c1.z, c2.z);
        int maxCz = Math.max(c1.z, c2.z);
        
        // 创建输出目录
        Path dumpDir = FMLPaths.GAMEDIR.get().resolve("crust_dumps");
        try {
            Files.createDirectories(dumpDir);
        } catch (IOException e) {
            return "§c无法创建输出目录: " + e.getMessage();
        }
        
        // 生成文件名 (v3 压缩格式使用 .crust3 扩展名)
        String fileName = (name == null || name.isEmpty()) 
            ? String.format("region_%d_%d_to_%d_%d.crust3", minCx, minCz, maxCx, maxCz)
            : name + ".crust3";
        Path outputFile = dumpDir.resolve(fileName);
        
        // 获取世界 ID
        ServerLevel level = player.level();  // MC 1.21.11: serverLevel() -> level()
        int worldId = CrustWorldManager.getWorldId(level);
        if (worldId < 0) {
            return "§c当前世界未在 Crust 中注册";
        }
        
        // 直接调用 C++ 原生 API 进行转储
        int result = CrustRegionIO.dumpRegion(worldId, minCx, minCz, maxCx, maxCz, 
                                            outputFile.toAbsolutePath().toString());
        
        if (result >= 0) {
            return String.format("§a成功导出 §f%d §a个区块到:\n§7%s", result, outputFile.toAbsolutePath());
        } else {
            String errorMsg = switch (result) {
                case -1 -> "世界不存在";
                case -2 -> "无法创建文件";
                case -3 -> "写入失败";
                default -> "未知错误 (" + result + ")";
            };
            return "§c导出失败: " + errorMsg;
        }
    }
    
    /**
     * 导出方块注册表到文件
     * 
     * 保存所有方块状态的属性（发光度、不透明度、面遮挡标志），
     * 用于离线测试程序分析区块数据（如检测光源）。
     * 
     * @param name 文件名（不含扩展名），为空时使用默认名称
     * @return 操作结果消息
     */
    public static String saveBlockRegistry(String name) {
        // 创建输出目录
        Path dumpDir = FMLPaths.GAMEDIR.get().resolve("crust_dumps");
        try {
            Files.createDirectories(dumpDir);
        } catch (IOException e) {
            return "§c无法创建输出目录: " + e.getMessage();
        }
        
        // 生成文件名
        String fileName = (name == null || name.isEmpty()) 
            ? "block_registry.crustregistry"
            : name + ".crustregistry";
        Path outputFile = dumpDir.resolve(fileName);
        
        // 调用 C++ 原生 API 导出注册表
        int result = CrustRegionIO.dumpBlockRegistry(outputFile.toAbsolutePath().toString());
        
        if (result == 0) {
            // 计算文件大小
            long fileSize = 0;
            try {
                fileSize = Files.size(outputFile);
            } catch (IOException ignored) {}
            
            String sizeStr = fileSize > 1024 * 1024 
                ? String.format("%.1f MB", fileSize / (1024.0 * 1024.0))
                : String.format("%.1f KB", fileSize / 1024.0);
            
            return String.format("§a成功导出方块注册表 (%s):\n§7%s", sizeStr, outputFile.toAbsolutePath());
        } else {
            String errorMsg = switch (result) {
                case -1 -> "无法创建文件";
                case -2 -> "写入失败";
                default -> "未知错误 (" + result + ")";
            };
            return "§c导出失败: " + errorMsg;
        }
    }
}
