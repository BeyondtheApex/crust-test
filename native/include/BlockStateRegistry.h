/**
 * BlockStateRegistry - 方块状态属性注册表 (共享内存版)
 * 
 * 设计目标:
 * 1. 共享内存友好 - 固定大小，无指针，可跨进程读取
 * 2. 缓存友好 - 4字节 packed 结构，一次读取全属性
 * 3. GUI 工具可直接 MapViewOfFile 读取
 * 
 * 内存布局 (约 258 KB):
 * ┌─────────────────────────────────────────┐
 * │ SharedBlockRegistryHeader (64 bytes)    │
 * │   magic, version, maxStateId, palette   │
 * ├─────────────────────────────────────────┤
 * │ BlockStateData[65536] (256 KB)          │
 * │   每个状态 4 字节 packed                 │
 * ├─────────────────────────────────────────┤
 * │ MapColorPalette[64] (256 bytes)         │
 * │   mapColorId -> RGBA                    │
 * └─────────────────────────────────────────┘
 */

#ifndef CRUST_BLOCK_STATE_REGISTRY_H
#define CRUST_BLOCK_STATE_REGISTRY_H

#include "crust_core.h"
#include <cstdint>
#include <cstring>
#include <atomic>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace crust {

// ============================================================================
// 常量定义
// ============================================================================

constexpr uint32_t BLOCK_REGISTRY_MAGIC = 0x52425243;  // "CRBR" (Crust Block Registry)
constexpr uint32_t BLOCK_REGISTRY_VERSION = 1;
constexpr size_t MAX_BLOCK_STATES = 65536;
constexpr size_t MAP_COLOR_PALETTE_SIZE = 64;  // Minecraft MapColor 有 64 种

// 注意：共享内存名称现在动态生成，包含 PID
// 格式: "Local\\crust_block_registry_{pid}" (Windows)
// 格式: "/crust_block_registry_{pid}" (POSIX)

// ============================================================================
// 方块属性位标记
// ============================================================================

enum class BlockFlags : uint8_t {
    None = 0,
    IsEmpty = 1 << 0,              // 空气方块
    IsRandomlyTicking = 1 << 1,    // 需要随机刻
    HasFluid = 1 << 2,             // 包含流体
    IsTransparent = 1 << 3,        // 透明
    IsLeaf = 1 << 4,               // 树叶
    BlocksMotion = 1 << 5,         // 阻挡移动
    IsConditionallyOpaque = 1 << 6 // 条件性不透明
};

enum FaceOcclusion : uint8_t {
    FACE_NONE   = 0,
    FACE_DOWN   = 1 << 0,
    FACE_UP     = 1 << 1,
    FACE_NORTH  = 1 << 2,
    FACE_SOUTH  = 1 << 3,
    FACE_WEST   = 1 << 4,
    FACE_EAST   = 1 << 5,
    FACE_ALL    = 0x3F
};

// BlockFlags 运算符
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

// ============================================================================
// Packed 方块状态数据 (4 字节，缓存友好)
// ============================================================================

/**
 * 单个方块状态的所有属性，紧凑打包为 4 字节
 * 使用 union 支持快速整体读写
 */
union BlockStateData {
    struct {
        uint8_t flags;          // [0] BlockFlags 位掩码
        uint8_t lightInfo;      // [1] 高4位: emission(0-15), 低4位: opacity(0-15)
        uint8_t faceOcclusion;  // [2] 面遮挡掩码 (6位)
        uint8_t mapColorId;     // [3] 地图颜色索引 (0-63)
    };
    uint32_t packed;            // 整体读写 (原子性)
    
    // Helper methods
    uint8_t getEmission() const { return (lightInfo >> 4) & 0xF; }
    uint8_t getOpacity() const { return lightInfo & 0xF; }
    void setEmission(uint8_t v) { lightInfo = (lightInfo & 0x0F) | ((v & 0xF) << 4); }
    void setOpacity(uint8_t v) { lightInfo = (lightInfo & 0xF0) | (v & 0xF); }
};
static_assert(sizeof(BlockStateData) == 4, "BlockStateData must be 4 bytes");

// ============================================================================
// 共享内存头部
// ============================================================================

struct alignas(64) SharedBlockRegistryHeader {
    uint32_t magic;             // BLOCK_REGISTRY_MAGIC
    uint32_t version;           // BLOCK_REGISTRY_VERSION
    uint32_t maxStateId;        // 当前注册的最大状态 ID
    uint32_t paletteVersion;    // 调色盘版本 (变化时 GUI 重新拉取)
    uint64_t timestamp;         // 最后更新时间戳
    uint8_t  padding[40];       // 填充到 64 字节
};
static_assert(sizeof(SharedBlockRegistryHeader) == 64, "Header must be 64 bytes");

// ============================================================================
// 完整的共享内存布局
// ============================================================================

struct SharedBlockRegistry {
    SharedBlockRegistryHeader header;
    BlockStateData states[MAX_BLOCK_STATES];      // 256 KB
    uint32_t colorPalette[MAP_COLOR_PALETTE_SIZE]; // 256 bytes (RGBA)
};
// 总计: 64 + 262144 + 256 = 262464 bytes ≈ 256.3 KB

// ============================================================================
// BlockStateRegistry - 管理器类
// ============================================================================

/**
 * 全局方块状态注册表管理器
 * 
 * 使用共享内存存储，GUI 工具可直接读取
 */
