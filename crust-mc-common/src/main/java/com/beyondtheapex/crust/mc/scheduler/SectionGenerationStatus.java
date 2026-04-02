package com.beyondtheapex.crust.mc.scheduler;

import com.ishland.flowsched.scheduler.Cancellable;
import com.ishland.flowsched.scheduler.ItemHolder;
import com.ishland.flowsched.scheduler.ItemStatus;
import com.ishland.flowsched.scheduler.KeyStatusPair;
import io.reactivex.rxjava3.core.Completable;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.chunk.status.ChunkStatus;

import java.util.ArrayList;
import java.util.List;

/**
 * Section 生成状态
 * 
 * 实现 FlowSched 的 ItemStatus 接口，定义：
 * 1. 12 个生成状态（与原版 ChunkStatus 对应）
 * 2. 每个状态的 3D 依赖规则（XZ + Y 方向）
 * 3. 状态升级/降级逻辑
 * 
 * 依赖规则参考 devdocs/section-generation-system.md
 */
public class SectionGenerationStatus implements ItemStatus<SectionPos, SectionState, SectionGenContext> {

    // ========================================================================
    // 状态常量（与原版 ChunkStatus.index 对应）
    // ========================================================================
    
    public static final SectionGenerationStatus EMPTY;
    public static final SectionGenerationStatus STRUCTURE_STARTS;
    public static final SectionGenerationStatus STRUCTURE_REFERENCES;
    public static final SectionGenerationStatus BIOMES;
    public static final SectionGenerationStatus NOISE;
    public static final SectionGenerationStatus SURFACE;
    public static final SectionGenerationStatus CARVERS;
    public static final SectionGenerationStatus FEATURES;
    public static final SectionGenerationStatus INITIALIZE_LIGHT;
    public static final SectionGenerationStatus LIGHT;
    public static final SectionGenerationStatus SPAWN;
    public static final SectionGenerationStatus FULL;
    
    public static final SectionGenerationStatus[] ALL_STATUSES;
    
    static {
        List<SectionGenerationStatus> statuses = new ArrayList<>();
        
        // 按顺序创建所有状态
        EMPTY = new SectionGenerationStatus(statuses.size(), "empty", ChunkStatus.EMPTY);
        statuses.add(EMPTY);
        
        STRUCTURE_STARTS = new SectionGenerationStatus(statuses.size(), "structure_starts", ChunkStatus.STRUCTURE_STARTS);
        statuses.add(STRUCTURE_STARTS);
        
        STRUCTURE_REFERENCES = new SectionGenerationStatus(statuses.size(), "structure_references", ChunkStatus.STRUCTURE_REFERENCES);
        statuses.add(STRUCTURE_REFERENCES);
        
        BIOMES = new SectionGenerationStatus(statuses.size(), "biomes", ChunkStatus.BIOMES);
        statuses.add(BIOMES);
        
        NOISE = new SectionGenerationStatus(statuses.size(), "noise", ChunkStatus.NOISE);
        statuses.add(NOISE);
        
        SURFACE = new SectionGenerationStatus(statuses.size(), "surface", ChunkStatus.SURFACE);
        statuses.add(SURFACE);
        
        CARVERS = new SectionGenerationStatus(statuses.size(), "carvers", ChunkStatus.CARVERS);
        statuses.add(CARVERS);
        
        FEATURES = new SectionGenerationStatus(statuses.size(), "features", ChunkStatus.FEATURES);
        statuses.add(FEATURES);
        
        INITIALIZE_LIGHT = new SectionGenerationStatus(statuses.size(), "initialize_light", ChunkStatus.INITIALIZE_LIGHT);
        statuses.add(INITIALIZE_LIGHT);
        
        LIGHT = new SectionGenerationStatus(statuses.size(), "light", ChunkStatus.LIGHT);
        statuses.add(LIGHT);
        
        SPAWN = new SectionGenerationStatus(statuses.size(), "spawn", ChunkStatus.SPAWN);
        statuses.add(SPAWN);
        
        FULL = new SectionGenerationStatus(statuses.size(), "full", ChunkStatus.FULL);
        statuses.add(FULL);
        
        ALL_STATUSES = statuses.toArray(new SectionGenerationStatus[0]);
    }
    
    // ========================================================================
    // 实例字段
    // ========================================================================
    
    private final int ordinal;
    private final String name;
    private final ChunkStatus vanillaStatus;
    
    private SectionGenerationStatus(int ordinal, String name, ChunkStatus vanillaStatus) {
        this.ordinal = ordinal;
        this.name = name;
        this.vanillaStatus = vanillaStatus;
    }
    
