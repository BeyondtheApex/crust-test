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
    IsTransparent = 1 << 3,    // 透明（玻璃、空气等）
    IsLeaf = 1 << 4,           // 树叶（用于高度图计算）
    BlocksMotion = 1 << 5,     // 阻挡移动（实心方块）
    IsConditionallyOpaque = 1 << 6  // 条件性不透明（楼梯、台阶等需VoxelShape检测）
};

/**
 * 面遮挡位标记 - 每个方向的遮挡状态
 * 用于非完整方块（楼梯、台阶）的光照传播检测
 * 每个方块状态对应6位，表示6个方向是否遮挡光照
 */
enum FaceOcclusion : uint8_t {
    FACE_NONE   = 0,       // 不遮挡任何面
    FACE_DOWN   = 1 << 0,  // -Y (底面)
    FACE_UP     = 1 << 1,  // +Y (顶面)
    FACE_NORTH  = 1 << 2,  // -Z
    FACE_SOUTH  = 1 << 3,  // +Z
    FACE_WEST   = 1 << 4,  // -X
    FACE_EAST   = 1 << 5,  // +X
    FACE_ALL    = 0x3F     // 遮挡所有面（完全不透明方块）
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
     * 设置方块光照属性 (全局 LUT 优化)
     * @param stateId 方块状态 ID
     * @param emission 发光等级 (0-15)
     * @param opacity 不透明度 (0-15, 0=完全透明, 15=完全不透明)
     */
    void setLightProperties(uint16_t stateId, uint8_t emission, uint8_t opacity);
    
    /**
     * 设置方块面遮挡属性 (VoxelShape 优化)
     * @param stateId 方块状态 ID
     * @param faceOcclusion 6位的面遮挡掩码
     */
    void setFaceOcclusion(uint16_t stateId, uint8_t faceOcclusion);
    
    /**
     * O(1) 查询方块发光等级
     */
    uint8_t getEmission(uint16_t stateId) const {
        if (stateId >= 65536) return 0;
        return emission_[stateId];
    }
    
    /**
     * O(1) 查询方块不透明度
     */
    uint8_t getOpacity(uint16_t stateId) const {
        if (stateId >= 65536) return 15;  // 默认不透明
        return opacity_[stateId];
    }
    
    /**
     * O(1) 查询方块面遮挡掩码
     * @return 6位的面遮挡掩码, 用于光照传播
     */
    uint8_t getFaceOcclusion(uint16_t stateId) const {
        if (stateId >= 65536) return FACE_ALL;
        return faceOcclusion_[stateId];
    }
    
    /**
     * 检查光照是否可以从指定方向穿过方块
     * @param stateId 方块状态 ID
     * @param direction 方向索引 (0=下, 1=上, 2=北, 3=南, 4=西, 5=东)
     * @return true 表示光照可以穿过
     */
    bool canLightPassFromDirection(uint16_t stateId, int direction) const {
        if (stateId >= 65536) return false;
        return (faceOcclusion_[stateId] & (1 << direction)) == 0;
    }
    
    /**
     * 是否为条件性不透明方块 (需要面检测)
     */
    bool isConditionallyOpaque(uint16_t stateId) const {
        if (stateId >= flags_.size()) return false;
        return (flags_[stateId] & BlockFlags::IsConditionallyOpaque) != BlockFlags::None;
    }
    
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
    BlockStateRegistry();
    
    std::vector<BlockFlags> flags_;
    
    // 光照属性全局查找表 (LUT) - 预分配65536项,O(1)查询
    uint8_t emission_[65536];      // 发光等级 0-15
    uint8_t opacity_[65536];       // 不透明度 0-15
    uint8_t faceOcclusion_[65536]; // 面遮挡掩码 (6位)
};

} // namespace crust

#endif // CRUST_BLOCK_STATE_REGISTRY_H
