/**
 * World 单元测试
 */

#include <gtest/gtest.h>
#include "world/World.h"

using namespace crust;

class WorldTest : public ::testing::Test {
protected:
    World* world;
    
    void SetUp() override {
        world = new World(0, false); // 服务端
    }
    
    void TearDown() override {
        delete world;
    }
};

// 测试属性
TEST_F(WorldTest, Properties) {
    EXPECT_EQ(world->getWorldId(), 0);
    EXPECT_FALSE(world->isClient());
}

// 测试方块操作
TEST_F(WorldTest, BlockOperations) {
    world->setBlock(100, 64, 200, 42);
    EXPECT_EQ(world->getBlock(100, 64, 200), 42);
}

// 测试负坐标
TEST_F(WorldTest, NegativeCoords) {
    world->setBlock(-100, -64, -200, 123);
    EXPECT_EQ(world->getBlock(-100, -64, -200), 123);
}

// 测试 Section 管理
TEST_F(WorldTest, SectionManagement) {
    EXPECT_FALSE(world->hasSection(0, 0, 0));
    
    world->loadSection(0, 0, 0);
    EXPECT_TRUE(world->hasSection(0, 0, 0));
    
    // unloadSection 只释放 SectionData，Section 句柄仍然存在
    world->unloadSection(0, 0, 0);
    EXPECT_TRUE(world->hasSection(0, 0, 0));  // 句柄仍然存在
    
    // 使用 unloadChunk 来删除整个 chunk
    world->unloadChunk(0, 0);
    EXPECT_FALSE(world->hasSection(0, 0, 0));
}

// 测试脏区块追踪
TEST_F(WorldTest, DirtyTracking) {
    world->setBlock(0, 0, 0, 1);
    
    int64_t dirtyPos[10];
    int count = world->getDirtySections(dirtyPos, 10);
    EXPECT_EQ(count, 1);
    
    // 再次获取应该为空
    count = world->getDirtySections(dirtyPos, 10);
    EXPECT_EQ(count, 0);
}

// 测试客户端世界
TEST(WorldClientTest, NoDirtyTracker) {
    World* clientWorld = new World(1, true);
    
    EXPECT_TRUE(clientWorld->isClient());
    
    // 客户端没有脏区块追踪
    clientWorld->setBlock(0, 0, 0, 1);
    int64_t dirtyPos[10];
    int count = clientWorld->getDirtySections(dirtyPos, 10);
    EXPECT_EQ(count, 0);
    
    delete clientWorld;
}

// 测试世界管理器
class WorldManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        WorldManager::getInstance().destroyAll();
    }
    
    void TearDown() override {
        WorldManager::getInstance().destroyAll();
    }
};

TEST_F(WorldManagerTest, CreateAndGet) {
    World* w1 = WorldManager::getInstance().createWorld(0, false);
    EXPECT_NE(w1, nullptr);
    
    World* w2 = WorldManager::getInstance().getWorld(0);
    EXPECT_EQ(w1, w2);
}

TEST_F(WorldManagerTest, MultipleWorlds) {
    WorldManager::getInstance().createWorld(0, false);
    WorldManager::getInstance().createWorld(1, true);
    WorldManager::getInstance().createWorld(-1, false);
    
    EXPECT_EQ(WorldManager::getInstance().getWorldCount(), 3);
}

TEST_F(WorldManagerTest, DestroyWorld) {
    WorldManager::getInstance().createWorld(0, false);
    EXPECT_NE(WorldManager::getInstance().getWorld(0), nullptr);
    
    WorldManager::getInstance().destroyWorld(0);
    EXPECT_EQ(WorldManager::getInstance().getWorld(0), nullptr);
}
