package com.beyondtheapex.crust.mixin.server;

import net.minecraft.world.level.levelgen.Aquifer;
import net.minecraft.world.level.levelgen.PositionalRandomFactory;
import org.spongepowered.asm.mixin.Mixin;
import org.spongepowered.asm.mixin.gen.Accessor;
import org.spongepowered.asm.mixin.gen.Invoker;

/**
 * Mixin accessor for Aquifer.NoiseBasedAquifer to access internal fields.
 * 
 * This is needed to export aquifer grid data for GPU validation.
 * The aquifer grid determines fluid placement (water, lava) in caves and underground areas.
 */
@Mixin(Aquifer.NoiseBasedAquifer.class)
public interface NoiseBasedAquiferAccessor {

    /**
     * Access the aquiferCache field which stores computed FluidStatus for each grid point.
     * May contain null entries for uncomputed grid points.
     */
    @Accessor("aquiferCache")
    Aquifer.FluidStatus[] getAquiferCache();

    /**
     * Access the aquiferLocationCache field which stores the packed BlockPos 
     * of each grid point's center (with random offset applied).
     * Uses Long.MAX_VALUE for uninitialized entries.
     */
    @Accessor("aquiferLocationCache")
    long[] getAquiferLocationCache();

    /**
     * Access the positionalRandomFactory for generating deterministic random offsets.
     */
    @Accessor("positionalRandomFactory")
    PositionalRandomFactory getPositionalRandomFactory();

    /**
     * Access the globalFluidPicker for default fluid determination.
     */
    @Accessor("globalFluidPicker")
    Aquifer.FluidPicker getGlobalFluidPicker();

    /**
     * Access the minimum grid X coordinate for this chunk's aquifer grid.
     */
    @Accessor("minGridX")
    int getMinGridX();

    /**
     * Access the minimum grid Y coordinate for this chunk's aquifer grid.
     */
    @Accessor("minGridY")
    int getMinGridY();

    /**
     * Access the minimum grid Z coordinate for this chunk's aquifer grid.
     */
    @Accessor("minGridZ")
    int getMinGridZ();

    /**
     * Access the grid size in X direction.
     */
    @Accessor("gridSizeX")
    int getGridSizeX();

    /**
     * Access the grid size in Z direction.
     */
    @Accessor("gridSizeZ")
    int getGridSizeZ();
    
    /**
     * Invoke the private computeFluid method to calculate FluidStatus for a grid point.
     * This is needed to get accurate fluidLevel/fluidType values for grid points
     * that haven't been computed yet (aquiferCache[index] == null).
     */
    @Invoker("computeFluid")
    Aquifer.FluidStatus invokeComputeFluid(int x, int y, int z);
}
