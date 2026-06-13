// ============================================================================
// Per-block 密度讀取 (Phase 2 已提供 per-block 精度值)
// ============================================================================

// 從 Phase 2 輸出讀取 per-block 密度值
// 佈局: X-Z-Y 順序, idx = localX + localZ * 16 + localY * 256
float getPerBlockDensity(uint sectionOffset, uint localBlockIdx) {
    return uDensity.samples[sectionOffset + localBlockIdx];
}
