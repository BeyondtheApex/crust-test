// ============================================================================
// 通用 RegionSlotParams 结构 (所有 Phase 共用, 6 Slot 版本)
// 与 C++ FlatTaskStructures.h::RegionSlotParams 一致 (112 bytes)
// ============================================================================

struct RegionSlotParams {
    int currentChunkX; // 当前 Chunk X 坐标
    int currentChunkZ; // 当前 Chunk Z 坐标
    int zOffsetBase; // Z 方向偏移基准 (-1 或 0)
    int _pad0; // padding
    ivec4 regionSlots0; // Slot 0-3: 第一行 + 第二行第一个
    ivec4 regionSlots1; // Slot 4-7: 第二行剩余 + padding
    ivec4 regionBaseChunks0; // Region 0,1 基准 Chunk: .xy=R0(X,Z), .zw=R1(X,Z)
    ivec4 regionBaseChunks1; // Region 2,3 基准 Chunk: .xy=R2(X,Z), .zw=R3(X,Z)
    ivec4 regionBaseChunks2; // Region 4,5 基准 Chunk: .xy=R4(X,Z), .zw=R5(X,Z)
    ivec4 regionBaseChunks3; // padding
};
