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
        
        // 获取 C++ Section 的数据指针
        this.ba_crust$dataPtr = CrustNative.getSectionDataPtr(worldId, sectionX, sectionY, sectionZ);
        
        // 创建 MemorySegment 用于直接访问
        if (this.ba_crust$dataPtr != 0L) {
            this.ba_crust$dataSegment = CrustMemory.fromAddress(this.ba_crust$dataPtr);
        }
        
        // 获取 Section 对象指针（用于 FFM 直接读取计数器）
        this.ba_crust$sectionObject = CrustNative.getSectionObject(worldId, sectionX, sectionY, sectionZ);
        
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
    
    // ========================================================================
    // 方块写入拦截 - 写入 C++ 核心，维护计数器
    // ========================================================================
    
    /**
     * 拦截 setBlockState - 写入 C++ 内存，同时更新计数器
     * 
     * 【重要】必须手动更新 nonEmptyBlockCount、tickingBlockCount、tickingFluidCount
     * 否则 hasOnlyAir() 会返回错误结果，导致世界生成跳过某些区块
     */
    @Inject(method = "setBlockState(IIILnet/minecraft/world/level/block/state/BlockState;Z)Lnet/minecraft/world/level/block/state/BlockState;", 
            at = @At("HEAD"), cancellable = true)
    private void onSetBlockState(int x, int y, int z, BlockState state, boolean useLocks,
                                  CallbackInfoReturnable<BlockState> cir) {
        if (!ba_crust$isBound()) {
            return;
        }
        
        // 读取旧状态
        int oldBlockStateId = CrustMemory.readBlockId(ba_crust$dataSegment, x, y, z);
        BlockState oldState = Block.stateById(oldBlockStateId);
        
        // 写入新状态到 C++ 内存
        int newBlockStateId = Block.getId(state);
        CrustMemory.writeBlockId(ba_crust$dataSegment, x, y, z, newBlockStateId);
        
        // 【关键】手动更新计数器 - 复制原版 setBlockState 的逻辑
        // 处理旧状态
        if (!oldState.isEmpty()) {
            this.nonEmptyBlockCount--;
            if (oldState.isRandomlyTicking()) {
                this.tickingBlockCount--;
            }
        }
        if (!oldState.getFluidState().isEmpty()) {
            this.tickingFluidCount--;
        }
        
        // 处理新状态
        if (!state.isEmpty()) {
            this.nonEmptyBlockCount++;
            if (state.isRandomlyTicking()) {
                this.tickingBlockCount++;
            }
        }
        if (!state.getFluidState().isEmpty()) {
            this.tickingFluidCount++;
        }
        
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
     * 内存布局（C++ Section 结构体开头）：
     *   偏移 0x00: nonEmptyBlockCount (uint16_t)
     *   偏移 0x02: tickingBlockCount  (uint16_t)
     *   偏移 0x04: tickingFluidCount  (uint16_t)
     *   偏移 0x06: padding            (uint16_t)
     * 
     * 优点：
     * - 零 JNI 开销（FFM 直接内存读取）
     * - 减少函数调用（避免通过 C API）
     * - C++ 自动维护计数器（Section::setBlock 内部更新）
     */
    @Unique
    public void ba_crust$syncCountersFromCore() {
        if (ba_crust$sectionObject == null || ba_crust$sectionObject.address() == 0L) {
            return;
        }
        
        try {
            // 直接读取 Section 结构体开头的计数器字段
            this.nonEmptyBlockCount = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, 0x00);
            this.tickingBlockCount  = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, 0x02);
            this.tickingFluidCount  = ba_crust$sectionObject.get(java.lang.foreign.ValueLayout.JAVA_SHORT, 0x04);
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
}
