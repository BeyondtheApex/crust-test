/**
 * GlobalComplexDataStore - 复杂数据全局管理器
 * 
 * 管理 NBT、Entity 等复杂对象，通过 uint32_t 索引访问
 */

#ifndef CRUST_GLOBAL_COMPLEX_DATA_STORE_H
#define CRUST_GLOBAL_COMPLEX_DATA_STORE_H

#include <cstdint>
#include <vector>
#include <mutex>
#include <memory>

namespace crust {

/** 无效索引 */
constexpr uint32_t INVALID_COMPLEX_ID = 0xFFFFFFFF;

/**
 * 复杂数据条目类型
 */
enum class ComplexDataType : uint8_t {
    NONE = 0,
    BLOCK_ENTITY,    // 方块实体 (箱子、熔炉等)
    ENTITY_LIST,     // 实体列表
    PENDING_TICKS,   // 待处理的 Tick
    CUSTOM           // 自定义数据
};

/**
 * 复杂数据条目
 */
struct ComplexDataEntry {
    ComplexDataType type;
    uint8_t flags;
    uint16_t reserved;
    uint32_t data_size;
    void* data;  // 指向实际数据
    
    ComplexDataEntry() 
        : type(ComplexDataType::NONE)
        , flags(0)
        , reserved(0)
        , data_size(0)
        , data(nullptr) {}
};

/**
 * 全局复杂数据存储
 * 
 * 单例模式，线程安全
 */
class GlobalComplexDataStore {
public:
    static GlobalComplexDataStore& instance();
    
    // 禁止拷贝
    GlobalComplexDataStore(const GlobalComplexDataStore&) = delete;
    GlobalComplexDataStore& operator=(const GlobalComplexDataStore&) = delete;
    
    /** 分配新条目，返回索引 */
    uint32_t allocate(ComplexDataType type);
    
    /** 释放条目 */
    void release(uint32_t id);
    
    /** 获取条目 */
    ComplexDataEntry* get(uint32_t id);
    const ComplexDataEntry* get(uint32_t id) const;
    
    /** 设置数据 */
    void setData(uint32_t id, void* data, uint32_t size);
    
    /** 获取已使用数量 */
    size_t getUsedCount() const;
    
    /** 清理所有数据 */
    void clear();

private:
    GlobalComplexDataStore();
    ~GlobalComplexDataStore();
    
    std::vector<ComplexDataEntry> entries_;
    std::vector<uint32_t> free_list_;
    mutable std::mutex mutex_;
};

} // namespace crust

#endif // CRUST_GLOBAL_COMPLEX_DATA_STORE_H
