package com.beyondtheapex.crust.mixin.server;

import com.beyondtheapex.crust.api.ICrustSection;
import com.beyondtheapex.crust.core.SectionCore;
import net.minecraft.core.Holder;
import net.minecraft.core.IdMap;
import net.minecraft.network.FriendlyByteBuf;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.BiomeResolver;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.chunk.LevelChunkSection;
import net.minecraft.world.level.chunk.PalettedContainerRO;
import net.minecraft.world.level.material.FluidState;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.Shadow;
import org.spongepowered.asm.mixin.Unique;
import org.spongepowered.asm.mixin.injection.At;
import org.spongepowered.asm.mixin.injection.Inject;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfo;
import org.spongepowered.asm.mixin.injection.callback.CallbackInfoReturnable;

import java.lang.foreign.MemorySegment;

/**
 * LevelChunkSection Mixin - 服务端拦截层
 * 
 * 只负责拦截方法调用，业务逻辑委托给 SectionCore
 */
@SuppressWarnings("preview")
@Mixin(LevelChunkSection.class)
public abstract class LevelChunkSectionMixin implements ICrustSection {
    
    // Shadow 计数器字段
    @Shadow private short nonEmptyBlockCount;
    @Shadow private short tickingBlockCount;
    @Shadow private short tickingFluidCount;
    
    @Unique
    private final SectionCore ba_crust$core = new SectionCore();
    
    // ========================================================================
    // ICrustSection 接口实现 - 委托给 Core
    // ========================================================================
    
    @Override
    public void ba_crust$bindDirectWithCoords(MemorySegment columnPtr, MemorySegment sectionPtr, int worldId, int sx, int sy, int sz) {
        ba_crust$core.bindDirectWithCoords(columnPtr, sectionPtr, worldId, sx, sy, sz);
    }
    
    @Override
    public void ba_crust$bindDirect(MemorySegment sectionPtr) {
        ba_crust$core.bindDirect(sectionPtr);
    }
    
    @Override
    public boolean ba_crust$isBound() {
        return ba_crust$core.isBound();
    }
    
    @Override
    public void ba_crust$release() {
        ba_crust$core.release();
    }
    
    @Override
    public void ba_crust$setBiomeIdMap(IdMap<Holder<Biome>> biomeHolderIdMap) {
        ba_crust$core.setBiomeIdMap(biomeHolderIdMap);
    }
    
    @Override
    public void ba_crust$syncBiomesToCpp() {
        ba_crust$core.syncBiomesToCpp();
    }
    
    @Override
    public void ba_crust$syncCountersFromCore() {
        short[] counters = ba_crust$core.syncCountersFromCore();
        if (counters != null && counters.length >= 3) {
            this.nonEmptyBlockCount = counters[0];
            this.tickingBlockCount = counters[1];
            this.tickingFluidCount = counters[2];
        }
    }
    
    @Override
    public MemorySegment ba_crust$getDirectPointer() {
        return ba_crust$core.getDirectPointer();
    }
    
    @Override
    public int ba_crust$getWorldId() {
        return ba_crust$core.getWorldId();
    }
    
    @Override
    public int[] ba_crust$getCoords() {
        return ba_crust$core.getCoords();
    }
    
    // ========================================================================
    // 方块读取拦截
    // ========================================================================
    
    @Inject(method = "getBlockState", at = @At("HEAD"), cancellable = true)
    private void onGetBlockState(int x, int y, int z, CallbackInfoReturnable<BlockState> cir) {
        BlockState result = ba_crust$core.getBlockState(x, y, z);
        if (result != null) cir.setReturnValue(result);
    }
    
    @Inject(method = "getFluidState", at = @At("HEAD"), cancellable = true)
    private void onGetFluidState(int x, int y, int z, CallbackInfoReturnable<FluidState> cir) {
        FluidState result = ba_crust$core.getFluidState(x, y, z);
        if (result != null) cir.setReturnValue(result);
    }
    
    // ========================================================================
    // 方块写入拦截
    // ========================================================================
    
    @Inject(method = "setBlockState(IIILnet/minecraft/world/level/block/state/BlockState;Z)Lnet/minecraft/world/level/block/state/BlockState;", 
            at = @At("HEAD"), cancellable = true)
    private void onSetBlockState(int x, int y, int z, BlockState state, boolean useLocks,
                                  CallbackInfoReturnable<BlockState> cir) {
        BlockState oldState = ba_crust$core.setBlockState(x, y, z, state);
        if (oldState != null) cir.setReturnValue(oldState);
    }
    
    // ========================================================================
    // Biome 拦截
    // ========================================================================
    
    @Inject(method = "getNoiseBiome", at = @At("HEAD"), cancellable = true)
    private void onGetNoiseBiome(int x, int y, int z, CallbackInfoReturnable<Holder<Biome>> cir) {
        Holder<Biome> result = ba_crust$core.getNoiseBiome(x, y, z);
        if (result != null) cir.setReturnValue(result);
    }
    
    @Inject(method = "fillBiomesFromNoise", at = @At("HEAD"), cancellable = true)
    private void onFillBiomesFromNoise(BiomeResolver resolver, Climate.Sampler sampler, 
                                        int x, int y, int z, CallbackInfo ci) {
        if (ba_crust$core.fillBiomesFromNoise(resolver, sampler, x, y, z)) {
            ci.cancel();
        }
    }
    
    @Inject(method = "getBiomes", at = @At("HEAD"))
    private void onGetBiomes(CallbackInfoReturnable<PalettedContainerRO<Holder<Biome>>> cir) {
        ba_crust$core.onGetBiomes();
    }
    
    @Inject(method = "readBiomes", at = @At("RETURN"))
    private void onReadBiomesReturn(FriendlyByteBuf buffer, CallbackInfo ci) {
        ba_crust$core.onReadBiomesReturn();
    }
    
    // ========================================================================
    // 序列化拦截
    // ========================================================================
    
    @Inject(method = "getSerializedSize", at = @At("HEAD"), cancellable = true)
    private void onGetSerializedSize(CallbackInfoReturnable<Integer> cir) {
        Integer size = ba_crust$core.getSerializedSize();
        if (size != null) cir.setReturnValue(size);
    }
    
    @Inject(method = "write", at = @At("HEAD"), cancellable = true)
    private void onWrite(FriendlyByteBuf buffer, CallbackInfo ci) {
        if (ba_crust$core.write(buffer)) {
            ci.cancel();
        }
    }
    
    // ========================================================================
    // 其他拦截
    // ========================================================================
    
    @Inject(method = "recalcBlockCounts", at = @At("HEAD"), cancellable = true)
    private void onRecalcBlockCounts(CallbackInfo ci) {
        if (ba_crust$core.recalcBlockCounts()) {
            ci.cancel();
        }
    }
    
    @Inject(method = "maybeHas", at = @At("HEAD"), cancellable = true)
    private void onMaybeHas(java.util.function.Predicate<BlockState> predicate, 
                            CallbackInfoReturnable<Boolean> cir) {
        Boolean result = ba_crust$core.maybeHas(predicate);
        if (result != null) cir.setReturnValue(result);
    }
    
    @Inject(method = "read", at = @At("RETURN"))
    private void onReadReturn(FriendlyByteBuf buffer, CallbackInfo ci) {
        ba_crust$core.onReadReturn();
    }
}
