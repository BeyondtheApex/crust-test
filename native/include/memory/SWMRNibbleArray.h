/**
 * SWMRNibbleArray - 单写多读 Nibble 数组
 * 
 * 参考 Starlight 的 SWMRNibbleArray 设计，提供：
 * 1. 无锁读取 (lock-free reads)
 * 2. 原子写入 (atomic writes)  
 * 3. 双缓冲更新 (double-buffered updates)
 * 4. 延迟可见性 (deferred visibility)
 * 
 * 内存布局：
 * - 2048 字节 "更新中" 缓冲区 (writers write here)
 * - 2048 字节 "可见" 缓冲区 (readers read from here)
 * - 状态标志 (初始化状态、脏标记等)
 */

#ifndef CRUST_SWMR_NIBBLE_ARRAY_H
#define CRUST_SWMR_NIBBLE_ARRAY_H

#include "crust_core.h"
#include <atomic>
#include <cstring>
#include <memory>

namespace crust {

/**
 * Nibble 数组初始化状态
 */
enum class NibbleState : uint8_t {
    UNINIT = 0,     // 未初始化 (逻辑上全为 0)
    INIT = 1,       // 已初始化 (有实际数据)
    HIDDEN = 2      // 隐藏 (逻辑上存在但对外不可见，用于方块光的特殊处理)
};

/**
 * SWMRNibbleArray - 单写多读 Nibble 数组
 * 
 * 特性：
 * - 4096 个 nibbles (半字节), 存储为 2048 字节
 * - 支持无锁并发读取
 * - 写入后需要调用 updateVisible() 使更改对读者可见
 * 
 * 索引布局 (与 SectionData 一致):
 * index = (y << 8) | (z << 4) | x
 * 其中 x, y, z 都是 0-15
 */
class SWMRNibbleArray {
public:
    static constexpr size_t ARRAY_SIZE = 2048;  // 4096 nibbles = 2048 bytes
    
    // ========================================================================
    // 构造与析构
    // ========================================================================
    
    /**
     * 默认构造 - 创建 UNINIT 状态的数组
     */
    SWMRNibbleArray();
    
    /**
     * 从现有数据构造
     * @param data 2048 字节的 nibble 数据
     * @param nullNibble 是否将 nullptr 视为全 0
     */
    explicit SWMRNibbleArray(const uint8_t* data, bool nullNibble = true);
    
    ~SWMRNibbleArray();
    
    // 禁止拷贝（涉及原子操作）
    SWMRNibbleArray(const SWMRNibbleArray&) = delete;
    SWMRNibbleArray& operator=(const SWMRNibbleArray&) = delete;
    
    // 允许移动
    SWMRNibbleArray(SWMRNibbleArray&& other) noexcept;
    SWMRNibbleArray& operator=(SWMRNibbleArray&& other) noexcept;
    
    // ========================================================================
    // 读取操作 (可并发)
    // ========================================================================
    
    /**
     * 从"可见"缓冲区读取 (用于渲染/网络)
     * 无锁，可并发
     * @param index nibble 索引 (0-4095)
     * @return nibble 值 (0-15)
     */
    uint8_t getVisible(int index) const;
    
    /**
     * 从"可见"缓冲区读取 (xyz 坐标版本)
     */
    uint8_t getVisible(int x, int y, int z) const {
        return getVisible((y << 8) | (z << 4) | x);
    }
    
    /**
     * 从"更新中"缓冲区读取 (用于光照传播计算)
     * 无锁，可并发
     * @param index nibble 索引 (0-4095)
     * @return nibble 值 (0-15)
     */
    uint8_t getUpdating(int index) const;
    
    /**
     * 从"更新中"缓冲区读取 (xyz 坐标版本)
     */
    uint8_t getUpdating(int x, int y, int z) const {
        return getUpdating((y << 8) | (z << 4) | x);
    }
    
    // ========================================================================
    // 写入操作 (单写)
    // ========================================================================
    
