package com.beyondtheapex.crust.mixin;

import com.beyondtheapex.crust.Crust;
import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.native_bridge.CrustMemory;
import com.beyondtheapex.crust.native_bridge.CrustNative;
import net.minecraft.network.FriendlyByteBuf;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.Blocks;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainer;
import org.spongepowered.asm.mixin.Final;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Mutable;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.lang.foreign.MemorySegment;

/**
 * LevelChunkSection Mixin - 核心数据拦截层
 * 
 * 这是最底层的数据拦截点。所有方块数据的读写最终都会经过这里。
 * 
 * 设计原则：
 * - C++ 核心是唯一的数据源
 * - 使用直接内存访问替代 JNI 函数调用
 * - 惰性同步策略：只在渲染/网络包需要时同步到原版 PalettedContainer
 * 
 * 性能优化：
 * - 持有 C++ Section 的 blocks_ 指针，避免每次调用都查哈希表
 * - 使用 FFM MemorySegment 直接内存读写，零 JNI 开销
 */
@Mixin(LevelChunkSection.class)
public abstract class LevelChunkSectionMixin implements ICrustSection {
    
    @Shadow @Final @Mutable
    private PalettedContainer<BlockState> states;
    
    // Shadow biomes 容器 - 生物群系数据（需要拦截读写）
    @Shadow @Mutable
    private net.minecraft.world.level.chunk.PalettedContainerRO<net.minecraft.core.Holder<net.minecraft.world.level.biome.Biome>> biomes;
    
    // Shadow 计数器字段 - 必须手动更新以保持世界生成逻辑正常
    @Shadow
    private short nonEmptyBlockCount;
    
    @Shadow
    private short tickingBlockCount;
    
    @Shadow
    private short tickingFluidCount;
    
    // ========================================================================
    // Crust 注入字段 - 由 ChunkAccessMixin 在创建时设置
    // ========================================================================
    
    /** C++ Section 的 blocks_ 数据指针 (直接内存地址) */
    @Unique
    private long ba_crust$dataPtr = 0L;
    
    /** 缓存的 MemorySegment (避免每次调用都创建) */
    @Unique
    private MemorySegment ba_crust$dataSegment = null;
    
    /** C++ Section 对象指针（用于直接读取计数器，偏移量固定）*/
    @Unique
    private MemorySegment ba_crust$sectionObject = null;
    
    /** 世界 ID (用于 C API 调用) */
    @Unique
    private int ba_crust$worldId;
    
    /** 脏标记：当 C++ 数据变更后需要同步到原版容器 */
    @Unique
    private boolean ba_crust$dirty = true;
    
    /** Biome 脏标记：C++ biome 数据变更后需要同步到原版容器 */
    @Unique
    private boolean ba_crust$biomeDirty = false;
    
    /** 已释放标记：防止访问已卸载的 C++ 内存 */
    @Unique
    private volatile boolean ba_crust$released = false;
    
    /** Section 坐标 (用于日志和调试) */
    @Unique
    private int ba_crust$sectionX;
    @Unique
    private int ba_crust$sectionY;
    @Unique
    private int ba_crust$sectionZ;
    
    /** C++ Section 句柄（用于 setBlock 调用，自动更新 C++ 计数器）*/
    @Unique
    private int ba_crust$sectionHandle = -1;
    
    /** Biome ID 映射（用于 Biome ID <-> Holder 转换）*/
    @Unique
    private net.minecraft.core.IdMap<net.minecraft.core.Holder<net.minecraft.world.level.biome.Biome>> ba_crust$biomeIdMap = null;
    
    // ========================================================================
    // 绑定方法 - 由 ChunkAccessMixin 调用
    // ========================================================================
    
