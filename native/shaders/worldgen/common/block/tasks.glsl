// ============================================================================
// SectionBlockTask 結構體 (64 bytes, std430 對齊)
// 優化: RegionSlotParams 通過 columnIdx 從 ColumnInfo SSBO 讀取
// ============================================================================

struct SectionBlockTask {
    // Group 1: 基本任務信息 (16 bytes)
    uint columnIdx; // Column 索引 (用於訪問 ColumnInfo.regionParams)
    uint sectionY; // Section Y 索引 (0-23)
    uint densitySampleOffset; // Phase 2 採樣密度輸出偏移 (floats)
    uint blockOutputOffset; // Block 輸出 SSBO 偏移 (packed uint32)

    // Group 2: Section 世界坐標 (16 bytes)
    int sectionWorldX; // Section 世界坐標 X (方塊)
    int sectionWorldY; // Section 世界坐標 Y (方塊)
    int sectionWorldZ; // Section 世界坐標 Z (方塊)
    int taskType; // SectionTaskType 枚舉值

    // Group 3: 世界參數 (16 bytes)
    int seaLevel; // 海平面高度
    int minWorldY; // 世界最小 Y
    int maxWorldY; // 世界最大 Y
    int coarseSurfaceY; // 粗粒度表面 Y

    // Group 4: Aquifer Grid 訪問參數 (16 bytes)
    uint aquiferGridBaseOffset; // 此 Column 在 Aquifer Grid SSBO 的起始偏移
    int aquiferGridMinY; // 此 Column 的最小 Grid Y 索引
    int aquiferGridMaxY; // 此 Column 的最大 Grid Y 索引
    uint aquiferGridSizeY; // Y 方向的網格點數量
};
