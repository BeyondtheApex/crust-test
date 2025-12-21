/**
 * ChunkColumn 单元测试
 */

#include "world/ChunkColumn.h"
#include "section/Section.h"
#include <gtest/gtest.h>

using namespace crust;

class ChunkColumnTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 创建测试用 ChunkColumn
        column = new ChunkColumn(0, 0);
    }
    
    void TearDown() override {
        // 清理 Section
        for (int sy = ChunkColumn::MIN_SECTION_Y; sy <= ChunkColumn::MAX_SECTION_Y; ++sy) {
            Section* section = column->getSection(sy);
            if (section) {
                delete section;
            }
        }
        delete column;
    }
    
    ChunkColumn* column;
};

// ============================================================================
// 基础功能测试
// ============================================================================

TEST_F(ChunkColumnTest, ConstructorInitialization) {
    EXPECT_EQ(column->getChunkX(), 0);
    EXPECT_EQ(column->getChunkZ(), 0);
    EXPECT_EQ(column->getSectionCount(), 0);
}

TEST_F(ChunkColumnTest, SetAndGetSection) {
    Section* section = new Section();
    column->setSection(0, section);
    
    EXPECT_EQ(column->getSection(0), section);
    EXPECT_TRUE(column->hasSection(0));
    EXPECT_EQ(column->getSectionCount(), 1);
}

TEST_F(ChunkColumnTest, RemoveSection) {
    Section* section = new Section();
    column->setSection(0, section);
    
    column->removeSection(0);
    delete section;
    
    EXPECT_EQ(column->getSection(0), nullptr);
    EXPECT_FALSE(column->hasSection(0));
    EXPECT_EQ(column->getSectionCount(), 0);
}

TEST_F(ChunkColumnTest, MultipleSections) {
    // 添加多个 Section
    for (int i = 0; i < 10; ++i) {
        Section* section = new Section();
        column->setSection(i, section);
    }
    
    EXPECT_EQ(column->getSectionCount(), 10);
    
    // 验证所有 Section 都存在
    for (int i = 0; i < 10; ++i) {
        EXPECT_TRUE(column->hasSection(i));
        EXPECT_NE(column->getSection(i), nullptr);
    }
}

// ============================================================================
// 边界测试
// ============================================================================

TEST_F(ChunkColumnTest, BoundaryValues) {
    // 测试最小 Y
    Section* minSection = new Section();
    column->setSection(ChunkColumn::MIN_SECTION_Y, minSection);
    EXPECT_EQ(column->getSection(ChunkColumn::MIN_SECTION_Y), minSection);
    
    // 测试最大 Y
    Section* maxSection = new Section();
    column->setSection(ChunkColumn::MAX_SECTION_Y, maxSection);
    EXPECT_EQ(column->getSection(ChunkColumn::MAX_SECTION_Y), maxSection);
    
    EXPECT_EQ(column->getSectionCount(), 2);
}

TEST_F(ChunkColumnTest, OutOfBounds) {
    Section* section = new Section();
    
    // 超出范围应该无效
    column->setSection(ChunkColumn::MIN_SECTION_Y - 1, section);
    EXPECT_FALSE(column->hasSection(ChunkColumn::MIN_SECTION_Y - 1));
    
    column->setSection(ChunkColumn::MAX_SECTION_Y + 1, section);
    EXPECT_FALSE(column->hasSection(ChunkColumn::MAX_SECTION_Y + 1));
    
    delete section;
}

// ============================================================================
// 非空状态测试
// ============================================================================

TEST_F(ChunkColumnTest, NonEmptyStatus) {
    Section* section = new Section();
    column->setSection(0, section);
    
    // 初始状态应该是空的
    EXPECT_FALSE(column->isSectionNonEmpty(0));
    
    // 更新为非空
    column->updateNonEmptyStatus(0, true);
    EXPECT_TRUE(column->isSectionNonEmpty(0));
    
    // 更新为空
    column->updateNonEmptyStatus(0, false);
    EXPECT_FALSE(column->isSectionNonEmpty(0));
}

// ============================================================================
// 高度图测试
// ============================================================================

TEST_F(ChunkColumnTest, HighestSectionEmpty) {
    // 空 Column 应该返回无效值
    int highest = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest, ChunkColumn::MIN_SECTION_Y - 1);
}

TEST_F(ChunkColumnTest, HighestSectionSingle) {
    Section* section = new Section();
    column->setSection(5, section);
    column->updateNonEmptyStatus(5, true);
    
    int highest = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest, 5);
}

TEST_F(ChunkColumnTest, HighestSectionMultiple) {
    // 添加多个非空 Section
    for (int i = 0; i < 10; ++i) {
        Section* section = new Section();
        column->setSection(i, section);
        column->updateNonEmptyStatus(i, true);
    }
    
    int highest = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest, 9);
}

TEST_F(ChunkColumnTest, LowestSectionEmpty) {
    int lowest = column->getLowestNonEmptySectionY();
    EXPECT_EQ(lowest, ChunkColumn::MAX_SECTION_Y + 1);
}

TEST_F(ChunkColumnTest, LowestSectionSingle) {
    Section* section = new Section();
    column->setSection(-10, section);
    column->updateNonEmptyStatus(-10, true);
    
    int lowest = column->getLowestNonEmptySectionY();
    EXPECT_EQ(lowest, -10);
}

// ============================================================================
// 缓存失效测试
// ============================================================================

TEST_F(ChunkColumnTest, CacheInvalidation) {
    // 添加 Section
    Section* section = new Section();
    column->setSection(5, section);
    column->updateNonEmptyStatus(5, true);
    
    int highest1 = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest1, 5);
    
    // 添加更高的 Section
    Section* section2 = new Section();
    column->setSection(10, section2);
    column->updateNonEmptyStatus(10, true);
    
    int highest2 = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest2, 10);
    
    // 移除最高 Section
    column->updateNonEmptyStatus(10, false);
    column->invalidateHeightCache();
    
    int highest3 = column->getHighestNonEmptySectionY();
    EXPECT_EQ(highest3, 5);
}

// ============================================================================
// 稀疏存储测试
// ============================================================================

TEST_F(ChunkColumnTest, SparseStorage) {
    // 在非连续位置添加 Section
    // 注意: 范围是 -128 到 127
    std::vector<int> positions = {-100, -50, 0, 50, 100};
    
    for (int pos : positions) {
        Section* section = new Section();
        column->setSection(pos, section);
    }
    
    EXPECT_EQ(column->getSectionCount(), positions.size());
    
    // 验证所有位置
    for (int pos : positions) {
        EXPECT_TRUE(column->hasSection(pos));
    }
    
    // 验证中间位置为空
    EXPECT_FALSE(column->hasSection(-75));
    EXPECT_FALSE(column->hasSection(25));
}

TEST_F(ChunkColumnTest, NonEmptyCount) {
    // 添加 Section 并设置非空状态
    for (int i = 0; i < 5; ++i) {
        Section* section = new Section();
        column->setSection(i, section);
        column->updateNonEmptyStatus(i, i % 2 == 0); // 偶数为非空
    }
    
    int nonEmptyCount = column->getNonEmptySectionCount();
    EXPECT_EQ(nonEmptyCount, 3); // 0, 2, 4
}
