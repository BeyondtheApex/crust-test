/**
 * ComplexDataConstants.h - 复杂数据相关常量定义
 * 
 * 将常量单独提取，避免循环依赖
 */

#ifndef CRUST_COMPLEX_DATA_CONSTANTS_H
#define CRUST_COMPLEX_DATA_CONSTANTS_H

#include <cstdint>

namespace crust {

/** 无效的复杂数据ID，表示该 Section 没有关联的复杂数据 */
inline constexpr uint32_t INVALID_COMPLEX_ID = 0xFFFFFFFF;

/**
 * 复杂数据条目类型
 * 用于区分不同类型的复杂数据
 */
enum class ComplexDataType : uint8_t {
    NONE = 0,
    BLOCK_ENTITY,    // 方块实体 (箱子、熔炉等)
    ENTITY_LIST,     // 实体列表
    PENDING_TICKS,   // 待处理的 Tick
    STRUCTURE,       // 结构数据
    CUSTOM           // 自定义数据
};

}  // namespace crust

#endif  // CRUST_COMPLEX_DATA_CONSTANTS_H
