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
    ../src/memory/MemoryPool.cpp
    ../src/spatial/SectionIndex.cpp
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
)

# 测试源文件
set(TEST_SOURCES
    test_section.cpp
    test_section_counters.cpp
    test_palette.cpp
    test_memory_pool.cpp
    test_section_index.cpp
    test_world.cpp
    test_stress.cpp
    test_boundary.cpp
    test_api.cpp
    test_generator.cpp
    main.cpp
)

# 创建测试可执行文件
add_executable(crust_tests ${CRUST_SOURCES} ${TEST_SOURCES})

# 链接 Google Test
target_link_libraries(crust_tests PRIVATE GTest::gtest GTest::gtest_main)

# 启用测试
enable_testing()
add_test(NAME CrustTests COMMAND crust_tests)