    // ========================================================================
    // ItemStatus 接口实现
    // ========================================================================
    
    @Override
    public int ordinal() {
        return ordinal;
    }
    
    @SuppressWarnings("unchecked")
    @Override
    public ItemStatus<SectionPos, SectionState, SectionGenContext>[] getAllStatuses() {
        return ALL_STATUSES;
    }
    
    /**
     * 获取进入此状态所需的依赖
     * 
     * 这是 Section 粒度调度的核心：返回 3D 依赖（XZ + Y 方向）
     * 
     * 依赖规则：
     * - BIOMES: 无依赖（完全独立）
     * - NOISE: XZ r=1 需要 BIOMES
     * - SURFACE: 无依赖（使用 Phase A surfaceSectionY_）
     * - CARVERS: XZ r=1 + Y±2 需要 NOISE
     * - FEATURES: XZ r=1 + Y±1 需要 CARVERS
     * - LIGHT: XZ r=1 + Y±1 需要 INITIALIZE_LIGHT
     */
    @SuppressWarnings("unchecked")
    @Override
    public KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] getDependencies(
            ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder) {
        
        SectionPos pos = holder.getKey();
        
        return switch (this.ordinal) {
            // EMPTY: 无依赖
            case 0 -> EMPTY_DEPENDENCIES;
            
            // STRUCTURE_STARTS: 无依赖（第一个生成阶段）
            case 1 -> EMPTY_DEPENDENCIES;
            
            // STRUCTURE_REFERENCES: r=8 STRUCTURE_STARTS
            case 2 -> createXZDependencies(pos, 8, STRUCTURE_STARTS);
            
            // BIOMES: r=8 STRUCTURE_STARTS（无 Y 依赖）
            case 3 -> createXZDependencies(pos, 8, STRUCTURE_STARTS);
            
            // NOISE: r=1 BIOMES + r=8 STRUCTURE_STARTS
            case 4 -> mergeDependencies(
                createXZDependencies(pos, 1, BIOMES),
                createXZDependencies(pos, 8, STRUCTURE_STARTS)
            );
            
            // SURFACE: r=1 BIOMES + r=8 STRUCTURE_STARTS (同 NOISE)
            case 5 -> mergeDependencies(
                createXZDependencies(pos, 1, BIOMES),
                createXZDependencies(pos, 8, STRUCTURE_STARTS)
            );
            
            // CARVERS: r=8 STRUCTURE_STARTS + Y±2 NOISE
            case 6 -> mergeDependencies(
                createXZDependencies(pos, 8, STRUCTURE_STARTS),
                createYDependencies(pos, 2, NOISE)
            );
            
            // FEATURES: r=8 STRUCTURE_STARTS + r=1 CARVERS + Y±1 CARVERS
            case 7 -> mergeDependencies(
                createXZDependencies(pos, 8, STRUCTURE_STARTS),
                createXZDependencies(pos, 1, CARVERS),
                createYDependencies(pos, 1, CARVERS)
            );
            
            // INITIALIZE_LIGHT: 无依赖
            case 8 -> EMPTY_DEPENDENCIES;
            
            // LIGHT: r=1 INITIALIZE_LIGHT + Y±1 INITIALIZE_LIGHT
            case 9 -> mergeDependencies(
                createXZDependencies(pos, 1, INITIALIZE_LIGHT),
                createYDependencies(pos, 1, INITIALIZE_LIGHT)
            );
            
            // SPAWN: r=1 BIOMES
            case 10 -> createXZDependencies(pos, 1, BIOMES);
            
            // FULL: 无依赖
            case 11 -> EMPTY_DEPENDENCIES;
            
            default -> EMPTY_DEPENDENCIES;
        };
    }
    
    // ========================================================================
    // 依赖创建辅助方法
    // ========================================================================
    
    /**
     * 创建 XZ 方向依赖（不包含自身）
     */
    @SuppressWarnings("unchecked")
    private static KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] createXZDependencies(
            SectionPos center, int radius, SectionGenerationStatus requiredStatus) {
        
        List<KeyStatusPair<SectionPos, SectionState, SectionGenContext>> deps = new ArrayList<>();
        
        for (int dx = -radius; dx <= radius; dx++) {
            for (int dz = -radius; dz <= radius; dz++) {
                if (dx == 0 && dz == 0) continue; // 跳过自身
                
                SectionPos neighbor = SectionPos.of(center.x() + dx, center.y(), center.z() + dz);
                deps.add(new KeyStatusPair<>(neighbor, requiredStatus));
            }
        }
        
        return deps.toArray(new KeyStatusPair[0]);
    }
    
    /**
     * 创建 Y 方向依赖（不包含自身）
     */
    @SuppressWarnings("unchecked")
    private static KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] createYDependencies(
            SectionPos center, int range, SectionGenerationStatus requiredStatus) {
        
        List<KeyStatusPair<SectionPos, SectionState, SectionGenContext>> deps = new ArrayList<>();
        
        for (int dy = -range; dy <= range; dy++) {
            if (dy == 0) continue; // 跳过自身
            
            SectionPos neighbor = SectionPos.of(center.x(), center.y() + dy, center.z());
            deps.add(new KeyStatusPair<>(neighbor, requiredStatus));
        }
        
        return deps.toArray(new KeyStatusPair[0]);
    }
    
    /**
     * 合并多个依赖数组
     */
    @SafeVarargs
    @SuppressWarnings("unchecked")
    private static KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] mergeDependencies(
            KeyStatusPair<SectionPos, SectionState, SectionGenContext>[]... arrays) {
        
        int totalSize = 0;
        for (var arr : arrays) {
            totalSize += arr.length;
        }
        
        KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] result = new KeyStatusPair[totalSize];
        int offset = 0;
        for (var arr : arrays) {
            System.arraycopy(arr, 0, result, offset, arr.length);
            offset += arr.length;
        }
        
        return result;
    }
    
    // ========================================================================
    // 状态转换方法
    // ========================================================================
    
    /**
     * 升级到此状态
     * 
     * 调用对应的生成任务执行器
     */
    @Override
    public Completable upgradeToThis(SectionGenContext context, Cancellable cancellable) {
        // 委托给 SectionTaskExecutor 执行具体的生成任务
        return Completable.defer(() -> {
            if (cancellable.isCancelled()) {
                return Completable.complete();
            }
            return SectionTaskExecutor.execute(context, this, cancellable);
        });
    }
    
    /**
     * 升级后处理
     */
    @Override
    public Completable postUpgradeToThis(SectionGenContext context) {
        return Completable.complete();
    }
    
    /**
     * 降级前处理
     */
    @Override
    public Completable preDowngradeFromThis(SectionGenContext context, Cancellable cancellable) {
        return Completable.complete();
    }
    
    /**
     * 从此状态降级
     */
    @Override
    public Completable downgradeFromThis(SectionGenContext context, Cancellable cancellable) {
        return Completable.complete();
    }
    
    // ========================================================================
    // 辅助方法
    // ========================================================================
    
    /**
     * 获取状态名称
     */
    public String getName() {
        return name;
    }
    
    /**
     * 获取对应的原版 ChunkStatus
     */
    public ChunkStatus getVanillaStatus() {
        return vanillaStatus;
    }
    
    /**
     * 检查是否已达到或超过指定状态
     */
    public boolean isOrAfter(SectionGenerationStatus other) {
        return this.ordinal >= other.ordinal;
    }
    
    /**
     * 检查是否在指定状态之前
     */
    public boolean isBefore(SectionGenerationStatus other) {
        return this.ordinal < other.ordinal;
    }
    
    /**
     * 获取下一个状态
     */
    public SectionGenerationStatus getNext() {
        int nextOrdinal = this.ordinal + 1;
        if (nextOrdinal >= ALL_STATUSES.length) {
            return FULL;
        }
        return ALL_STATUSES[nextOrdinal];
    }
    
    /**
     * 获取上一个状态
     */
    public SectionGenerationStatus getPrev() {
        int prevOrdinal = this.ordinal - 1;
        if (prevOrdinal < 0) {
            return EMPTY;
        }
        return ALL_STATUSES[prevOrdinal];
    }
    
    /**
     * 从索引获取状态
     */
    public static SectionGenerationStatus fromOrdinal(int ordinal) {
        if (ordinal < 0 || ordinal >= ALL_STATUSES.length) {
            return EMPTY;
        }
        return ALL_STATUSES[ordinal];
    }
    
    /**
     * 从原版 ChunkStatus 获取对应状态
     */
    public static SectionGenerationStatus fromVanillaStatus(ChunkStatus status) {
        if (status == null) return EMPTY;
        int index = status.getIndex();
        if (index < 0 || index >= ALL_STATUSES.length) {
            return EMPTY;
        }
        return ALL_STATUSES[index];
    }
    
    @Override
    public String toString() {
        return name;
    }
}
