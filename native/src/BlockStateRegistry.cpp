/**
 * BlockStateRegistry 实现
 */

#include "BlockStateRegistry.h"
#include <cstring>  // std::memset

namespace crust {

// 构造函数: 初始化全局LUT
BlockStateRegistry::BlockStateRegistry() {
    // 初始化光照LUT: 默认所有方块不发光、完全不透明
    std::memset(emission_, 0, 65536);          // 默认不发光
    std::memset(opacity_, 15, 65536);          // 默认完全不透明
    std::memset(faceOcclusion_, FACE_ALL, 65536);  // 默认遮挡所有面
    
    // 空气(ID=0)特殊处理: 完全透明、不发光、不遮挡任何面
    emission_[0] = 0;
    opacity_[0] = 0;
    faceOcclusion_[0] = FACE_NONE;
}

BlockStateRegistry& BlockStateRegistry::instance() {
    static BlockStateRegistry inst;
    return inst;
}

void BlockStateRegistry::initialize(int maxStateId) {
    // 默认为 None（普通方块）
    // 空气 (ID 0) 会被 getProperties() 特殊处理，返回 IsEmpty
    flags_.resize(maxStateId + 1, BlockFlags::None);
}

void BlockStateRegistry::setBlockFlags(uint16_t stateId, BlockFlags flags) {
    if (stateId < flags_.size()) {
        flags_[stateId] = flags;
    }
}

void BlockStateRegistry::setLightProperties(uint16_t stateId, uint8_t emission, uint8_t opacity) {
    if (stateId >= 65536) return;
    emission_[stateId] = emission & 0x0F;  // 限制0-15
    opacity_[stateId] = opacity & 0x0F;    // 限制0-15
}

void BlockStateRegistry::setFaceOcclusion(uint16_t stateId, uint8_t faceOcclusion) {
    if (stateId >= 65536) return;
    faceOcclusion_[stateId] = faceOcclusion & 0x3F;  // 只保留6位
}

} // namespace crust
