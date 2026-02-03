package com.beyondtheapex.crust.mixin.server;

import net.minecraft.world.level.levelgen.XoroshiroRandomSource;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;

/**
 * Mixin accessor for XoroshiroPositionalRandomFactory to access seedLo and seedHi.
 * 
 * These values are needed for GPU computation of Aquifer and OreVein random positions.
 */
@Mixin(XoroshiroRandomSource.XoroshiroPositionalRandomFactory.class)
public interface XoroshiroPositionalRandomFactoryAccessor {

    /**
     * Access the private seedLo field.
     */
    @Accessor("seedLo")
    long getSeedLo();

    /**
     * Access the private seedHi field.
     */
    @Accessor("seedHi")
    long getSeedHi();
}
