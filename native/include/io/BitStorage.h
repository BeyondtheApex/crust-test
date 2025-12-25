/**
 * BitStorage.h - Minecraft 兼容的位存储
 * 
 * 与 Java 的 SimpleBitStorage 格式完全兼容
 * 特点：值不跨越 long 边界，每个 long 存储固定数量的值
 */

#ifndef CRUST_BITSTORAGE_H
#define CRUST_BITSTORAGE_H

#include <cstdint>
#include <cstddef>
#include <vector>

namespace crust {
namespace io {

/**
 * Minecraft 兼容的位存储（SimpleBitStorage）
 * 
 * 关键特性：
 * - 值不跨越 long (64-bit) 边界
 * - 每个 long 存储 valuesPerLong 个值
 * - 可能有少量空间浪费（64 % bits 的尾部）
 */
class BitStorage {
public:
    /**
     * 创建空的位存储
     */
    BitStorage();
    
    /**
     * 创建指定大小和位宽的位存储
     * @param bits 每个值的位数 (1-32)
     * @param size 值的数量
     */
    BitStorage(int bits, int size);
    
    /**
     * 从现有 long 数组创建（用于反序列化）
     * @param bits 每个值的位数
     * @param size 值的数量
     * @param data long 数组
     * @param dataSize data 数组长度
     */
    BitStorage(int bits, int size, const int64_t* data, size_t dataSize);
    
    ~BitStorage() = default;
    
    // 移动语义
    BitStorage(BitStorage&& other) noexcept;
    BitStorage& operator=(BitStorage&& other) noexcept;
    
    // 禁止拷贝（可根据需要启用）
    BitStorage(const BitStorage&) = delete;
    BitStorage& operator=(const BitStorage&) = delete;
    
    // ========================================================================
    // 值操作
    // ========================================================================
    
    /**
     * 获取指定索引的值
     */
    int32_t get(int index) const;
    
    /**
     * 设置指定索引的值
     */
    void set(int index, int32_t value);
    
    /**
     * 获取并设置指定索引的值
     * @return 旧值
     */
    int32_t getAndSet(int index, int32_t value);
    
    // ========================================================================
    // 批量操作（用于编解码）
    // ========================================================================
    
    /**
     * 从原始数据填充
     * @param values size 个 int 值
     */
    void fill(const int32_t* values);
    
    /**
     * 导出到原始数据
     * @param values 输出数组，大小必须 >= size
     */
    void extract(int32_t* values) const;
    
    // ========================================================================
    // 属性
    // ========================================================================
    
    int getBits() const { return bits_; }
    int getSize() const { return size_; }
    int getValuesPerLong() const { return valuesPerLong_; }
    
    /**
     * 获取 long 数组长度
     */
    size_t getDataSize() const { return data_.size(); }
    
    /**
     * 获取 long 数组指针（用于序列化）
     */
    const int64_t* getData() const { return data_.data(); }
    
    /**
     * 获取可写的 long 数组指针（用于反序列化）
     */
    int64_t* getDataMutable() { return data_.data(); }
    
    /**
     * 计算给定位宽和大小需要的 long 数组长度
     */
    static size_t calculateDataSize(int bits, int size);
    
private:
    int bits_;              // 每个值的位数
    int size_;              // 值的数量
    int64_t mask_;          // 值掩码 (1 << bits) - 1
    int valuesPerLong_;     // 每个 long 可存储的值数量
    std::vector<int64_t> data_;  // long 数组
    
    /**
     * 计算索引对应的 long 索引
     */
    int cellIndex(int index) const;
};

} // namespace io
} // namespace crust

#endif // CRUST_BITSTORAGE_H