    /**
     * 绑定此 Section 到 C++ 核心
     * @param worldId 世界 ID
     * @param sectionX Section X 坐标
     * @param sectionY Section Y 坐标  
     * @param sectionZ Section Z 坐标
     */
    @Unique
    @Override
    public void ba_crust$bind(int worldId, int sectionX, int sectionY, int sectionZ) {
        this.ba_crust$worldId = worldId;
        this.ba_crust$sectionX = sectionX;
        this.ba_crust$sectionY = sectionY;
        this.ba_crust$sectionZ = sectionZ;
        
        // 获取 C++ SectionData 指针（返回完整 12KB 结构）
        // 新 API: getSectionData 返回 MemorySegment
        this.ba_crust$dataSegment = CrustNative.getSectionData(worldId, sectionX, sectionY, sectionZ);
        this.ba_crust$dataPtr = (this.ba_crust$dataSegment != null) ? this.ba_crust$dataSegment.address() : 0L;
        
        // sectionObject 现在指向同一个 SectionData（不再需要单独调用）
        this.ba_crust$sectionObject = this.ba_crust$dataSegment;
        
        // 获取 Section 句柄（用于 setBlock，会触发 C++ 计数器更新）
        this.ba_crust$sectionHandle = CrustNative.getSectionHandle(worldId, sectionX, sectionY, sectionZ);
        
        // 重置释放标记
        this.ba_crust$released = false;
        
        // 【重要】绑定时 C++ 数据是空的（全 0 = 空气）
        // 不要在这里 syncToVanilla，否则会覆盖原版容器中的数据
        // 等世界生成器写入数据后，getStates() 被调用时再惰性同步
        this.ba_crust$dirty = true;
    }
    
    /**
     * 检查是否已绑定到有效的 C++ 数据
     */
    @Unique
    @Override
    public boolean ba_crust$isBound() {
        return ba_crust$dataSegment != null && !ba_crust$released;
    }
    
    /**
     * 释放 Section，使其不再访问 C++ 内存
     * 在区块卸载时调用，防止悬垂指针
     */
    @Unique
    @Override
    public void ba_crust$release() {
        this.ba_crust$released = true;
        this.ba_crust$dataSegment = null;
        this.ba_crust$dataPtr = 0L;
        this.ba_crust$biomeIdMap = null;
    }
    
    /**
     * 设置 Biome 注册表 ID 映射（用于 Biome ID <-> Holder 转换）
     * @param biomeHolderIdMap Biome 的 ID 映射
     */
    @Unique
    @Override
    public void ba_crust$setBiomeIdMap(net.minecraft.core.IdMap<net.minecraft.core.Holder<net.minecraft.world.level.biome.Biome>> biomeHolderIdMap) {
        this.ba_crust$biomeIdMap = biomeHolderIdMap;
    }
    
    /**
     * 将原版 PalettedContainer biome 数据同步到 C++
     */
    @Unique
    @Override
    public void ba_crust$syncBiomesToCpp() {
        if (!ba_crust$isBound() || ba_crust$biomeIdMap == null || biomes == null) {
            return;
        }
        
        // 遍历所有 64 个 biome 采样点 (4x4x4)
        for (int y = 0; y < 4; y++) {
            for (int z = 0; z < 4; z++) {
                for (int x = 0; x < 4; x++) {
                    var biomeHolder = biomes.get(x, y, z);
                    int biomeId = ba_crust$biomeIdMap.getId(biomeHolder);
                    CrustNative.setSectionBiome(ba_crust$dataSegment, x, y, z, (short) biomeId);
                }
            }
        }
        
        ba_crust$biomeDirty = false;
    }
    
    // ========================================================================
    // Biome 读取拦截 - 从 C++ 内存读取
    // ========================================================================
    
