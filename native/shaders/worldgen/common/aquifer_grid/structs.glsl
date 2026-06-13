// ============================================================================
// Aquifer Grid 結構體 (64 bytes) - 優化後
// RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取
// ============================================================================

struct AquiferGridTask {
    // Group 1: 基本任務信息 (16 bytes)
    uint columnIdx; // Column 索引 (用于访问 ColumnInfo.regionParams)
    uint gridPointCount;
    uint sectionMask;
    uint gridOutputOffset; // FluidStatus 輸出 SSBO 偏移

    // Group 2: Y 區間信息 (16 bytes)
    int minGridY; // floorDiv(minBlockY + 1, 12) - 1
    int maxGridY; // floorDiv(maxBlockY + 1, 12) + 1
    uint _reserved0;
    uint _reserved1;

    // Group 3: 高精度坐標 - 整數部分 (16 bytes)
    int absIntX;
    int absIntY;
    int absIntZ;
    int _padInt;

    // Group 4: 高精度坐標 - 小數部分 (16 bytes)
    float absFracX;
    float absFracY;
    float absFracZ;
    float _padFrac;
};

// ColumnInfo 結構 (144 bytes) - 與 FlatTaskStructures.h 一致 (6 Slot 版本)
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

struct AquiferGridPoint {
    int centerX;
    int centerY;
    int centerZ;
    int fluidLevel;
    uint fluidType;
    int gridX; // 可為負數
    int gridY; // 可為負數
    int gridZ; // 可為負數
};

struct FluidStatus {
    int fluidLevel;
    uint fluidType;
};
