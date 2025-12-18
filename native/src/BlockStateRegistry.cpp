/**
 * BlockStateRegistry 实现
 */

#include "BlockStateRegistry.h"

namespace crust {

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

} // namespace crust