    /**
     * 拦截 getNoiseBiome - 直接从 C++ 内存读取
     * 
     * 注意：x, y, z 是 4x4x4 网格坐标 (0-3)
     */
    @Inject(method = "getNoiseBiome", at = @At("HEAD"), cancellable = true)
    private void onGetNoiseBiome(int x, int y, int z, 
            CallbackInfoReturnable<net.minecraft.core.Holder<net.minecraft.world.level.biome.Biome>> cir) {
        if (!ba_crust$isBound() || ba_crust$biomeIdMap == null) {
            return;
        }
        
        // 从 C++ 读取 biome ID
        short biomeId = CrustNative.getSectionBiome(ba_crust$dataSegment, x, y, z);
        
        // 转换为 Holder<Biome>
        var biomeHolder = ba_crust$biomeIdMap.byId(biomeId);
        if (biomeHolder != null) {
            cir.setReturnValue(biomeHolder);
        }
        // 如果 biomeId 无效，让原版逻辑处理
    }
    
    /**
     * 【完全接管】fillBiomesFromNoise - 直接写入 C++，绕过 PalettedContainer
     * 
     * 设计理念：C++ 是唯一数据源，不依赖原版 PalettedContainer
     */
    @Inject(method = "fillBiomesFromNoise", at = @At("HEAD"), cancellable = true)
    private void onFillBiomesFromNoise(net.minecraft.world.level.biome.BiomeResolver biomeResolver, 
            net.minecraft.world.level.biome.Climate.Sampler climateSampler, 
            int x, int y, int z, CallbackInfo ci) {
        if (!ba_crust$isBound() || ba_crust$biomeIdMap == null) {
            return;
        }
        
        // 直接写入 C++，完全绕过原版 PalettedContainer
        for (int j = 0; j < 4; j++) {     // Y
            for (int k = 0; k < 4; k++) { // Z
                for (int l = 0; l < 4; l++) { // X
                    // 从 BiomeResolver 获取 biome
                    var biomeHolder = biomeResolver.getNoiseBiome(x + l, y + j, z + k, climateSampler);
                    int biomeId = ba_crust$biomeIdMap.getId(biomeHolder);
                    
                    // 直接写入 C++ 内存
                    CrustNative.setSectionBiome(ba_crust$dataSegment, l, j, k, (short) biomeId);
                }
            }
        }
        
        // 标记 biome 需要同步到原版容器（惰性同步，给 getBiomes 用）
        ba_crust$biomeDirty = true;
        
        // 取消原版调用
        ci.cancel();
    }
    
    /**
     * 拦截 readBiomes - 网络反序列化
     * 
     * 这里需要让原版反序列化到 PalettedContainer，然后同步到 C++
     * 因为网络包格式是原版的 PalettedContainer 格式
     */
    @Inject(method = "readBiomes", at = @At("RETURN"))
    private void onReadBiomesReturn(FriendlyByteBuf buffer, CallbackInfo ci) {
        if (!ba_crust$isBound() || ba_crust$biomeIdMap == null) {
            return;
        }
        
        // 反序列化后，将 PalettedContainer 的新数据写入 C++
        ba_crust$syncBiomesToCpp();
    }
    
    // ========================================================================
    // Biome 容器访问拦截 - 惰性同步（给序列化/网络包用）
    // ========================================================================
    
    /**
     * 拦截 getBiomes - 在返回前同步 C++ 数据到原版容器
     * 
     * 只有序列化/网络包需要调用 getBiomes，普通读取走 getNoiseBiome
     */
    @Inject(method = "getBiomes", at = @At("HEAD"))
    private void onGetBiomes(CallbackInfoReturnable<net.minecraft.world.level.chunk.PalettedContainerRO<net.minecraft.core.Holder<net.minecraft.world.level.biome.Biome>>> cir) {
        if (!ba_crust$isBound() || !ba_crust$biomeDirty || ba_crust$biomeIdMap == null) {
            return;
        }
        
        // 同步 C++ biome 数据到原版 PalettedContainer
        ba_crust$syncBiomesToVanilla();
    }
    
