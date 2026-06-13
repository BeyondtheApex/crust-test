// ============================================================================
// computeFluid - 在水體中心計算 FluidStatus
// ============================================================================

bool isDeepDarkRegion(float erosion, float depth) {
    return erosion < -0.225 && depth > 0.9;
}

int computeRandomizedFluidSurfaceLevel(int x, int y, int z, int maxSurfaceLevel, float spreadNoise) {
    int gridY = floorDivInt(y, 40);
    int baseLevel = gridY * 40 + 20;
    float d0 = spreadNoise * 10.0;
    int spreadOffset = int(floor(d0 / 3.0)) * 3;
    int finalLevel = baseLevel + spreadOffset;
    return min(maxSurfaceLevel, finalLevel);
}

int computeSurfaceLevel(
    int x, int y, int z,
    FluidStatus globalStatus,
    int minSurfaceLevel,
    bool fluidPresent,
    float floodednessNoise,
    float spreadNoise,
    float erosion,
    float depth
) {
    float d0, d1;
    if (isDeepDarkRegion(erosion, depth)) {
        d0 = -1.0;
        d1 = -1.0;
    } else {
        int surfaceDistance = minSurfaceLevel + 8 - y;
        float d2 = fluidPresent ? (1.0 - clamp(float(surfaceDistance) / 64.0, 0.0, 1.0)) : 0.0;
        float d3 = clamp(floodednessNoise, -1.0, 1.0);
        float d4 = mix(-0.3, 0.8, 1.0 - d2);
        float d5 = mix(-0.8, 0.4, 1.0 - d2);
        d0 = d3 - d5;
        d1 = d3 - d4;
    }

    if (d1 > 0.0) {
        return globalStatus.fluidLevel;
    } else if (d0 > 0.0) {
        return computeRandomizedFluidSurfaceLevel(x, y, z, minSurfaceLevel, spreadNoise);
    } else {
        return WAY_BELOW_MIN_Y;
    }
}

uint computeFluidType(
    int x, int y, int z,
    FluidStatus globalStatus,
    int fluidLevel,
    float lavaNoise
) {
    uint fluidType = globalStatus.fluidType;
    if (fluidLevel <= -10 && fluidLevel != WAY_BELOW_MIN_Y && fluidType != FLUID_LAVA) {
        if (abs(lavaNoise) > 0.3) {
            fluidType = FLUID_LAVA;
        }
    }
    return fluidType;
}

// 在水體中心計算 FluidStatus (核心函數)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
FluidStatus computeFluid(int x, int y, int z, RegionSlotParams regionParams) {
    FluidStatus globalStatus = getGlobalFluidStatus(x, y, z);

    // 計算噪聲值 - 函數名與 IR 編譯器生成的一致
    float floodednessNoise = computeFloodedness(float(x), float(y), float(z));
    float spreadNoise = computeFluidSpread(
            float(floorDivInt(x, 16)),
            float(floorDivInt(y, 40)),
            float(floorDivInt(z, 16))
        );
    float lavaNoise = computeLavaNoise(
            float(floorDivInt(x, 64)),
            float(floorDivInt(y, 40)),
            float(floorDivInt(z, 64))
        );
    float erosion = computeErosion(float(x), float(y), float(z));
    float depth = computeDepth(float(x), float(y), float(z));

    int minSurfaceLevel = 2147483647;
    int centerSurfaceY = 0; // 記錄中心點的 surfaceY
    int centerSlotIdx = -999; // 記錄中心點的 slot index
    int j = y + 12;
    int k = y - 12;
    bool fluidPresent = false;

    // 遍歷 13 個表面採樣點
    for (int sampleIdx = 0; sampleIdx < 13; sampleIdx++) {
        ivec2 offset = SURFACE_SAMPLING_OFFSETS[sampleIdx];
        int sampleX = x + offset.x * 16;
        int sampleZ = z + offset.y * 16;

        int surfaceY = getPreliminarySurfaceLevel(sampleX, sampleZ, regionParams);
        int surfaceYPlus8 = surfaceY + 8;

        bool isCurrentPoint = (offset.x == 0 && offset.y == 0);

        // 記錄中心點的值用於調試
        if (isCurrentPoint) {
            centerSurfaceY = surfaceY;
            // 計算 slot index 用於調試
            int chunkX = floorDivInt(sampleX, 16);
            int chunkZ = floorDivInt(sampleZ, 16);
            centerSlotIdx = findRegionSlotArrayIdx(chunkX, chunkZ, regionParams);
        }

        if (isCurrentPoint && k > surfaceYPlus8) {
            return globalStatus;
        }

        bool aboveSurface = (j > surfaceYPlus8);

        if (aboveSurface || isCurrentPoint) {
            FluidStatus surfaceFluid = getGlobalFluidStatus(sampleX, surfaceYPlus8, sampleZ);

            if (fluidStatusAt(surfaceFluid, surfaceYPlus8) != FLUID_AIR) {
                if (isCurrentPoint) {
                    fluidPresent = true;
                }
                if (aboveSurface) {
                    return surfaceFluid;
                }
            }
        }

        minSurfaceLevel = min(minSurfaceLevel, surfaceY);
    }

    int computedLevel = computeSurfaceLevel(x, y, z, globalStatus, minSurfaceLevel, fluidPresent,
            floodednessNoise, spreadNoise, erosion, depth);
    uint computedType = computeFluidType(x, y, z, globalStatus, computedLevel, lavaNoise);

    FluidStatus result;
    result.fluidLevel = computedLevel;
    result.fluidType = computedType;
    return result;
}
