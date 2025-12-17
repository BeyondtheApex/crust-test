/**
 * BlockStateRegistry - 方块状态属性注册表
 * 
 * 提供方块状态的属性查询（是否透明、是否需要 ticking 等）
 * 由 Java 层在启动时初始化
 */

#ifndef CRUST_BLOCK_STATE_REGISTRY_H
#define CRUST_BLOCK_STATE_REGISTRY_H

#include "crust_core.h"
#include <vector>
#include <cstring>

namespace crust {

/**
 * 方块属性位标记
 */
enum class BlockFlags : uint8_t {
    None = 0,                  // 无标记
    IsEmpty = 1 << 0,          // 空气方块
    IsRandomlyTicking = 1 << 1,// 需要随机刻（作物、草方块等）
    HasFluid = 1 << 2,         // 包含流体（水、岩浆）
    IsTransparent = 1 << 3     // 透明（玻璃、空气等）
};

// 位运算符重载
inline BlockFlags operator|(BlockFlags a, BlockFlags b) {
    return static_cast<BlockFlags>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

inline BlockFlags operator&(BlockFlags a, BlockFlags b) {
    return static_cast<BlockFlags>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

inline BlockFlags operator~(BlockFlags a) {
    return static_cast<BlockFlags>(~static_cast<uint8_t>(a));
}

inline bool operator!=(BlockFlags a, BlockFlags b) {
    return static_cast<uint8_t>(a) != static_cast<uint8_t>(b);
}

inline bool operator==(BlockFlags a, BlockFlags b) {
    return static_cast<uint8_t>(a) == static_cast<uint8_t>(b);
}

/**
 * 全局方块状态注册表
 * 
 * 单例，由 Java 层初始化
 */
class BlockStateRegistry {
public:
    static BlockStateRegistry& instance();
    
    /**
     * 初始化注册表
     * @param maxStateId 最大方块状态 ID
     */
    void initialize(int maxStateId);
    
    /**
     * 设置方块属性
     * @param stateId 方块状态 ID
     * @param flags 属性标记
     */
    void setBlockFlags(uint16_t stateId, BlockFlags flags);
    
    /**
     * 获取方块属性位掩码（性能优化）
     * 一次调用获取所有属性，减少多次查询开销
     */
    BlockFlags getProperties(uint16_t stateId) const {
        if (stateId == 0) {
            return BlockFlags::IsEmpty;
        }
        if (stateId >= flags_.size()) {
            return BlockFlags::None;
        }
        return flags_[stateId];
    }
    
    /**
     * 查询方块属性（按 ID）
     */
    bool isEmpty(uint16_t stateId) const {
        return stateId == 0 || (stateId < flags_.size() && (flags_[stateId] & BlockFlags::IsEmpty) != BlockFlags::None);
    }
    
    bool isRandomlyTicking(uint16_t stateId) const {
        return stateId < flags_.size() && (flags_[stateId] & BlockFlags::IsRandomlyTicking) != BlockFlags::None;
    }
    
    bool hasFluid(uint16_t stateId) const {
        return stateId < flags_.size() && (flags_[stateId] & BlockFlags::HasFluid) != BlockFlags::None;
    }
    
    bool isTransparent(uint16_t stateId) const {
        return stateId == 0 || (stateId < flags_.size() && (flags_[stateId] & BlockFlags::IsTransparent) != BlockFlags::None);
    }
    
    /**
     * 查询方块属性（按位掩码，用于 branchless 优化）
     */
    bool isEmpty(BlockFlags props) const {
        return (props & BlockFlags::IsEmpty) != BlockFlags::None;
    }
    
    bool isRandomlyTicking(BlockFlags props) const {
        return (props & BlockFlags::IsRandomlyTicking) != BlockFlags::None;
    }
    
    bool hasFluid(BlockFlags props) const {
        return (props & BlockFlags::HasFluid) != BlockFlags::None;
    }
    
private:
    BlockStateRegistry() = default;
    
    std::vector<BlockFlags> flags_;
};

} // namespace crust

#endif // CRUST_BLOCK_STATE_REGISTRY_H
