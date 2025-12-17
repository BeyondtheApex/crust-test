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
    flags_.resize(maxStateId + 1, BlockFlags::IsEmpty);
}

void BlockStateRegistry::setBlockFlags(uint16_t stateId, BlockFlags flags) {
    if (stateId < flags_.size()) {
        flags_[stateId] = flags;
    }
}

} // namespace crust
