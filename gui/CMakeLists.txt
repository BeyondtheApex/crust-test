cmake_minimum_required(VERSION 3.20)
project(crust_gui LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 输出目录
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# 查找依赖 (通过 vcpkg)
find_package(OpenGL REQUIRED)
find_package(glfw3 CONFIG REQUIRED)
find_package(glad CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)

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
    imgui::imgui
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
    imgui::imgui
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
    imgui::imgui
)

# ============================================================================
# 主可执行文件
# ============================================================================
add_executable(crust_gui WIN32
    src/main.cpp
)

target_include_directories(crust_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(crust_gui PRIVATE
    crust_gui_core
    crust_gui_backend
    crust_plugins_common
    crust_plugins_shared_memory
    imgui::imgui
    glad::glad
    glfw
    OpenGL::GL
)

# Windows 特定配置
if(WIN32)
    target_link_libraries(crust_gui PRIVATE dwmapi)
    # 使用 main 作为入口点（而不是 WinMain）
    set_target_properties(crust_gui PROPERTIES
        LINK_FLAGS "/ENTRY:mainCRTStartup"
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
