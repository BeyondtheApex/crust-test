// ============================================================================
// Region Pool 訪問輔助函數 (為 Aquifer Grid 調整)
// 使用統一的 RegionSlotParams 結構
// ============================================================================

// 從 Region Pool 讀取表面高度 (使用 RegionSlotParams)
int readSurfaceHeightForTask(int chunkX, int chunkZ, uint qx, uint qz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默認海平面

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    ivec2 base = getRegionBaseChunk(p, slotArrayIdx);
    int baseX = base.x;
    int baseZ = base.y;

    int localX = chunkX - baseX;
    int localZ = chunkZ - baseZ;

    // 表面高度在 Cache2D 數據之後 (使用頂部定義的常量)
    uint chunkIdx = uint(localZ * int(REGION_SIZE) + localX);
    uint quartIdx = qz * 4u + qx;
    uint surfaceIdx = chunkIdx * REGION_SURFACE_HEIGHTS_PER_CHUNK + quartIdx;

    // 每個 uint 包含 2 個 int16 (VE 使用偏移編碼: value + 32768)
    // 使用 CACHE2D_SLOT_SIZE_UINTS 作為 slot 大小，與 region_cache2d_glsl.h 一致
    uint globalUintOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_FLOATS_PER_REGION + surfaceIdx / 2u;
    // 注意: uRegionPool.data 是 uint[]，直接讀取即可，不需要 floatBitsToUint
    uint packed = uRegionPool.data[globalUintOffset];

    // 提取 uint16 並解碼 (VE 寫入時加了 32768 偏移)
    uint raw16;
    if ((surfaceIdx & 1u) == 0u) {
        raw16 = packed & 0xFFFFu;
    } else {
        raw16 = packed >> 16u;
    }

    // 減去偏移量恢復原始 int16 值
    return int(raw16) - 32768;
}

// ============================================================================
// PreliminarySurfaceLevel 查詢 (從 Phase 3 移植)
// ============================================================================

// 從 Region Pool 讀取預計算的表面高度
// 優化版本：直接接收 RegionSlotParams，避免每次調用都從 SSBO 讀取
int getPreliminarySurfaceLevel(int worldX, int worldZ, RegionSlotParams p) {
    // 計算 Chunk 坐標
    int chunkX = floorDivInt(worldX, 16);
    int chunkZ = floorDivInt(worldZ, 16);

    // QuartPos 對齊 (4 block 粒度)
    int qx = (worldX >> 2) << 2;
    int qz = (worldZ >> 2) << 2;

    // 計算 QuartPos 在 Chunk 內的索引 (0-3)
    uint quartX = uint((qx >> 2) & 3);
    uint quartZ = uint((qz >> 2) & 3);

    return readSurfaceHeightForTask(chunkX, chunkZ, quartX, quartZ, p);
}

// ============================================================================
// skipSamplingAboveY 函數 (從 Phase 3 移植)
// ============================================================================

// 原子讀取 skipSamplingAboveY (使用 RegionSlotParams)
int readSkipSamplingAboveYForTask(int chunkX, int chunkZ, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 64; // 默認值

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);

    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;
    return int(atomicOr(uRegionPool.data[globalOffset], 0u));
}

// 原子寫入 skipSamplingAboveY (僅當當前值為 UNCOMPUTED 時)
int writeSkipSamplingAboveYForTask(int chunkX, int chunkZ, int value, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotArrayIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return value;

    int slotIdx = getRegionSlot(p, slotArrayIdx);
    int localX = ((chunkX % 4) + 4) % 4;
    int localZ = ((chunkZ % 4) + 4) % 4;
    uint chunkIdx = uint(localZ * 4 + localX);

    // 使用 CACHE2D_SLOT_SIZE_UINTS 而不是 REGION_SLOT_SIZE_UINTS，與 REGION_SKIP_SAMPLING_Y_OFFSET_UINTS 一致
    uint globalOffset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + REGION_SKIP_SAMPLING_Y_OFFSET_UINTS + chunkIdx;

    // atomicCompSwap: 如果當前值 == UNCOMPUTED, 則寫入 value, 返回舊值
    uint oldVal = atomicCompSwap(uRegionPool.data[globalOffset], uint(SKIP_SAMPLING_Y_UNCOMPUTED), uint(value));

    if (oldVal == uint(SKIP_SAMPLING_Y_UNCOMPUTED)) {
        return value;
    } else {
        return int(oldVal);
    }
}

// 計算 Aquifer 採樣範圍內的 maxPreliminarySurfaceLevel
// 優化版本：直接接收 RegionSlotParams，避免每次調用 getPreliminarySurfaceLevel 都從 SSBO 讀取
int computeMaxPreliminarySurfaceLevelForAquifer(int chunkX, int chunkZ, RegionSlotParams p) {
    // Aquifer 網格邊界計算 (與 Java Aquifer.java 一致)
    int minBlockX = chunkX * 16;
    int minBlockZ = chunkZ * 16;
    int minGridX = floorDivInt(minBlockX - 5, 16);
    int maxGridX = floorDivInt(minBlockX + 10, 16) + 1;
    int minGridZ = floorDivInt(minBlockZ - 5, 16);
    int maxGridZ = floorDivInt(minBlockZ + 10, 16) + 1;

    // 轉換為方塊坐標範圍
    int sampleMinX = minGridX * 16;
    int sampleMaxX = maxGridX * 16 + 9;
    int sampleMinZ = minGridZ * 16;
    int sampleMaxZ = maxGridZ * 16 + 9;

    // 遍歷範圍內的所有 QuartPos (步長 4)
    int maxSurface = -2147483648;
    for (int z = sampleMinZ; z <= sampleMaxZ; z += 4) {
        for (int x = sampleMinX; x <= sampleMaxX; x += 4) {
            int surfaceY = getPreliminarySurfaceLevel(x, z, p);
            maxSurface = max(maxSurface, surfaceY);
        }
    }
    return maxSurface;
}

// 計算 skipSamplingAboveY 值
// 公式: fromGridY(gridY(adjustSurfaceLevel(maxSurface) + 12) + 1, 11) - 1
// 原版 Java Aquifer.java: adjustSurfaceLevel(level) = level + 8 (沒有 clamp)
int computeSkipSamplingAboveYValue(int maxSurface) {
    // adjustSurfaceLevel: 只是加 8 (原版 Java)
    int adjustedSurface = maxSurface + 8;
    // gridY of (adjustedSurface + 12)
    int gridY = floorDivInt(adjustedSurface + 12, 12);
    // fromGridY(gridY + 1, 11) - 1 = (gridY + 1) * 12 + 11 - 1 = (gridY + 1) * 12 + 10
    return (gridY + 1) * 12 + 10;
}

// 獲取或計算 skipSamplingAboveY (懶惰計算，線程安全)
// 優化版本：直接接收 RegionSlotParams，避免重複從 SSBO 讀取
int getOrComputeSkipSamplingAboveY(int chunkX, int chunkZ, RegionSlotParams p) {
    // 1. 嘗試讀取已計算的值
    int cached = readSkipSamplingAboveYForTask(chunkX, chunkZ, p);
    if (cached != SKIP_SAMPLING_Y_UNCOMPUTED) {
        return cached;
    }

    // 2. 計算 maxPreliminarySurfaceLevel
    int maxSurface = computeMaxPreliminarySurfaceLevelForAquifer(chunkX, chunkZ, p);

    // 3. 計算 skipSamplingAboveY
    int skipY = computeSkipSamplingAboveYValue(maxSurface);

    // 4. 原子寫入
    return writeSkipSamplingAboveYForTask(chunkX, chunkZ, skipY, p);
}
