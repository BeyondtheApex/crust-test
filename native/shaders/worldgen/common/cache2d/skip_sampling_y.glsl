// ============================================================================
// skipSamplingAboveY 访问函数 (使用 RegionSlotParams)
// 需要 coherent buffer 支持原子操作 (定义 COHERENT_BUFFER)
// 如果没有定义 COHERENT_BUFFER，使用只读版本
// ============================================================================
// 依赖:
//   - worldgen/common/cache2d/access.glsl.in (findRegionSlotArrayIdx, getRegionSlot 等)
//   - worldgen/common/cache2d/constants.glsl.in (REGION_SIZE, CACHE2D_SLOT_SIZE_UINTS 等)
//   - worldgen/common/math/floor_div.glsl (floorDivInt, floorModInt)
// ============================================================================

// 从 Region Pool 读取表面高度 (VE 使用偏移编码: value + 32768)
int readRegionSurfaceHeightWithParams(int chunkX, int chunkZ, uint qx, uint qz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默认海平面

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return 64;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);
    uint quartIdx = qz * 4u + qx;
    uint surfaceIdx = chunkIdx * 16u + quartIdx; // 16 = 4x4 QuartPos per chunk

    uint globalUintOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_FLOATS_PER_CHUNK * 16u + surfaceIdx / 2u;
    uint packed = floatBitsToUint(uRegionPool.data[globalUintOffset]);

    uint raw16 = ((surfaceIdx & 1u) == 0u) ? (packed & 0xFFFFu) : (packed >> 16u);
    // VE 写入时加了 32768 偏移，读取时需要减去
    return int(raw16) - 32768;
}

#ifdef COHERENT_BUFFER
// 原子读取 skipSamplingAboveY (使用 RegionSlotParams)
int readSkipSamplingAboveYWithParams(int chunkX, int chunkZ, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默认值

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return 64;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);

    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    return int(atomicOr(uRegionPool.data[globalOffset], 0u));
}

// 原子写入 skipSamplingAboveY (使用 RegionSlotParams)
int writeSkipSamplingAboveYIfUncomputedWithParams(int chunkX, int chunkZ, int value, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return value;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return value;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);

    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));
    return (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) ? value : int(oldVal);
}
#endif // COHERENT_BUFFER

// 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel (使用 RegionSlotParams)
int computeMaxPreliminarySurfaceLevelForAquiferWithParams(int chunkX, int chunkZ, RegionSlotParams p) {
    int minBlockX = chunkX * 16;
    int minBlockZ = chunkZ * 16;
    int minGridX = floorDivInt(minBlockX - 5, 16);
    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;
    int minGridZ = floorDivInt(minBlockZ - 5, 16);
    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;

    int sampleMinX = minGridX * 16;
    int sampleMaxX = maxGridX * 16 + 9;
    int sampleMinZ = minGridZ * 16;
    int sampleMaxZ = maxGridZ * 16 + 9;

    int maxSurface = -2147483648;
    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {
        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {
            int targetChunkX = floorDivInt(x, 16);
            int targetChunkZ = floorDivInt(z, 16);
            int localBlockX = ((x % 16) + 16) % 16;
            int localBlockZ = ((z % 16) + 16) % 16;
            uint qx = uint(localBlockX / 4);
            uint qz = uint(localBlockZ / 4);
            int surfaceY = readRegionSurfaceHeightWithParams(targetChunkX, targetChunkZ, qx, qz, p);
            maxSurface = max(maxSurface, surfaceY);
        }
    }
    return maxSurface;
}

// 计算 skipSamplingAboveY 值
// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1
// 原版 Java Aquifer.java: adjustSurfaceLevel(level) = level + 8 (无 clamp)
//      gridY(y) = floorDiv(y, 12)
//      fromGridY(gy, offset) = gy * 12 + offset
// 简化: (floorDiv(maxSurface + 8 + 12, 12) + 1) * 12 + 10
int computeSkipSamplingAboveYValue(int maxSurface) {
    // adjustSurfaceLevel: 只是 +8 (原版 Java)
    int adjustedSurface = maxSurface + 8;
    // gridY of (adjustedSurface + 12)
    int gridY = floorDivInt(adjustedSurface + 12, 12);
    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10
    return (gridY + 1) * 12 + 10;
}

// 获取或计算 skipSamplingAboveY (懒惰计算, 线程安全)
// 使用统一的 RegionSlotParams 结构
int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {
    #ifndef COHERENT_BUFFER
    // 只读版本: 直接读取，如果是 UNCOMPUTED 则返回默认值
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    if (slotIdx < 0) return 64;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);

    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    int value = int(uRegionPool.data[globalOffset]);

    if (value == SKIP_SAMPLING_Y_UNCOMPUTED) return 64;
    return value;
    #else
    // 1. 尝试读取已计算的值
    int cached = readSkipSamplingAboveYWithParams(chunkX, chunkZ, p);
    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {
        return cached;
    }

    // 2. 计算 Aquifer 采样范围内的 maxPreliminarySurfaceLevel
    int maxSurface = computeMaxPreliminarySurfaceLevelForAquiferWithParams(chunkX, chunkZ, p);

    // 3. 计算 skipSamplingAboveY (不需要 seaLevel)
    int skipY = computeSkipSamplingAboveYValue(maxSurface);

    // 4. 原子写入 (如果其他线程已写入，返回其值)
    return writeSkipSamplingAboveYIfUncomputedWithParams(chunkX, chunkZ, skipY, p);
    #endif
}
