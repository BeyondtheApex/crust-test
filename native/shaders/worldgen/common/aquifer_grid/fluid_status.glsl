// ============================================================================
// 全局流體狀態
// ============================================================================

FluidStatus getGlobalFluidStatus(int x, int y, int z) {
    FluidStatus status;
    if (y < LAVA_LEVEL) {
        status.fluidLevel = LAVA_LEVEL;
        status.fluidType = FLUID_LAVA;
    } else {
        status.fluidLevel = SEA_LEVEL;
        status.fluidType = FLUID_WATER;
    }
    return status;
}

uint fluidStatusAt(FluidStatus status, int y) {
    if (y < status.fluidLevel) {
        return status.fluidType;
    }
    return FLUID_AIR;
}

// 表面採樣偏移 (13 個採樣點)
const ivec2 SURFACE_SAMPLING_OFFSETS[13] = ivec2[13](
        ivec2(0, 0), ivec2(-2, -1), ivec2(-1, -1), ivec2(0, -1), ivec2(1, -1),
        ivec2(-3, 0), ivec2(-2, 0), ivec2(-1, 0), ivec2(1, 0),
        ivec2(-2, 1), ivec2(-1, 1), ivec2(0, 1), ivec2(1, 1)
    );