    /**
     * 写入到"更新中"缓冲区
     * 写入后需要调用 updateVisible() 使更改可见
     * @param index nibble 索引 (0-4095)
     * @param value nibble 值 (0-15)
     */
    void set(int index, int value);
    
    /**
     * 写入到"更新中"缓冲区 (xyz 坐标版本)
     */
    void set(int x, int y, int z, int value) {
        set((y << 8) | (z << 4) | x, value);
    }
    
    /**
     * 将"更新中"缓冲区的内容复制到"可见"缓冲区
     * @return true 如果有实际更改需要通知客户端
     */
    bool updateVisible();
    
    // ========================================================================
    // 状态管理
    // ========================================================================
    
    /**
     * 检查是否已初始化
     */
    bool isInitialised() const { return state_ != NibbleState::UNINIT; }
    
    /**
     * 检查"更新中"缓冲区是否已初始化
     */
    bool isInitialisedUpdating() const { return updatingState_ != NibbleState::UNINIT; }
    
    /**
     * 检查"可见"缓冲区是否为 null (未初始化或隐藏)
     */
    bool isNullNibbleVisible() const { 
        return state_ == NibbleState::UNINIT || state_ == NibbleState::HIDDEN; 
    }
    
    /**
     * 检查是否有未同步的更改
     */
    bool isDirty() const { return dirty_.load(std::memory_order_relaxed); }
    
    /**
     * 设置为隐藏状态 (方块光特殊处理)
     */
    void setHidden() { state_ = NibbleState::HIDDEN; }
    
    /**
     * 设置为非 null 状态
     */
    void setNonNull() { 
        if (state_ == NibbleState::HIDDEN) {
            state_ = NibbleState::INIT;
        }
    }
    
    /**
     * 初始化 (确保有数据缓冲区)
     */
    void ensureInitialised();
    
    // ========================================================================
    // 数据访问 (用于序列化)
    // ========================================================================
    
    /**
     * 获取"可见"缓冲区的原始指针 (用于网络发送)
     * @return 2048 字节的数据，或 nullptr
     */
    const uint8_t* getVisibleData() const { return visible_.get(); }
    
    /**
     * 获取"更新中"缓冲区的原始指针
     */
    const uint8_t* getUpdatingData() const { return updating_.get(); }
    
    /**
     * 从原版 Minecraft DataLayer 转换
     */
    static SWMRNibbleArray fromVanilla(const uint8_t* vanillaData);
    
    /**
     * 转换为原版 Minecraft DataLayer 格式
     * @return 新分配的 2048 字节数组，调用者负责释放
     */
    uint8_t* toVanillaNibble() const;
    
private:
    // 使用 unique_ptr 管理内存
    std::unique_ptr<uint8_t[]> updating_;   // "更新中" 缓冲区 (writer writes here)
    std::unique_ptr<uint8_t[]> visible_;    // "可见" 缓冲区 (readers read from here)
    
    NibbleState updatingState_;             // 更新中缓冲区状态
    NibbleState state_;                     // 可见缓冲区状态
    
    std::atomic<bool> dirty_;               // 是否有未同步的更改
    
    // ========================================================================
    // 内部辅助
    // ========================================================================
    
    static inline uint8_t getNibble(const uint8_t* array, int index) {
        if (!array) return 0;
        uint8_t byte = array[index >> 1];
        int shift = (index & 1) << 2;
        return (byte >> shift) & 0x0F;
    }
    
    static inline void setNibble(uint8_t* array, int index, int value) {
        if (!array) return;
        int byteIdx = index >> 1;
        uint8_t& byte = array[byteIdx];
        if (index & 1) {
            byte = (byte & 0x0F) | ((value & 0x0F) << 4);
        } else {
            byte = (byte & 0xF0) | (value & 0x0F);
        }
    }
};

} // namespace crust

#endif // CRUST_SWMR_NIBBLE_ARRAY_H
