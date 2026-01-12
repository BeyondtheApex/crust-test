# LZ4 静态库
cmake_minimum_required(VERSION 3.15)
project(lz4 LANGUAGES C)

add_library(lz4 STATIC
    lz4.c
    lz4hc.c
)

target_include_directories(lz4 PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# 禁用警告
if(MSVC)
    target_compile_options(lz4 PRIVATE /W0)
else()
    target_compile_options(lz4 PRIVATE -w)
endif()