    /**
     * 将 C++ Section biome 数据同步到原版 PalettedContainer
     */
    @Unique
    private void ba_crust$syncBiomesToVanilla() {
        if (ba_crust$dataSegment == null || biomes == null || ba_crust$biomeIdMap == null) {
            return;
        }
        
        // 需要创建可写的容器
        var writableBiomes = biomes.recreate();
        
        // 遍历所有 64 个 biome 采样点 (4x4x4)
        for (int y = 0; y < 4; y++) {
            for (int z = 0; z < 4; z++) {
                for (int x = 0; x < 4; x++) {
                    short biomeId = CrustNative.getSectionBiome(ba_crust$dataSegment, x, y, z);
                    var biomeHolder = ba_crust$biomeIdMap.byId(biomeId);
                    if (biomeHolder != null) {
                        writableBiomes.getAndSetUnchecked(x, y, z, biomeHolder);
                    }
                }
            }
        }
        
        this.biomes = writableBiomes;
        this.ba_crust$biomeDirty = false;
    }
    
    // ========================================================================
    // 方块读取拦截 - 零 JNI 开销的直接内存访问
    // ========================================================================
    
    /**
     * 拦截 getBlockState - 直接从 C++ 内存读取
     */
    @Inject(method = "getBlockState", at = @At("HEAD"), cancellable = true)
    private void onGetBlockState(int x, int y, int z, CallbackInfoReturnable<BlockState> cir) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 直接内存读取，零 JNI 开销
        int blockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, x, y, z);
        BlockState state = Block.stateById(blockStateId);
        
        cir.setReturnValue(state);
    }
    
    /**
     * 拦截 getFluidState - 直接从 C++ 内存读取
     * 
     * 【关键修复】原版 getFluidState 直接访问 this.states，绕过了 getBlockState()
     * 必须同时拦截此方法，否则流体 tick 系统会读到旧数据导致流动失效
     */
    @Inject(method = "getFluidState", at = @At("HEAD"), cancellable = true)
    private void onGetFluidState(int x, int y, int z, CallbackInfoReturnable<net.minecraft.world.level.material.FluidState> cir) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 直接从 C++ 内存读取方块状态，然后获取流体状态
        int blockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, x, y, z);
        BlockState state = Block.stateById(blockStateId);
        
        cir.setReturnValue(state.getFluidState());
    }
    
    // ========================================================================
    // 方块写入拦截 - 调用 C++ setBlock（自动更新计数器）
    // ========================================================================
    
    /**
     * 拦截 setBlockState - 直接写入 C++ 内存 + 增量更新计数器
     * 
     * - 直接通过 FFM 写入 C++ Section 内存
     * - 调用 C API 增量更新 LODHeader 计数器并同步 nonEmptyMask
     * - 跳过完整 C++ setBlock() 调用的开销
     * 
     * 设计理念：C++ 是唯一数据源
     * - 数据存储在 C++ Section 内存中
     * - LODHeader 计数器由 C++ BlockStateRegistry 属性决定
     * - ChunkColumn 的 nonEmptyMask_ 与计数器联动更新
     */
    @Inject(method = "setBlockState(IIILnet/minecraft/world/level/block/state/BlockState;Z)Lnet/minecraft/world/level/block/state/BlockState;", 
            at = @At("HEAD"), cancellable = true)
    private void onSetBlockState(int x, int y, int z, BlockState state, boolean useLocks,
                                  CallbackInfoReturnable<BlockState> cir) {
        if (!ba_crust$isBound() || ba_crust$sectionHandle < 0) {
            return;
        }
        
        // 读取旧状态
        int oldBlockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, x, y, z);
        BlockState oldState = Block.stateById(oldBlockStateId);
        
        // 如果状态相同，跳过写入
        int newBlockStateId = Block.getId(state);
        if (oldBlockStateId == newBlockStateId) {
            cir.setReturnValue(oldState);
            return;
        }
        
        // 1. 直接写入 C++ 内存
        CrustMemory.writeBlockId(ba_crust$dataSegment, x, y, z, newBlockStateId);
        
        // 2. 增量更新 LODHeader 计数器并同步 nonEmptyMask
        //    使用新 API：同时更新计数器和 ChunkColumn 的 nonEmptyMask_
        CrustNative.updateCountersAndMask(ba_crust$worldId, 
            ba_crust$sectionX, ba_crust$sectionY, ba_crust$sectionZ,
            (short) oldBlockStateId, (short) newBlockStateId);
        
        // 3. 更新高度图 (由 C++ 核心处理所有高度图类型)
        int worldY = (ba_crust$sectionY << 4) | y;
        CrustNative.updateHeight(ba_crust$worldId, 
            (ba_crust$sectionX << 4) | x, worldY, (ba_crust$sectionZ << 4) | z, 
            (short) newBlockStateId);
        
        // 4. 从 C++ 同步计数器到 Java 字段（给 hasOnlyAir/isRandomlyTicking 使用）
        ba_crust$syncCountersFromCore();
        
        // 标记脏，下次 getStates() 时需要同步
        this.ba_crust$dirty = true;
        
        // 取消原版调用，返回旧状态
        cir.setReturnValue(oldState);
    }
    
    // ========================================================================
    // getStates() 惰性同步 - 确保渲染/网络包获取正确数据
    // ========================================================================
    
    /**
     * 拦截 getStates - 在返回 PalettedContainer 前同步 C++ 数据
     * 
     * 用途：
     * - ChunkBuilder 渲染：遍历 PalettedContainer 生成网格
     * - ClientboundLevelChunkPacketData：序列化发送给客户端
     * - 光照引擎：读取方块数据计算光照
     * 
     * 惰性同步策略：
     * - 只在数据变脏且有人请求 getStates() 时同步
     * - 将 C++ 内存中的 4096 个方块写入原版 PalettedContainer
     */
    @Inject(method = "getStates", at = @At("HEAD"))
    private void onGetStates(CallbackInfoReturnable<PalettedContainer<BlockState>> cir) {
        if (!ba_crust$isBound() || !ba_crust$dirty) {
            return;
        }
        
        // 同步 C++ 数据到原版 PalettedContainer
        ba_crust$syncToVanilla();
        ba_crust$dirty = false;
    }
    
    /**
     * 拦截 getSerializedSize - 在计算序列化大小前同步 C++ 数据
     * 
     * 【关键】缓冲区大小在 write() 之前计算！
     * 如果 syncToVanilla 改变了 PalettedContainer 的内容，
     * 大小可能会增加，导致缓冲区溢出
     */
    @Inject(method = "getSerializedSize", at = @At("HEAD"))
    private void onGetSerializedSize(CallbackInfoReturnable<Integer> cir) {
        if (!ba_crust$isBound() || !ba_crust$dirty) {
            return;
        }
        
        // 同步 C++ 数据到原版 PalettedContainer
        ba_crust$syncToVanilla();
        ba_crust$dirty = false;
    }
    
    /**
     * 拦截 write - 在网络序列化前同步 C++ 数据
     * 
     * 【关键】网络包不会调用 getStates()，而是直接调用 write()
     * 必须在这里触发同步，否则客户端收到的是旧数据
     */
    @Inject(method = "write", at = @At("HEAD"))
    private void onWrite(FriendlyByteBuf buffer, CallbackInfo ci) {
        if (!ba_crust$isBound() || !ba_crust$dirty) {
            return;
        }
        
        // 同步 C++ 数据到原版 PalettedContainer
        ba_crust$syncToVanilla();
        ba_crust$dirty = false;
    }
    
    /**
     * 将 C++ Section 数据同步到原版 PalettedContainer
     * 
     * 优化策略：
     * - 使用直接内存批量读取而非 4096 次函数调用
     * - 索引计算: index = (y << 8) | (z << 4) | x
     */
    @Unique
    private void ba_crust$syncToVanilla() {
        if (ba_crust$dataSegment == null || states == null) {
            return;
        }
        
        // 批量读取所有方块数据（零 JNI 开销）
        // 内存访问比函数调用快，这里一次性读取整个 Section
        
        // 遍历所有 4096 个方块，写入原版容器
        // 索引顺序: Y 外层，Z 中层，X 内层
        for (int y = 0; y < 16; y++) {
            int yOffset = y << 8;  // y * 256
            for (int z = 0; z < 16; z++) {
                int yzOffset = yOffset | (z << 4);  // y * 256 + z * 16
                for (int x = 0; x < 16; x++) {
                    int index = yzOffset | x;
                    int blockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, index);
                    BlockState state = Block.stateById(blockStateId);
                    if (state == null) {
                        state = Blocks.AIR.defaultBlockState();
                    }
                    states.getAndSetUnchecked(x, y, z, state);
                }
            }
        }
    }
    
    // ========================================================================
    // FFM 直接内存访问（性能优化）
    // ========================================================================
    
    /**
     * 【性能优化】使用 FFM 直接读取 C++ Section 计数器
     * 
     * 【性能优化】使用 FFM 直接读取 C++ Section 计数器
     * 
     * SectionHeader 内存布局 (64 字节对齐):
     *   [0x00] LODHeader (12 字节)
     *     ├─ 偏移 0x00: dominant_block_id (uint16_t) - 主导方块 ID
     *     ├─ 偏移 0x02: nonEmptyCount     (uint16_t) - 非空方块计数
     *     ├─ 偏移 0x04: tickingCount      (uint16_t) - 需要 tick 的方块计数
     *     ├─ 偏移 0x06: fluidCount        (uint16_t) - 流体方块计数
     *     ├─ 偏移 0x08: average_light     (uint8_t)  - 平均光照
     *     ├─ 偏移 0x09: physics_mask      (uint8_t)  - 物理掩码
     *     ├─ 偏移 0x0A: roughness         (uint8_t)  - 地形粗糙度
     *     └─ 偏移 0x0B: padding           (uint8_t)  - 对齐填充
     *   [0x0C] state              (1 字节)  - SectionState
     *   [0x0D] flags              (1 字节)  - 标志位
     *   [0x0E] biome_palette_size (2 字节)  - 生物群系调色板大小
     *   [0x10] complex_id         (4 字节)  - 复杂数据索引
     *   [0x24] version            (4 字节)  - 乐观并发版本号 (atomic)
     *   [0x28] dominant_biome_id  (2 字节)  - 主导生物群系 ID
     * 
     * 优点：
     * - 零 JNI 开销（FFM 直接内存读取）
     * - 减少函数调用（避免通过 C API）
     * - C++ 自动维护计数器（Section::setBlock 内部更新 LODHeader）
     */
    @Unique
    public void ba_crust$syncCountersFromCore() {
        if (ba_crust$sectionObject == null || ba_crust$sectionObject.address() == 0L) {
            return;
        }
        
        try {
            // 使用 CrustMemory 中定义的常量偏移量读取 Section.LODHeader 计数器
            this.nonEmptyBlockCount = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_NON_EMPTY_COUNT);
            this.tickingBlockCount  = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_TICKING_COUNT);
            this.tickingFluidCount  = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, CrustMemory.SECTION_OFFSET_FLUID_COUNT);
        } catch (Exception e) {
            Crust.LOGGER.warn("[Crust] Failed to sync counters via FFM: {}", e.getMessage());
            
            // 回退：使用 C API（兼容旧方式）
            this.nonEmptyBlockCount = CrustNative.getSectionNonEmptyCount(ba_crust$worldId, ba_crust$sectionX, ba_crust$sectionY, ba_crust$sectionZ);
            this.tickingBlockCount  = CrustNative.getSectionTickingCount(ba_crust$worldId, ba_crust$sectionX, ba_crust$sectionY, ba_crust$sectionZ);
            this.tickingFluidCount  = CrustNative.getSectionFluidCount(ba_crust$worldId, ba_crust$sectionX, ba_crust$sectionY, ba_crust$sectionZ);
        }
    }
    
    // ========================================================================
    // 其他辅助方法
    // ========================================================================
    
    /**
     * 强制标记为脏（外部可调用）
     */
    @Unique
    public void ba_crust$markDirty() {
        this.ba_crust$dirty = true;
    }
    
    /**
     * 获取数据指针（用于调试）
     */
    @Unique
    public long ba_crust$getDataPtr() {
        return this.ba_crust$dataPtr;
    }
    
    // ========================================================================
    // 拦截绕过 getBlockState 直接访问 states 的方法
    // ========================================================================
    
    /**
     * 拦截 recalcBlockCounts - 在重新计算计数器前同步 C++ 数据
     * 
     * 【关键】原版 recalcBlockCounts 直接遍历 states.count()，
     * 不经过 getBlockState()，会读取到 PalettedContainer 中的旧数据
     * 【完全接管】recalcBlockCounts - 从 C++ 读取计数器，不遍历 PalettedContainer
     * 
     * 设计理念：C++ 是唯一数据源，计数器由 C++ 维护
     * 在 C++ Section::setBlock() 中会自动更新 LODHeader 中的计数器
     */
    @Inject(method = "recalcBlockCounts", at = @At("HEAD"), cancellable = true)
    private void onRecalcBlockCounts(CallbackInfo ci) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 直接从 C++ 读取计数器，完全跳过原版遍历 states
        ba_crust$syncCountersFromCore();
        
        // 取消原版调用
        ci.cancel();
    }
    
    /**
     * 【完全接管】maybeHas - 直接遍历 C++ 内存检查
     * 
     * 设计理念：C++ 是唯一数据源，不依赖 PalettedContainer
     */
    @Inject(method = "maybeHas", at = @At("HEAD"), cancellable = true)
    private void onMaybeHas(java.util.function.Predicate<BlockState> predicate, 
                            CallbackInfoReturnable<Boolean> cir) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 直接遍历 C++ 内存检查是否存在匹配的方块
        // 使用 Set 避免重复检查相同 blockStateId
        java.util.Set<Integer> checkedIds = new java.util.HashSet<>();
        
        for (int i = 0; i < 4096; i++) {
            int blockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, i);
            
            // 跳过已检查过的 ID
            if (checkedIds.contains(blockStateId)) {
                continue;
            }
            checkedIds.add(blockStateId);
            
            BlockState state = Block.stateById(blockStateId);
            if (predicate.test(state)) {
                cir.setReturnValue(true);
                return;
            }
        }
        
        cir.setReturnValue(false);
    }
    
    /**
     * 拦截 read - 网络/存储数据反序列化
     * 
     * 【关键】read 会覆盖 states 和 biomes 内容，我们需要将新数据写回 C++
     */
    @Inject(method = "read", at = @At("RETURN"))
    private void onReadReturn(FriendlyByteBuf buffer, CallbackInfo ci) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 反序列化后，将 PalettedContainer 的新数据写回 C++
        ba_crust$syncFromVanilla();
        
        // 同步 biome 数据到 C++
        if (ba_crust$biomeIdMap != null) {
            ba_crust$syncBiomesToCpp();
        }
    }
    
    /**
     * 将原版 PalettedContainer 数据同步到 C++
     * 用于处理 read() 反序列化后的数据
     */
    @Unique
    private void ba_crust$syncFromVanilla() {
        if (ba_crust$dataSegment == null || states == null) {
            return;
        }
        
        // 遍历所有 4096 个方块，从原版容器读取写入 C++
        for (int y = 0; y < 16; y++) {
            for (int z = 0; z < 16; z++) {
                for (int x = 0; x < 16; x++) {
                    BlockState state = states.get(x, y, z);
                    int blockStateId = Block.getId(state);
                    CrustMemory.writeBlockId(ba_crust$dataSegment, x, y, z, blockStateId);
                }
            }
        }
        
        // 数据已同步，不需要再同步回 PalettedContainer
        this.ba_crust$dirty = false;
    }
}
