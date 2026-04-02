# ============================================================================
# Parallel Light Test (链接 crust_core OBJECT 库)
# ============================================================================
cmake_minimum_required(VERSION 3.15)

# Google Test (应该已由父项目提供)
if(NOT TARGET GTest::gtest)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.14.0
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
endif()

# 测试源文件 (包含旧的 TestRegionLoader 实现)
set(TEST_SOURCES
    test_parallel_light.cpp
    ../old/TestRegionLoader.cpp
)

# 创建测试可执行文件
add_executable(parallel_light_tests ${TEST_SOURCES})

# 链接 crust_core OBJECT 库和依赖
target_link_libraries(parallel_light_tests
    $<TARGET_OBJECTS:crust_core>
    crust_deps
    GTest::gtest
    GTest::gtest_main
)

# 继承 crust_core 的编译设置
target_include_directories(parallel_light_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,INCLUDE_DIRECTORIES>
)
target_compile_definitions(parallel_light_tests PRIVATE
    $<TARGET_PROPERTY:crust_core,COMPILE_DEFINITIONS>
)

# 启用测试
enable_testing()
add_test(NAME ParallelLightTests COMMAND parallel_light_tests)
