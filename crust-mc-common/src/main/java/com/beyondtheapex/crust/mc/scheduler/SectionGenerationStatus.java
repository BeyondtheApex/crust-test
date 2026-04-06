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
 * 1. 11 个生成状态（BIOMES 已合并到 NOISE，与原版 ChunkStatus 对应）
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
    // BIOMES 已合并到 NOISE — GPU 一次性处理 biomes + noise，无需单独阶段
    public static final SectionGenerationStatus NOISE;
    public static final SectionGenerationStatus SURFACE;
    public static final SectionGenerationStatus CARVERS;
    public static final SectionGenerationStatus FEATURES;
    public static final SectionGenerationStatus INITIALIZE_LIGHT;
    public static final SectionGenerationStatus LIGHT;
    public static final SectionGenerationStatus SPAWN;
    public static final SectionGenerationStatus FULL;
    
    public static final SectionGenerationStatus[] ALL_STATUSES;

    /**
     * 预计算的 相对坐标 依赖模板。
     * RELATIVE_DEPS[ordinal] 存储 SectionPos.of(dx, 0, dz) 形式的偏移 + 目标状态。
     * getDependencies() 只做 center + 偏移翻译，避免每次重分配。
     */
    @SuppressWarnings("unchecked")
    private static final KeyStatusPair<SectionPos, SectionState, SectionGenContext>[][] RELATIVE_DEPS =
            new KeyStatusPair[11][];
    
    static {
        List<SectionGenerationStatus> statuses = new ArrayList<>();
        
        // 按顺序创建所有状态 (BIOMES 已合并到 NOISE)
        EMPTY = new SectionGenerationStatus(statuses.size(), "empty", ChunkStatus.EMPTY);
        statuses.add(EMPTY);
        
        STRUCTURE_STARTS = new SectionGenerationStatus(statuses.size(), "structure_starts", ChunkStatus.STRUCTURE_STARTS);
        statuses.add(STRUCTURE_STARTS);
        
        STRUCTURE_REFERENCES = new SectionGenerationStatus(statuses.size(), "structure_references", ChunkStatus.STRUCTURE_REFERENCES);
        statuses.add(STRUCTURE_REFERENCES);
        
        // NOISE 现在包含 biomes + noise (GPU 一起处理)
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

        // === 预计算相对依赖模板 ===
        // 使用 SectionPos.of(dx, 0, dz) 表示相对偏移
        // BIOMES 已合并到 NOISE: GPU 内部处理 biomes，无需 r=1 BIOMES 依赖
        for (int i = 0; i < ALL_STATUSES.length; i++) {
            RELATIVE_DEPS[i] = switch (i) {
                case 0, 1, 7, 10 -> EMPTY_DEPENDENCIES; // EMPTY, STRUCTURE_STARTS, INITIALIZE_LIGHT, FULL
                case 2 -> createRelativeXZDeps(8, STRUCTURE_STARTS); // STRUCTURE_REFERENCES
                case 3 -> createRelativeXZDeps(8, STRUCTURE_STARTS); // NOISE (GPU 处理 biomes+noise, 只需 struct starts)
                case 4 -> mergeRelativeDeps(createRelativeXZDeps(1, NOISE), createRelativeXZDeps(8, STRUCTURE_STARTS)); // SURFACE
                case 5 -> createRelativeXZDeps(8, STRUCTURE_STARTS); // CARVERS
                case 6 -> mergeRelativeDeps(createRelativeXZDeps(8, STRUCTURE_STARTS), createRelativeXZDeps(1, CARVERS)); // FEATURES
                case 8 -> createRelativeXZDeps(1, INITIALIZE_LIGHT); // LIGHT
                case 9 -> createRelativeXZDeps(1, NOISE); // SPAWN (原 BIOMES 改为 NOISE)
                default -> EMPTY_DEPENDENCIES;
            };
        }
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
     * 依赖规则 (BIOMES 已合并到 NOISE):
     * - NOISE: XZ r=8 需要 STRUCTURE_STARTS (GPU 内部处理 biomes+noise)
     * - SURFACE: XZ r=1 需要 NOISE + r=8 STRUCTURE_STARTS
     * - CARVERS: XZ r=8 需要 STRUCTURE_STARTS
     * - FEATURES: XZ r=8 STRUCTURE_STARTS + r=1 CARVERS
     * - LIGHT: XZ r=1 需要 INITIALIZE_LIGHT
     * - SPAWN: XZ r=1 需要 NOISE
     */
    @SuppressWarnings("unchecked")
    @Override
    public KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] getDependencies(
            ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder) {
        
        KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] template = RELATIVE_DEPS[this.ordinal];
        if (template.length == 0) return EMPTY_DEPENDENCIES;
        
        // 将相对偏移翻译为绝对坐标
        SectionPos center = holder.getKey();
        KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] result = new KeyStatusPair[template.length];
        for (int i = 0; i < template.length; i++) {
            SectionPos rel = template[i].key();
            result[i] = new KeyStatusPair<>(
                    SectionPos.of(center.x() + rel.x(), center.y(), center.z() + rel.z()),
                    template[i].status());
        }
        return result;
    }

    /**
     * 依赖是纯位置确定的（不依赖运行时状态），toAdd 恒为空。
     */
    @SuppressWarnings("unchecked")
    @Override
    public KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] getDependenciesToAdd(
            ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder) {
        return EMPTY_DEPENDENCIES;
    }

    /**
     * 依赖是纯位置确定的（不依赖运行时状态），toRemove 恒为空。
     */
    @SuppressWarnings("unchecked")
    @Override
    public KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] getDependenciesToRemove(
            ItemHolder<SectionPos, SectionState, SectionGenContext, ?> holder) {
        return EMPTY_DEPENDENCIES;
    }
    
    // ========================================================================
    // 依赖创建辅助方法
    // ========================================================================
    
    /**
     * 创建 XZ 方向的相对依赖模板（偏移坐标, 不含自身）
     */
    @SuppressWarnings("unchecked")
    private static KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] createRelativeXZDeps(
            int radius, SectionGenerationStatus requiredStatus) {
        
        int side = 2 * radius + 1;
        int count = side * side - 1; // 排除 (0,0)
        KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] deps = new KeyStatusPair[count];
        int idx = 0;
        
        for (int dx = -radius; dx <= radius; dx++) {
            for (int dz = -radius; dz <= radius; dz++) {
                if (dx == 0 && dz == 0) continue;
                deps[idx++] = new KeyStatusPair<>(SectionPos.of(dx, 0, dz), requiredStatus);
            }
        }
        
        return deps;
    }

    /**
     * 合并多个相对依赖模板
     */
    @SafeVarargs
    @SuppressWarnings("unchecked")
    private static KeyStatusPair<SectionPos, SectionState, SectionGenContext>[] mergeRelativeDeps(
            KeyStatusPair<SectionPos, SectionState, SectionGenContext>[]... arrays) {
        
        int totalSize = 0;
        for (var arr : arrays) totalSize += arr.length;
        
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
     * 
     * 注意: 原版 BIOMES(3) 和 NOISE(4) 都映射到我们的 NOISE（已合并）
     */
    public static SectionGenerationStatus fromVanillaStatus(ChunkStatus status) {
        if (status == null) return EMPTY;
        int index = status.getIndex();
        return switch (index) {
            case 0 -> EMPTY;
            case 1 -> STRUCTURE_STARTS;
            case 2 -> STRUCTURE_REFERENCES;
            case 3, 4 -> NOISE;           // vanilla BIOMES + NOISE → merged NOISE
            case 5 -> SURFACE;
            case 6 -> CARVERS;
            case 7 -> FEATURES;
            case 8 -> INITIALIZE_LIGHT;
            case 9 -> LIGHT;
            case 10 -> SPAWN;
            case 11 -> FULL;
            default -> EMPTY;
        };
    }
    
    @Override
    public String toString() {
        return name;
    }
}