class BlockStateRegistry {
public:
    static BlockStateRegistry& instance();
    
    /**
     * 初始化注册表 (创建共享内存)
     * @param maxStateId 最大方块状态 ID
     */
    void initialize(int maxStateId);
    
    /**
     * 关闭注册表 (释放共享内存)
     */
    void shutdown();
    
    /**
     * 设置方块属性
     */
    void setBlockFlags(uint16_t stateId, BlockFlags flags) {
        if (data_ && stateId < MAX_BLOCK_STATES) {
            data_->states[stateId].flags = static_cast<uint8_t>(flags);
        }
    }
    
    /**
     * 设置光照属性
     */
    void setLightProperties(uint16_t stateId, uint8_t emission, uint8_t opacity) {
        if (data_ && stateId < MAX_BLOCK_STATES) {
            data_->states[stateId].setEmission(emission);
            data_->states[stateId].setOpacity(opacity);
        }
    }
    
    /**
     * 设置面遮挡属性
     */
    void setFaceOcclusion(uint16_t stateId, uint8_t faceOcclusion) {
        if (data_ && stateId < MAX_BLOCK_STATES) {
            data_->states[stateId].faceOcclusion = faceOcclusion;
        }
    }
    
    /**
     * 设置地图颜色 ID
     */
    void setMapColor(uint16_t stateId, uint8_t colorId) {
        if (data_ && stateId < MAX_BLOCK_STATES) {
            data_->states[stateId].mapColorId = colorId;
        }
    }
    
    /**
     * 设置调色盘颜色 (RGBA)
     */
    void setPaletteColor(uint8_t colorId, uint32_t rgba) {
        if (data_ && colorId < MAP_COLOR_PALETTE_SIZE) {
            data_->colorPalette[colorId] = rgba;
        }
    }
    
    // ========================================================================
    // O(1) 查询方法
    // ========================================================================
    
    uint8_t getEmission(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return 0;
        return data_->states[stateId].getEmission();
    }
    
    uint8_t getOpacity(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return 15;
        return data_->states[stateId].getOpacity();
    }
    
    uint8_t getFaceOcclusion(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return FACE_ALL;
        return data_->states[stateId].faceOcclusion;
    }
    
    uint8_t getMapColorId(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return 0;
        return data_->states[stateId].mapColorId;
    }
    
    BlockFlags getProperties(uint16_t stateId) const {
        if (stateId == 0) return BlockFlags::IsEmpty;
        if (!data_ || stateId >= MAX_BLOCK_STATES) return BlockFlags::None;
        return static_cast<BlockFlags>(data_->states[stateId].flags);
    }
    
    /**
     * 获取完整的 packed 状态 (一次内存访问)
     */
    BlockStateData getState(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) {
            BlockStateData empty{};
            return empty;
        }
        return data_->states[stateId];
    }
    
    bool canLightPassFromDirection(uint16_t stateId, int direction) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].faceOcclusion & (1 << direction)) == 0;
    }
    
    bool isConditionallyOpaque(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].flags & static_cast<uint8_t>(BlockFlags::IsConditionallyOpaque)) != 0;
    }
    
    bool isEmpty(uint16_t stateId) const {
        if (stateId == 0) return true;
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].flags & static_cast<uint8_t>(BlockFlags::IsEmpty)) != 0;
    }
    
    bool isRandomlyTicking(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].flags & static_cast<uint8_t>(BlockFlags::IsRandomlyTicking)) != 0;
    }
    
    bool hasFluid(uint16_t stateId) const {
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].flags & static_cast<uint8_t>(BlockFlags::HasFluid)) != 0;
    }
    
    bool isTransparent(uint16_t stateId) const {
        if (stateId == 0) return true;
        if (!data_ || stateId >= MAX_BLOCK_STATES) return false;
        return (data_->states[stateId].flags & static_cast<uint8_t>(BlockFlags::IsTransparent)) != 0;
    }
    
    // 兼容旧 API
    bool isEmpty(BlockFlags props) const {
        return (props & BlockFlags::IsEmpty) != BlockFlags::None;
    }
    bool isRandomlyTicking(BlockFlags props) const {
        return (props & BlockFlags::IsRandomlyTicking) != BlockFlags::None;
    }
    bool hasFluid(BlockFlags props) const {
        return (props & BlockFlags::HasFluid) != BlockFlags::None;
    }
    
    /**
     * 获取 BlockStateData 数组指针 (用于批量查询, 避免逐元素虚调用)
     * @return states 数组指针，或 nullptr 如未初始化
     */
    const BlockStateData* getStatesArray() const {
        return data_ ? data_->states : nullptr;
    }
    
    /**
     * 获取共享内存数据指针 (用于导出)
     */
    const SharedBlockRegistry* getSharedData() const { return data_; }
    
    /**
     * 获取共享内存名称 (供 GUI/ProcessRegistry 使用)
     */
    const std::string& getSharedMemoryName() const { return shmName_; }
    
private:
    BlockStateRegistry();
    ~BlockStateRegistry();
    
    SharedBlockRegistry* data_ = nullptr;
    std::string shmName_;  // 动态共享内存名称
    
#ifdef _WIN32
    HANDLE hMapFile_ = nullptr;
#else
    int shmFd_ = -1;
#endif
};

} // namespace crust

#endif // CRUST_BLOCK_STATE_REGISTRY_H
