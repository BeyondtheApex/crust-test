// ============================================================================
// Biome Phase 1.5 — 结构定义
// ============================================================================

// === RegionSlotParams 结构 (与 C++ 一致, 112 bytes, 6 Slot 版本) ===
struct RegionSlotParams {
    int currentChunkX;
    int currentChunkZ;
    int zOffsetBase; // Z 方向偏移基准 (-1 或 0)
    int _pad0;
    ivec4 regionSlots0; // Slot 0-3
    ivec4 regionSlots1; // Slot 4-7 (only 4-5 used, 6-7 padding)
    ivec4 regionBaseChunks0; // Region 0,1 base chunks
    ivec4 regionBaseChunks1; // Region 2,3 base chunks
    ivec4 regionBaseChunks2; // Region 4,5 base chunks
    ivec4 regionBaseChunks3; // padding
};

// === BiomeSectionTask 结构 (32 bytes) ===
struct BiomeSectionTask {
    uint columnIdx;
    uint sectionY;
    uint biomeOutputOffset;
    uint _reserved;
    int sectionWorldX;
    int sectionWorldY;
    int sectionWorldZ;
    uint _pad;
};

// === ColumnInfo 结构 (144 bytes) ===
struct ColumnInfo {
    uint cornerOutputOffset;
    uint minCellY;
    uint activeCellCountY;
    uint sliceSize;
    uint totalSlices;
    uint interpNodeCount;
    uint cellWidth;
    uint cellHeight;
    RegionSlotParams regionParams;
};
