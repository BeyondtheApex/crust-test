cmake_minimum_required(VERSION 3.15)
project(crust_density_ir_tests VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ============================================================================
# Google Test 测试框架
# ============================================================================
include(FetchContent)
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.14.0
)
# Windows: 防覆盖父项目之编译器与链接器设置
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

# ============================================================================
# 头文件目录
# ============================================================================
include_directories(${CMAKE_SOURCE_DIR}/../../include)

# ============================================================================
# DensityIR 源文件
# ============================================================================
set(DENSITY_IR_SOURCES
    ../../src/generator/density_ir.cpp
)

# ============================================================================
# 测试源文件
# ============================================================================
set(TEST_SOURCES
    test_density_ir_export.cpp
)

# ============================================================================
# 创建测试可执行文件
# ============================================================================
add_executable(density_ir_tests 
    ${DENSITY_IR_SOURCES}
    ${TEST_SOURCES}
)

# 链接 Google Test
target_link_libraries(density_ir_tests 
    GTest::gtest
    GTest::gtest_main
)

# ============================================================================
# 设置输出目录
# ============================================================================
set_target_properties(density_ir_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

# ============================================================================
# 复制测试数据至输出目录
# ============================================================================
add_custom_command(TARGET density_ir_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/ir_export"
        "${CMAKE_BINARY_DIR}/bin/ir_export"
    COMMENT "Copying IR export test data..."
)

# ============================================================================
# CTest 集成
# ============================================================================
enable_testing()
include(GoogleTest)
gtest_discover_tests(density_ir_tests
    WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
