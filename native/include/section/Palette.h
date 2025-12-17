/**
 * Palette - 调色板压缩
 * 
 * 用于压缩 Section 中的方块数据。当 Section 中只有少量不同方块类型时，
 * 使用调色板可以大幅减少内存占用。
 * 
 * 压缩策略:
 * - 1-2 种方块: 1 位索引 (512 字节)
 * - 3-4 种方块: 2 位索引 (1KB)
 * - 5-16 种方块: 4 位索引 (2KB)
 * - 17-256 种方块: 8 位索引 (4KB)
 * - 256+ 种方块: 直接存储 16 位 ID (8KB)
 */

#ifndef CRUST_PALETTE_H
#define CRUST_PALETTE_H

#include "crust_core.h"
#include <vector>
#include <unordered_map>

namespace crust {

/**
 * 调色板
 */
class Palette {
public:
    Palette();
    ~Palette();
    
    // ========================================================================
    // 调色板操作
    // ========================================================================
    
    /**
     * 获取调色板中 ID 对应的索引
     * @param blockId 方块状态 ID
     * @return 调色板索引，如果不存在则添加
     */
    int getOrAddIndex(uint16_t blockId);
    
    /**
     * 获取索引对应的方块 ID
     * @param index 调色板索引
     * @return 方块状态 ID
     */
    uint16_t getBlockId(int index) const;
    
    /**
     * 获取调色板大小
     */
    size_t size() const { return palette_.size(); }
    
    /**
     * 清空调色板
     */
    void clear();
    
    /**
     * 检查 ID 是否在调色板中
     */
    bool contains(uint16_t blockId) const;
    
    // ========================================================================
    // 位宽计算
    // ========================================================================
    
    /**
     * 获取当前所需的位宽
     */
    int getBitsPerEntry() const;
    
    /**
     * 根据调色板大小计算位宽
     */
    static int calculateBits(size_t paletteSize);
    
    // ========================================================================
    // 序列化
    // ========================================================================
    
    /**
     * 获取调色板数据用于序列化
     */
    const std::vector<uint16_t>& getData() const { return palette_; }
    
    /**
     * 从数据恢复调色板
     */
    void setData(const std::vector<uint16_t>& data);
    
private:
    std::vector<uint16_t> palette_;           // 索引 -> ID
    std::unordered_map<uint16_t, int> idToIndex_;  // ID -> 索引
};

// ============================================================================
// 位压缩数据存储
// ============================================================================

/**
 * 压缩的方块数据存储
 */
class CompressedBlockStorage {
public:
    CompressedBlockStorage();
    ~CompressedBlockStorage();
    
    /**
     * 从完整数据压缩
     * @param blocks 4096 个方块 ID
     * @return 是否成功压缩
     */
    bool compress(const uint16_t* blocks);
    
    /**
     * 解压到完整数据
     * @param blocks 输出 4096 个方块 ID
     */
    void decompress(uint16_t* blocks) const;
    
    /**
     * 获取指定索引的方块 ID
     */
    uint16_t get(int index) const;
    
    /**
     * 设置指定索引的方块 ID
     * @return 如果需要重新压缩返回 true
     */
    bool set(int index, uint16_t blockId);
    
    /**
     * 获取内存使用量
     */
    size_t getMemoryUsage() const;
    
    /**
     * 检查是否使用调色板压缩
     */
    bool isCompressed() const { return bitsPerEntry_ < 16; }
    
    /**
     * 获取位宽
     */
    int getBitsPerEntry() const { return bitsPerEntry_; }
    
    /**
     * 获取调色板
     */
    const Palette& getPalette() const { return palette_; }
    
private:
    Palette palette_;
    std::vector<uint64_t> data_;  // 压缩的位数据
    int bitsPerEntry_;            // 每个条目的位数
    
    // 从位数组获取值
    uint16_t getBits(int index) const;
    
    // 设置位数组的值
    void setBits(int index, uint16_t value);
    
    // 重新分配数据
    void reallocate(int newBits);
};

} // namespace crust

#endif // CRUST_PALETTE_H
