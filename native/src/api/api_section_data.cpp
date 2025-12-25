/**
 * SectionData API 实现
 */

#include "crust_api.h"
#include "memory/SectionData.h"
#include "memory/SectionDataPool.h"
#include "memory/UnifiedComplexData.h"  // for INVALID_COMPLEX_ID

extern "C" {

// ============================================================================
// SectionData 分配
// ============================================================================

CRUST_API void* crust_allocSection() {
    return crust::SectionDataPool::getInstance().allocate();
}

CRUST_API void crust_freeSection(void* section) {
    crust::SectionDataPool::getInstance().deallocate(static_cast<crust::SectionData*>(section));
}

CRUST_API void* crust_allocSectionEmpty() {
    return crust::SectionDataPool::getInstance().allocateEmpty();
}

CRUST_API uint16_t* crust_getSectionBlocks(void* section) {
    if (!section) return nullptr;
    return static_cast<crust::SectionData*>(section)->blocks;
}

CRUST_API uint8_t* crust_getSectionBlockLight(void* section) {
    if (!section) return nullptr;
    return static_cast<crust::SectionData*>(section)->block_light;
}

CRUST_API uint8_t* crust_getSectionSkyLight(void* section) {
    if (!section) return nullptr;
    return static_cast<crust::SectionData*>(section)->sky_light;
}

CRUST_API int crust_getSectionHeaderSize() {
    return static_cast<int>(crust::SECTION_HEADER_SIZE);
}

CRUST_API int crust_getSectionBlockDataOffset() {
    return static_cast<int>(crust::SectionOffsets::BLOCK_DATA);
}

CRUST_API int crust_getSectionBlockLightOffset() {
    return static_cast<int>(crust::SectionOffsets::BLOCK_LIGHT);
}

CRUST_API int crust_getSectionSkyLightOffset() {
    return static_cast<int>(crust::SectionOffsets::SKY_LIGHT);
}

CRUST_API int crust_getSectionTotalSize() {
    return static_cast<int>(sizeof(crust::SectionData));
}

// ============================================================================
// 乐观并发控制
// ============================================================================

CRUST_API void crust_sectionBeginWrite(void* section) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->header.beginWrite();
}

CRUST_API void crust_sectionEndWrite(void* section) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->header.endWrite();
}

CRUST_API uint32_t crust_getSectionVersion(void* section) {
    if (!section) return 0;
    return static_cast<crust::SectionData*>(section)->header.getVersion();
}

CRUST_API int crust_getSectionVersionOffset() {
    return static_cast<int>(crust::SectionOffsets::VERSION);
}

// ============================================================================
// Biome 访问
// ============================================================================

CRUST_API void crust_setSectionDominantBiome(void* section, uint16_t biomeId) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->header.dominant_biome_id = biomeId;
}

CRUST_API uint16_t crust_getSectionDominantBiome(void* section) {
    if (!section) return 0xFFFF;
    return static_cast<crust::SectionData*>(section)->header.dominant_biome_id;
}

CRUST_API void crust_setSectionBiomePaletteSize(void* section, uint16_t size) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->header.biome_palette_size = size;
}

CRUST_API int crust_getSectionDominantBiomeOffset() {
    return static_cast<int>(crust::SectionOffsets::DOMINANT_BIOME_ID);
}

CRUST_API int crust_getSectionBiomeDataOffset() {
    // Biome 数据已合并到 Header 中，返回 biome_indices 的偏移
    return static_cast<int>(crust::SectionOffsets::BIOME_INDICES);
}

CRUST_API uint16_t crust_getSectionBiome(void* section, int localX, int localY, int localZ) {
    if (!section) return 0xFFFF;
    return static_cast<crust::SectionData*>(section)->getBiome(localX, localY, localZ);
}

CRUST_API void crust_setSectionBiome(void* section, int localX, int localY, int localZ, uint16_t biomeId) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->setBiome(localX, localY, localZ, biomeId);
}

CRUST_API void crust_fillSectionBiome(void* section, uint16_t biomeId) {
    if (!section) return;
    static_cast<crust::SectionData*>(section)->fillBiome(biomeId);
}

CRUST_API int crust_isSectionSingleBiome(void* section) {
    if (!section) return 1;  // 空 section 视为单一 biome
    return static_cast<crust::SectionData*>(section)->isSingleBiome() ? 1 : 0;
}

CRUST_API int crust_getSectionBiomePaletteSize(void* section) {
    if (!section) return 1;
    return static_cast<int>(static_cast<crust::SectionData*>(section)->header.biome_palette_size);
}

} // extern "C"
