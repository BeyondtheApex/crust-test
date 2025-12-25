#include "io/SectionCodec.h"

namespace crust {
namespace io {

int SectionCodec::encode(ByteBuffer& buffer,
                         int16_t nonEmptyBlockCount,
                         const int32_t* blockStates,
                         const int32_t* biomes) {
    size_t startPos = buffer.getPosition();
    
    // 写入非空方块数量 (big-endian short)
    if (!buffer.writeShort(nonEmptyBlockCount)) return -1;
    
    // 写入方块状态 PalettedContainer
    int blockBytes = PalettedContainerCodec::encode(
        buffer, blockStates, ContainerStrategy::SECTION_STATES);
    if (blockBytes < 0) return -1;
    
    // 写入生物群系 PalettedContainer
    int biomeBytes = PalettedContainerCodec::encode(
        buffer, biomes, ContainerStrategy::SECTION_BIOMES);
    if (biomeBytes < 0) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int SectionCodec::decode(ByteBuffer& buffer,
                         int16_t& nonEmptyBlockCount,
                         int32_t* blockStates,
                         int32_t* biomes) {
    size_t startPos = buffer.getPosition();
    
    // 读取非空方块数量 (big-endian short)
    if (!buffer.readShort(nonEmptyBlockCount)) return -1;
    
    // 读取方块状态 PalettedContainer
    int blockBytes = PalettedContainerCodec::decode(
        buffer, blockStates, ContainerStrategy::SECTION_STATES);
    if (blockBytes < 0) return -1;
    
    // 读取生物群系 PalettedContainer
    int biomeBytes = PalettedContainerCodec::decode(
        buffer, biomes, ContainerStrategy::SECTION_BIOMES);
    if (biomeBytes < 0) return -1;
    
    return static_cast<int>(buffer.getPosition() - startPos);
}

int SectionCodec::calculateEncodedSize(const int32_t* blockStates,
                                       const int32_t* biomes) {
    int size = 2; // nonEmptyBlockCount (short)
    
    size += PalettedContainerCodec::calculateEncodedSize(
        blockStates, ContainerStrategy::SECTION_STATES);
    
    size += PalettedContainerCodec::calculateEncodedSize(
        biomes, ContainerStrategy::SECTION_BIOMES);
    
    return size;
}

int16_t SectionCodec::countNonEmptyBlocks(const int32_t* blockStates, int32_t airStateId) {
    int count = 0;
    for (int i = 0; i < BLOCKS_PER_SECTION; ++i) {
        if (blockStates[i] != airStateId) {
            ++count;
        }
    }
    return static_cast<int16_t>(count);
}

} // namespace io
} // namespace crust
