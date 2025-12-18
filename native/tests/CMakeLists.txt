cmake_minimum_required(VERSION 3.15)
project(crust_tests VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 获取 Google Test
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
)
# Windows: 防止覆盖父项目的编译器/链接器设置
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# 头文件目录
include_directories(${CMAKE_SOURCE_DIR}/../include)

# 定义 CRUST_EXPORTS 以便 API 函数可以编译
add_definitions(-DCRUST_EXPORTS)
# Crust 源文件 (直接编译，不链接 DLL)
set(CRUST_SOURCES
    ../src/section/Section.cpp
    ../src/section/Palette.cpp
    # ../src/memory/MemoryPool.cpp  # 已移除
    ../src/memory/GlobalPools.cpp
    ../src/memory/GlobalStats.cpp
    ../src/memory/GlobalComplexDataStore.cpp
    ../src/memory/SectionAllocator.cpp
    # ../src/spatial/SectionIndex.cpp  # 已移除，功能内联到World
    ../src/sync/DirtyTracker.cpp
    ../src/world/World.cpp
    ../src/generator/ChunkGenerator.cpp
    ../src/BlockStateRegistry.cpp
    ../src/api/api_world.cpp
    ../src/api/api_block.cpp
    ../src/api/api_section.cpp
    ../src/api/api_handle.cpp
    ../src/api/api_misc.cpp
    ../src/api/api_generator.cpp
    ../src/api/api_section_data.cpp
)

# 测试源文件
set(TEST_SOURCES
    # test_section.cpp  # 包含已删除API的测试 (Light, Clone, ContentHash)
    test_section_counters.cpp
    test_section_lod.cpp
    test_section_lod_enhanced.cpp  # LOD增强测试
    test_section_data.cpp  # SectionData 和 GlobalComplexDataStore 测试
    test_global_pools.cpp
    test_global_stats.cpp  # 全局统计测试
    test_palette.cpp
    # test_memory_pool.cpp  # MemoryPool已移除
    # test_section_index.cpp  # SectionIndex已移除
    test_world.cpp
    # test_stress.cpp  # 使用MemoryPool (旧版)
    test_stress_enhanced.cpp  # 新增强压力测试
    # test_boundary.cpp  # 包含Light/Biome边界测试
    test_api.cpp
    test_generator.cpp
    test_block_state_registry.cpp  # BlockStateRegistry 和增量更新测试
    main.cpp
)

# 创建测试可执行文件
add_executable(crust_tests ${CRUST_SOURCES} ${TEST_SOURCES})

# 链接 Google Test
target_link_libraries(crust_tests PRIVATE GTest::gtest GTest::gtest_main)

# 启用测试
enable_testing()
add_test(NAME CrustTests COMMAND crust_tests)
