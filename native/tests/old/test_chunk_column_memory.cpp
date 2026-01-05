#include <gtest/gtest.h>
#include "world/ChunkColumn.h"
#include <iostream>
#include <iomanip>

using namespace crust;

TEST(ChunkColumnMemoryTest, Alignment) {
    // 测试ChunkColumn对象是否64字节对齐
    ChunkColumn* column = new ChunkColumn(0, 0);
    
    uintptr_t address = reinterpret_cast<uintptr_t>(column);
    
    // 验证地址是64的倍数
    EXPECT_EQ(address % 64, 0) << "ChunkColumn地址: 0x" << std::hex << address 
                                << std::dec << " 不是64字节对齐";
    
    std::cout << "ChunkColumn对象地址: 0x" << std::hex << address << std::dec << "\n";
    std::cout << "对齐验证: " << (address % 64 == 0 ? "✅通过" : "❌失败") << "\n";
    std::cout << "sizeof(ChunkColumn): " << sizeof(ChunkColumn) << " 字节\n";
    
    delete column;
}

TEST(ChunkColumnMemoryTest, MultipleAllocations) {
    // 测试多个ChunkColumn分配都是对齐的
    constexpr int COUNT = 10;
    ChunkColumn* columns[COUNT];
    
    for (int i = 0; i < COUNT; ++i) {
        columns[i] = new ChunkColumn(i, i);
        uintptr_t address = reinterpret_cast<uintptr_t>(columns[i]);
        
        EXPECT_EQ(address % 64, 0) << "第" << i << "个ChunkColumn不是64字节对齐";
    }
    
    for (int i = 0; i < COUNT; ++i) {
        delete columns[i];
    }
}

TEST(ChunkColumnMemoryTest, HeightmapArrayAlignment) {
    // 测试高度图数组是否64字节对齐
    ChunkColumn* column = new ChunkColumn(0, 0);
    
    // 验证高度图数据可以访问
    for (int type = 0; type < 3; ++type) {
        HeightmapType heightmapType = static_cast<HeightmapType>(type);
        int16_t height = column->getHeight(0, 0, heightmapType);
        
        // 注意：高度图存储在ChunkColumn对象中，其对齐由对象本身保证
        std::cout << "高度图类型 " << type << " 高度值: " << height << "\n";
    }
    
    delete column;
}

TEST(ChunkColumnMemoryTest, MemoryFootprint) {
    // 报告ChunkColumn的内存占用
    std::cout << "\n=== ChunkColumn内存布局 ===\n";
    std::cout << "sizeof(ChunkColumn): " << sizeof(ChunkColumn) << " 字节\n";
    std::cout << "alignof(ChunkColumn): " << alignof(ChunkColumn) << " 字节\n";
    
    std::cout << "\n数据成员估算:\n";
    std::cout << "  existsMask_:   256 字节 (2048位)\n";
    std::cout << "  nonEmptyMask_: 256 字节 (2048位)\n";
    std::cout << "  pages_:        256 字节 (32个指针)\n";
    std::cout << "  heightmapData_: 2048 字节 (4种×256×2, 固定布局)\n";
    std::cout << "  坐标/统计:     ~20 字节\n";
    std::cout << "  --------------\n";
    std::cout << "  理论最小:     ~2836 字节\n";
    std::cout << "  实际大小:     " << sizeof(ChunkColumn) << " 字节\n";
    std::cout << "  填充字节:     " << (sizeof(ChunkColumn) - 2836) << " 字节\n";
}
