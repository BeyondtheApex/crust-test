cmake_minimum_required(VERSION 3.15)
project(crust_native VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 头文件目录
include_directories(${CMAKE_SOURCE_DIR}/include)

# 定义导出宏
add_compile_definitions(CRUST_EXPORTS)

# 源文件列表
set(CRUST_SOURCES
    # Section 模块
    src/section/Section.cpp
    src/section/Palette.cpp
    
    # Memory 模块
    src/memory/MemoryPool.cpp
    
    # Spatial 模块
    src/spatial/SectionIndex.cpp
    
    # Sync 模块
    src/sync/DirtyTracker.cpp
    
    # World 模块
    src/world/World.cpp
    
    # Generator 模块
    src/generator/ChunkGenerator.cpp
    
    # BlockState Registry
    src/BlockStateRegistry.cpp
    
    # API 导出
    src/api/api_world.cpp
    src/api/api_block.cpp
    src/api/api_section.cpp
    src/api/api_handle.cpp
    src/api/api_misc.cpp
    src/api/api_generator.cpp
)

# 创建动态库
add_library(crust_native SHARED ${CRUST_SOURCES})

# 设置输出目录（适用于所有配置，包括 MSVC 的 Debug/Release）
set_target_properties(crust_native PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/../run/native"
    # MSVC 需要为每个配置单独设置
    LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/../run/native"
    ARCHIVE_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/../run/native"
)

# Windows 特定设置
if(WIN32)
    set_target_properties(crust_native PROPERTIES
        PREFIX ""
        SUFFIX ".dll"
    )
endif()

# Linux 特定设置
if(UNIX AND NOT APPLE)
    set_target_properties(crust_native PROPERTIES
        PREFIX "lib"
        SUFFIX ".so"
    )
    target_link_libraries(crust_native pthread)
endif()

# macOS 特定设置
if(APPLE)
    set_target_properties(crust_native PROPERTIES
        PREFIX "lib"
        SUFFIX ".dylib"
    )
endif()

# 启用位置无关代码（对于共享库是必需的）
set_target_properties(crust_native PROPERTIES POSITION_INDEPENDENT_CODE ON)
