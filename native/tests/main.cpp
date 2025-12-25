/**
 * Crust 单元测试入口
 */

#include <gtest/gtest.h>
#include <windows.h>
#include "memory/SectionDataPool.h"
#include "memory/SectionPool.h"
#include "memory/GlobalStats.h"
#include "world/World.h"

/**
 * 全局测试监听器 - 每个测试前清理所有全局状态
 * 
 * 由于多个全局单例（SectionDataPool, SectionPool, WorldManager, GlobalStats）
 * 在测试间会重用状态，导致状态污染。
 * 这个监听器确保每个测试都有干净的环境。
 */
class GlobalCleanupListener : public ::testing::EmptyTestEventListener {
    void OnTestStart(const ::testing::TestInfo&) override {
        // 1. 销毁所有世界（这会级联删除所有 ChunkColumn 和 Section）
        crust::WorldManager::getInstance().destroyAll();
        
        // 2. 重置全局统计信息
        crust::GlobalStats::getInstance().reset();
        
        // 3. 清理并重新初始化 SectionDataPool
        crust::SectionDataPool::getInstance().clearAllData();
        crust::SectionDataPool::getInstance().cleanup();
        crust::SectionDataPool::getInstance().initialize();
        
        // 4. 清理并重新初始化 SectionPool
        crust::SectionPool::getInstance().clearAllData();
        crust::SectionPool::getInstance().cleanup();
        crust::SectionPool::getInstance().initialize();
    }
};

int main(int argc, char** argv) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    ::testing::InitGoogleTest(&argc, argv);
    
    // 注册全局清理监听器
    ::testing::TestEventListeners& listeners = 
        ::testing::UnitTest::GetInstance()->listeners();
    listeners.Append(new GlobalCleanupListener());
    
    return RUN_ALL_TESTS();
}
