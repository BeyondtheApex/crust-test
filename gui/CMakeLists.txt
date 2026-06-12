cmake_minimum_required(VERSION 3.20)
project(crust_gui LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 强制 UTF-8 源码编码 (MSVC 默认 code page 936 会导致中文注释解析失败)
if(MSVC)
    add_compile_options(/utf-8)
endif()

# 输出目录
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# 查找依赖
find_package(OpenGL REQUIRED)

# GLFW - 優先使用 CONFIG (vcpkg),否則使用 MODULE (pkg-config/Nix)
find_package(glfw3 CONFIG QUIET)
if(NOT glfw3_FOUND)
    find_package(glfw3 REQUIRED)
endif()

# ============================================================================
# ImGui - 使用項目內子模塊 (跨平台一致)
# ============================================================================
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
add_library(imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
)
# 啟用 ImGui Docking 和 Viewports 功能
target_compile_definitions(imgui PUBLIC
    IMGUI_ENABLE_DOCKING
    IMGUI_ENABLE_VIEWPORTS
)
target_link_libraries(imgui PUBLIC glfw OpenGL::GL)
set(IMGUI_TARGET imgui)

# ============================================================================
# OpenGL 加載器 - Windows 使用 glad (vcpkg), macOS 使用 epoxy
# ============================================================================
if(WIN32)
    find_package(glad CONFIG REQUIRED)
    set(GL_LOADER_TARGET glad::glad)
else()
    # macOS: 使用 epoxy
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(EPOXY REQUIRED epoxy)
    set(GL_LOADER_TARGET ${EPOXY_LIBRARIES})
    add_compile_definitions(USE_EPOXY)
endif()

# ============================================================================
# 公共接口库 (header-only)
# ============================================================================
add_library(crust_gui_interfaces INTERFACE)

target_include_directories(crust_gui_interfaces INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/include
)

# ============================================================================
# Core 库 (静态链接) - 通用核心功能
# ============================================================================
add_library(crust_gui_core STATIC
    src/core/PluginManager.cpp
)

target_include_directories(crust_gui_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/include
)

target_link_libraries(crust_gui_core PUBLIC
    crust_gui_interfaces
    ${IMGUI_TARGET}
)

# ============================================================================
# Backend 库 - 共享内存后端
# ============================================================================
add_library(crust_gui_backend STATIC
    src/backends/shared_memory/SharedMemoryBackend.cpp
    src/backends/shared_memory/ProcessRegistryClient.cpp
    # 包含主项目的实现 (避免链接 crust_native.dll)
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/src/ipc/IpcRingBuffer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/src/ipc/IpcWatchdog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/src/sync/SharedDirtyTracker.cpp
    # SharedRegionTable.cpp 已废弃，Per-World RegionTable 在 native 端
)

target_include_directories(crust_gui_backend PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backends
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/include
)

target_link_libraries(crust_gui_backend PUBLIC
    crust_gui_core
)

# ============================================================================
# 通用插件 - 可与任何后端工作
# ============================================================================
add_library(crust_plugins_common STATIC
    src/plugins/common/MapPlugin.cpp
    src/plugins/common/layers/SectionMarkLayer.cpp
    src/map/SharedMemoryMarkProvider.cpp
)

target_include_directories(crust_plugins_common PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/include
)

target_link_libraries(crust_plugins_common PUBLIC
    crust_gui_core
    ${IMGUI_TARGET}
)

# ============================================================================
# 共享内存后端专用插件
# ============================================================================
add_library(crust_plugins_shared_memory STATIC
    src/plugins/shared_memory/AsyncIpcService.cpp
    src/plugins/shared_memory/MemoryStatsPlugin.cpp
    src/plugins/shared_memory/InstanceListPlugin.cpp
    src/plugins/shared_memory/IpcDiagnosticsPlugin.cpp
)

target_include_directories(crust_plugins_shared_memory PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/backends
    ${CMAKE_CURRENT_SOURCE_DIR}/../native/include
)

target_link_libraries(crust_plugins_shared_memory PUBLIC
    crust_gui_core
    crust_gui_backend
    ${IMGUI_TARGET}
)

# ============================================================================
# libdmtx - Data Matrix 编码库 (用于 debug 层)
# ============================================================================
add_library(dmtx STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdmtx/dmtx.c
)
set_target_properties(dmtx PROPERTIES LINKER_LANGUAGE C)
target_include_directories(dmtx PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libdmtx
)
target_compile_definitions(dmtx PRIVATE VERSION="0.7.9")

# ============================================================================
# Benchmark 后端库
# ============================================================================
add_library(crust_gui_benchmark_backend STATIC
    src/backends/benchmark/BenchmarkBackend.cpp
    src/backends/benchmark/GoxExporter.cpp
    src/backends/benchmark/stb_impl.cpp
)

target_include_directories(crust_gui_benchmark_backend PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
)

target_link_libraries(crust_gui_benchmark_backend PUBLIC
    crust_gui_core
    dmtx
)

# ============================================================================
# 主可执行文件
# ============================================================================
if(WIN32)
    add_executable(crust_gui WIN32 src/main.cpp)
else()
    add_executable(crust_gui src/main.cpp)
endif()

target_include_directories(crust_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(crust_gui PRIVATE
    crust_gui_core
    crust_gui_backend
    crust_gui_benchmark_backend
    crust_plugins_common
    crust_plugins_shared_memory
    ${IMGUI_TARGET}
    ${GL_LOADER_TARGET}
    glfw
    OpenGL::GL
)

# Windows 特定配置
if(WIN32)
    target_link_libraries(crust_gui PRIVATE dwmapi shell32 ole32)
    # 使用 main 作为入口点（而不是 WinMain）
    set_target_properties(crust_gui PROPERTIES
        LINK_FLAGS "/ENTRY:mainCRTStartup"
    )
endif()

# macOS 特定配置
if(APPLE)
    # macOS 需要 Cocoa 框架用於 GLFW
    find_library(COCOA_LIBRARY Cocoa REQUIRED)
    find_library(IOKIT_LIBRARY IOKit REQUIRED)
    find_library(COREVIDEO_LIBRARY CoreVideo REQUIRED)
    target_link_libraries(crust_gui PRIVATE 
        ${COCOA_LIBRARY}
        ${IOKIT_LIBRARY}
        ${COREVIDEO_LIBRARY}
    )
endif()

# ============================================================================
# 安装规则
# ============================================================================
install(TARGETS crust_gui
    RUNTIME DESTINATION bin
)

install(DIRECTORY ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/
    DESTINATION bin
    FILES_MATCHING PATTERN "*.dll"
)
