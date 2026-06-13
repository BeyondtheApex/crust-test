// ============================================================================
// ColumnInfo SSBO (共享 RegionSlotParams)
// ============================================================================

// ColumnInfo 結構 (144 bytes) - 與 C++ FlatTaskStructures.h::ColumnInfo 一致 (6 Slot 版本)
struct ColumnInfo {
    // Interp 佈局信息 (32 bytes)
    uint cornerOutputOffset;
    uint minCellY;
    uint activeCellCountY;
    uint sliceSize;
    uint totalSlices;
    uint interpNodeCount;
    uint cellWidth;
    uint cellHeight;
    // Region Slot 訪問參數 (112 bytes)
    RegionSlotParams regionParams;
};

#ifndef COLUMN_INFO_BINDING
#define COLUMN_INFO_BINDING 9
#endif

// ColumnInfo SSBO - 共享 RegionSlotParams
layout(std430, set = 0, binding = COLUMN_INFO_BINDING) readonly buffer ColumnInfoBuffer {
    ColumnInfo columns[];
} uColumnInfo;
