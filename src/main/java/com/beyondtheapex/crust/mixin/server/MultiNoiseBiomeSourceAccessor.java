package com.beyondtheapex.crust.mixin.server;

import com.mojang.datafixers.util.Either;
import net.minecraft.core.Holder;
import net.minecraft.world.level.biome.Biome;
import net.minecraft.world.level.biome.Climate;
import net.minecraft.world.level.biome.MultiNoiseBiomeSource;
import net.minecraft.world.level.biome.MultiNoiseBiomeSourceParameterList;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

/**
 * Mixin accessor for MultiNoiseBiomeSource to access private members.
 * 
 * MC 1.21.11:
 * - Field: parameters (Either<ParameterList, Holder<MultiNoiseBiomeSourceParameterList>>)
 * - Method: parameters() (private, returns resolved ParameterList)
 */
@Mixin(MultiNoiseBiomeSource.class)
public interface MultiNoiseBiomeSourceAccessor {

    /**
     * Access the private parameters field (raw Either type).
     */
    @Accessor("parameters")
    Either<Climate.ParameterList<Holder<Biome>>, Holder<MultiNoiseBiomeSourceParameterList>> getParametersField();

    /**
     * Invoke the private parameters() method to get the resolved ParameterList.
     */
    @Invoker("parameters")
    Climate.ParameterList<Holder<Biome>> invokeParameters();
}
