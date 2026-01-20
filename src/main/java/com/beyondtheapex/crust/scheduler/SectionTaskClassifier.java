package com.beyondtheapex.crust.scheduler;

import com.beyondtheapex.crust.Crust;
import net.minecraft.core.SectionPos;

import java.util.ArrayList;
import java.util.List;
import java.util.function.IntPredicate;

/**
 * Section 任务分类器 (多维度分类版)
 * 
 * GPU VE 阶段返回的 taskTypes[24] 每个 byte 编码：
 * - bits 0-1: AquiferType (NORMAL, DEEP_DARK, LAVA, DRY)
 * - bits 2-3: PositionType (SKY, SURFACE, UNDERGROUND, DEEP)
 * - bit 4: HasStructure (由本分类器设置)
 * 
 * 本分类器负责：
 * 1. 解析 GPU 返回的多维度分类
 * 2. 添加结构标记
 * 3. 生成最终的 SectionTask 列表
 */
public class SectionTaskClassifier {
    
    // ========================================================================
    // Aquifer 类型枚举 (与 Native CrustAquiferType 同步)
    // ========================================================================
    
    /**
     * Aquifer 类型 (基于噪声分类，由 GPU 计算)
     */
    public enum AquiferType {
        NORMAL(0),      // 正常水体 Aquifer
        DEEP_DARK(1),   // Deep Dark 区域
        LAVA(2),        // 岩浆区域
        DRY(3);         // 干燥区域
        
        private final int id;
        AquiferType(int id) { this.id = id; }
        public int getId() { return id; }
        
        public static AquiferType fromId(int id) {
            return switch (id) {
                case 1 -> DEEP_DARK;
                case 2 -> LAVA;
                case 3 -> DRY;
                default -> NORMAL;
            };
        }
    }
    
    // ========================================================================
    // 位置类型枚举 (与 Native CrustPositionType 同步)
    // ========================================================================
    
    /**
     * 垂直位置类型 (基于表面距离，由 GPU 计算)
     */
    public enum PositionType {
        SKY(0),           // 表面以上
        SURFACE(1),       // 表面附近
        UNDERGROUND(2),   // 地下区域
        DEEP(3);          // 深层地下
        
        private final int id;
        PositionType(int id) { this.id = id; }
        public int getId() { return id; }
        
        public static PositionType fromId(int id) {
            return switch (id) {
                case 0 -> SKY;
                case 1 -> SURFACE;
                case 2 -> UNDERGROUND;
                case 3 -> DEEP;
                default -> SURFACE;
            };
        }
    }
    
    // ========================================================================
    // 位操作常量 (与 Native 同步)
    // ========================================================================
    
    private static final int AQUIFER_MASK = 0x03;      // bits 0-1
    private static final int AQUIFER_SHIFT = 0;
    private static final int POSITION_MASK = 0x0C;     // bits 2-3
    private static final int POSITION_SHIFT = 2;
    private static final int HAS_STRUCTURE_BIT = 0x10; // bit 4
    
    // ========================================================================
    // 配置参数
    // ========================================================================
    
    private int minSectionY = -4;
    private int maxSectionY = 19;
    
    // ========================================================================
    // 分类结果
    // ========================================================================
    
    /**
     * Section 任务描述 (多维度分类)
     */
    public record SectionTask(
        int sectionX,
        int sectionY,
        int sectionZ,
        AquiferType aquiferType,    // Aquifer 分类
        PositionType positionType,  // 位置分类
        boolean hasStructure        // 是否有结构
    ) {
        /**
         * 获取打包的 taskType byte (用于传回 Native)
         */
        public byte getPackedTaskType() {
            int value = (aquiferType.getId() << AQUIFER_SHIFT) |
                        (positionType.getId() << POSITION_SHIFT);
            if (hasStructure) {
                value |= HAS_STRUCTURE_BIT;
            }
            return (byte) value;
        }
        
        /**
         * 是否需要 Beardifier (有结构时需要)
         */
        public boolean needsBeardifier() {
            return hasStructure;
        }
        
        /**
         * 是否可以跳过 NOISE 生成 (天空区域)
         */
        public boolean canSkipNoise() {
            return positionType == PositionType.SKY && !hasStructure;
        }
        
        /**
         * 是否是深层地下 (可简化 Aquifer)
         */
        public boolean isDeepUnderground() {
            return positionType == PositionType.DEEP;
        }
        
        /**
         * 是否是 Deep Dark 区域
         */
        public boolean isDeepDark() {
            return aquiferType == AquiferType.DEEP_DARK;
        }
        
        /**
         * 是否是岩浆区域
         */
        public boolean isLavaRegion() {
            return aquiferType == AquiferType.LAVA;
        }
        
        public SectionPos toSectionPos() {
            return SectionPos.of(sectionX, sectionY, sectionZ);
        }
    }
    
    /**
     * Chunk 分类结果统计
     */
    public record ChunkClassificationResult(
        int chunkX,
        int chunkZ,
        List<SectionTask> tasks,
        int[] aquiferCounts,    // 按 AquiferType 统计
        int[] positionCounts,   // 按 PositionType 统计
        int structureCount      // 有结构的 Section 数
    ) {
        public int getSkyCount() { return positionCounts[PositionType.SKY.getId()]; }
        public int getSurfaceCount() { return positionCounts[PositionType.SURFACE.getId()]; }
        public int getUndergroundCount() { return positionCounts[PositionType.UNDERGROUND.getId()]; }
        public int getDeepCount() { return positionCounts[PositionType.DEEP.getId()]; }
    }
    
    // ========================================================================
    // 构造器和配置
    // ========================================================================
    
    public SectionTaskClassifier() {}
    
