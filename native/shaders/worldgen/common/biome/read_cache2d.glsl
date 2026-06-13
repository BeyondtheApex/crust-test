// ============================================================================
// Biome Phase 1.5 — Cache2D 读取 + Climate 辅助函数
// ============================================================================
// 依赖: header.glsl.in 和 bindings.glsl.in 必须在之前 include
// 提供:
//   - floorDivInt / floorModInt / ivec4Get  辅助函数
//   - getRegionSlotBiome / getRegionBaseChunkBiome / findRegionSlotIdx
//   - readCache2D() 从 Region Pool 读取
//   - 全局变量: g_regionAccess, g_gridPos, g_quartWorld
//   - readCache2DFromPool() 便捷 API (与 Phase 1/2 兼容)
//   - getClimate_temperature/humidity/continentalness/erosion/weirdness()
// ============================================================================

// === 辅助函数 ===
int floorDivInt(int a, int b) {
    return (a >= 0) ? (a / b) : ((a - b + 1) / b);
}

int floorModInt(int a, int b) {
    return ((a % b) + b) % b;
}

int ivec4Get(ivec4 v, int idx) {
    if (idx == 0) return v.x;
    if (idx == 1) return v.y;
    if (idx == 2) return v.z;
    return v.w;
}

// === Region Slot 访问 (支持 6 Slot) ===

int getRegionSlotBiome(RegionSlotParams p, int idx) {
    if (idx < 4) return ivec4Get(p.regionSlots0, idx);
    if (idx < 8) return ivec4Get(p.regionSlots1, idx - 4);
    return -1;
}

ivec2 getRegionBaseChunkBiome(RegionSlotParams p, int idx) {
    if (idx == 0) return p.regionBaseChunks0.xy;
    if (idx == 1) return p.regionBaseChunks0.zw;
    if (idx == 2) return p.regionBaseChunks1.xy;
    if (idx == 3) return p.regionBaseChunks1.zw;
    if (idx == 4) return p.regionBaseChunks2.xy;
    if (idx == 5) return p.regionBaseChunks2.zw;
    return ivec2(0, 0);
}

// === 查找 Chunk 所属的 Region Slot 索引 (0-5) ===

int findRegionSlotIdx(int chunkX, int chunkZ, RegionSlotParams p) {
    int regionX = floorDivInt(chunkX, int(REGION_SIZE));
    int regionZ = floorDivInt(chunkZ, int(REGION_SIZE));
    int baseX = regionX * int(REGION_SIZE);
    int baseZ = regionZ * int(REGION_SIZE);

    for (int i = 0; i < 6; i++) {
        int slot = getRegionSlotBiome(p, i);
        if (slot >= 0) {
            ivec2 base = getRegionBaseChunkBiome(p, i);
            if (base.x == baseX && base.y == baseZ) return i;
        }
    }
    return -1;
}

// === 从 Region Pool 读取 Cache2D 值 ===

float readCache2D(uint noiseType, int chunkX, int chunkZ, uint px, uint pz, RegionSlotParams p) {
    int slotArrayIdx = findRegionSlotIdx(chunkX, chunkZ, p);
    if (slotArrayIdx < 0) return 0.0;

    int slotIdx = getRegionSlotBiome(p, slotArrayIdx);
    if (slotIdx < 0) return 0.0;

    int localX = floorModInt(chunkX, int(REGION_SIZE));
    int localZ = floorModInt(chunkZ, int(REGION_SIZE));
    uint chunkOffset = uint(localZ * int(REGION_SIZE) + localX) * CACHE2D_FLOATS_PER_CHUNK;
    uint pointIdx = pz * 4u + px;
    uint offset = uint(slotIdx) * CACHE2D_SLOT_SIZE_UINTS + chunkOffset + noiseType * REGION_POINTS_PER_NOISE + pointIdx;
    return uintBitsToFloat(uRegionPool.data[offset]);
}

// === 全局变量 (由 main 函数设置，供 Depth IR 使用) ===
RegionSlotParams g_regionAccess; // 当前 Region 访问参数
uvec3 g_gridPos; // 当前 quart 在 chunk 内的网格坐标 (0-3)
ivec3 g_quartWorld; // 当前世界 quart 坐标

// === 便捷函数: 使用全局变量读取 Cache2D (与 Phase 1/2 兼容) ===

float readCache2DFromPool(uint noiseSlot) {
    // 使用 quart 坐标计算 chunk 和 point 索引
    int chunkX = floorDivInt(g_quartWorld.x * 4, 16);
    int chunkZ = floorDivInt(g_quartWorld.z * 4, 16);
    uint px = uint(floorModInt(g_quartWorld.x * 4, 16) / 4);
    uint pz = uint(floorModInt(g_quartWorld.z * 4, 16) / 4);
    return readCache2D(noiseSlot, chunkX, chunkZ, px, pz, g_regionAccess);
}

// === Climate 参数读取 (2D) ===
// qx, qz: quart 坐标 (相对于 Section 的 quart 位置)
// regionParams: Region 访问参数

float getClimate_temperature(int qx, int qz, RegionSlotParams p) {
    int blockX = qx * 4;
    int blockZ = qz * 4;
    int chunkX = floorDivInt(blockX, 16);
    int chunkZ = floorDivInt(blockZ, 16);
    uint px = uint(floorModInt(blockX, 16) / 4);
    uint pz = uint(floorModInt(blockZ, 16) / 4);
    return readCache2D(NOISE_IDX_TEMPERATURE, chunkX, chunkZ, px, pz, p);
}

float getClimate_humidity(int qx, int qz, RegionSlotParams p) {
    int blockX = qx * 4;
    int blockZ = qz * 4;
    int chunkX = floorDivInt(blockX, 16);
    int chunkZ = floorDivInt(blockZ, 16);
    uint px = uint(floorModInt(blockX, 16) / 4);
    uint pz = uint(floorModInt(blockZ, 16) / 4);
    return readCache2D(NOISE_IDX_HUMIDITY, chunkX, chunkZ, px, pz, p);
}

float getClimate_continentalness(int qx, int qz, RegionSlotParams p) {
    int blockX = qx * 4;
    int blockZ = qz * 4;
    int chunkX = floorDivInt(blockX, 16);
    int chunkZ = floorDivInt(blockZ, 16);
    uint px = uint(floorModInt(blockX, 16) / 4);
    uint pz = uint(floorModInt(blockZ, 16) / 4);
    return readCache2D(NOISE_IDX_CONTINENTALNESS, chunkX, chunkZ, px, pz, p);
}

float getClimate_erosion(int qx, int qz, RegionSlotParams p) {
    int blockX = qx * 4;
    int blockZ = qz * 4;
    int chunkX = floorDivInt(blockX, 16);
    int chunkZ = floorDivInt(blockZ, 16);
    uint px = uint(floorModInt(blockX, 16) / 4);
    uint pz = uint(floorModInt(blockZ, 16) / 4);
    return readCache2D(NOISE_IDX_EROSION, chunkX, chunkZ, px, pz, p);
}

float getClimate_weirdness(int qx, int qz, RegionSlotParams p) {
    int blockX = qx * 4;
    int blockZ = qz * 4;
    int chunkX = floorDivInt(blockX, 16);
    int chunkZ = floorDivInt(blockZ, 16);
    uint px = uint(floorModInt(blockX, 16) / 4);
    uint pz = uint(floorModInt(blockZ, 16) / 4);
    return readCache2D(NOISE_IDX_RIDGES, chunkX, chunkZ, px, pz, p);
}