    public SectionTaskClassifier withSectionYRange(int min, int max) {
        this.minSectionY = min;
        this.maxSectionY = max;
        return this;
    }
    
    // ========================================================================
    // 解析工具方法
    // ========================================================================
    
    /**
     * 从 GPU taskType byte 解析 AquiferType
     */
    public static AquiferType parseAquiferType(byte taskTypeByte) {
        int value = (taskTypeByte & AQUIFER_MASK) >> AQUIFER_SHIFT;
        return AquiferType.fromId(value);
    }
    
    /**
     * 从 GPU taskType byte 解析 PositionType
     */
    public static PositionType parsePositionType(byte taskTypeByte) {
        int value = (taskTypeByte & POSITION_MASK) >> POSITION_SHIFT;
        return PositionType.fromId(value);
    }
    
    /**
     * 从 coarseMask (long[4]) 中检查特定 Section 的存在位
     */
    private boolean hasSolidInMask(long[] coarseMask, int sectionY) {
        int bitIndex = sectionY - minSectionY;
        if (bitIndex < 0 || bitIndex >= 256) {
            return false;
        }
        int arrayIndex = bitIndex / 64;
        int bitOffset = bitIndex % 64;
        if (arrayIndex >= coarseMask.length) {
            return false;
        }
        return ((coarseMask[arrayIndex] >> bitOffset) & 1L) != 0;
    }
    
    // ========================================================================
    // 分类逻辑
    // ========================================================================
    
    /**
     * 对整个 Chunk 的所有 Section 进行分类 (多维度版)
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @param coarseMask 粗糙存在掩码 (long[4])
     * @param taskTypes GPU 预分类的 taskType 数组 (24 bytes)
     * @param structurePredicate 判断指定 sectionY 是否有结构
     * @return 分类结果
     */
    public ChunkClassificationResult classifyChunk(
            int chunkX, int chunkZ, 
            long[] coarseMask, byte[] taskTypes, IntPredicate structurePredicate) {
        
        List<SectionTask> tasks = new ArrayList<>();
        int[] aquiferCounts = new int[4];   // NORMAL, DEEP_DARK, LAVA, DRY
        int[] positionCounts = new int[4];  // SKY, SURFACE, UNDERGROUND, DEEP
        int structureCount = 0;
        
        int sectionCount = maxSectionY - minSectionY + 1;
        
        for (int i = 0; i < sectionCount && i < taskTypes.length; i++) {
            int sy = minSectionY + i;
            boolean hasSolid = hasSolidInMask(coarseMask, sy);
            boolean hasStruct = structurePredicate.test(sy);
            
            // 解析 GPU 返回的多维度分类
            byte gpuTaskType = taskTypes[i];
            AquiferType aquiferType = parseAquiferType(gpuTaskType);
            PositionType positionType = parsePositionType(gpuTaskType);
            
            // 跳过纯天空 Section (无固体无结构)
            if (positionType == PositionType.SKY && !hasSolid && !hasStruct) {
                positionCounts[PositionType.SKY.getId()]++;
                aquiferCounts[aquiferType.getId()]++;
                continue; // 不加入任务列表
            }
            
            // 创建多维度 SectionTask
            tasks.add(new SectionTask(chunkX, sy, chunkZ, aquiferType, positionType, hasStruct));
            
            // 统计
            aquiferCounts[aquiferType.getId()]++;
            positionCounts[positionType.getId()]++;
            if (hasStruct) structureCount++;
        }
        
        return new ChunkClassificationResult(
            chunkX, chunkZ, tasks, aquiferCounts, positionCounts, structureCount
        );
    }
    
    /**
     * 简化版：仅返回 Section 任务列表
     */
    public List<SectionTask> classifySections(
            int chunkX, int chunkZ,
            long[] coarseMask, byte[] taskTypes, IntPredicate structurePredicate) {
        return classifyChunk(chunkX, chunkZ, coarseMask, taskTypes, structurePredicate).tasks();
    }
    
    /**
     * 简化版：不使用 coarseMask，只根据 surfaceSectionY 分类 (VE 简化版)
     * 
     * @param chunkX Chunk X
     * @param chunkZ Chunk Z
     * @param surfaceSectionY 估算的表面 Section Y
     * @param structurePredicate 判断指定 sectionY 是否有结构
     * @return Section 任务列表
     */
    public List<SectionTask> classifySections(
            int chunkX, int chunkZ, int surfaceSectionY,
            IntPredicate structurePredicate) {
        
        List<SectionTask> tasks = new ArrayList<>();
        int sectionCount = maxSectionY - minSectionY + 1;
        
        for (int i = 0; i < sectionCount; i++) {
            int sy = minSectionY + i;
            boolean hasStruct = structurePredicate.test(sy);
            
            // 根据 surfaceSectionY 计算 PositionType
            int delta = sy - surfaceSectionY;
            PositionType positionType;
            if (delta > 2) {
                positionType = PositionType.SKY;
            } else if (delta >= -2 && delta <= 2) {
                positionType = PositionType.SURFACE;
            } else if (sy < -2) {
                positionType = PositionType.DEEP;
            } else {
                positionType = PositionType.UNDERGROUND;
            }
            
            // 简化的 AquiferType (默认 NORMAL，深层可能是 LAVA)
            AquiferType aquiferType = (sy * 16 <= -10) ? AquiferType.LAVA : AquiferType.NORMAL;
            
            // 跳过纯天空 Section (无结构)
            if (positionType == PositionType.SKY && !hasStruct) {
                continue;
            }
            
            tasks.add(new SectionTask(chunkX, sy, chunkZ, aquiferType, positionType, hasStruct));
        }
        
        return tasks;
    }
}
