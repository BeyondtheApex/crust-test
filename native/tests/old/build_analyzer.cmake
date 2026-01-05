# analyze_region 独立编译脚本
# 使用方法: cmake -P build_analyzer.cmake

# 设置路径
set(SRC_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(LZ4_DIR "${SRC_DIR}/../third_party/lz4")

# 检查源文件
if(NOT EXISTS "${SRC_DIR}/analyze_region.cpp")
    message(FATAL_ERROR "analyze_region.cpp not found")
endif()

if(NOT EXISTS "${LZ4_DIR}/lz4.c")
    message(FATAL_ERROR "lz4.c not found in ${LZ4_DIR}")
endif()

message(STATUS "Building analyze_region tool...")

# 在 Windows 上使用 cl.exe
if(WIN32)
    execute_process(
        COMMAND cl /EHsc /std:c++17 /O2 
            /I "${SRC_DIR}/../include"
            /I "${LZ4_DIR}"
            "${SRC_DIR}/analyze_region.cpp"
            "${LZ4_DIR}/lz4.c"
            /Fe:"${SRC_DIR}/analyze_region.exe"
        WORKING_DIRECTORY "${SRC_DIR}"
        RESULT_VARIABLE result
    )
    
    if(result)
        message(FATAL_ERROR "Build failed with code ${result}")
    else()
        message(STATUS "Build succeeded: ${SRC_DIR}/analyze_region.exe")
    endif()
else()
    # Linux/macOS
    execute_process(
        COMMAND g++ -std=c++17 -O2
            -I "${SRC_DIR}/../include"
            -I "${LZ4_DIR}"
            "${SRC_DIR}/analyze_region.cpp"
            "${LZ4_DIR}/lz4.c"
            -o "${SRC_DIR}/analyze_region"
        WORKING_DIRECTORY "${SRC_DIR}"
        RESULT_VARIABLE result
    )
    
    if(result)
        message(FATAL_ERROR "Build failed with code ${result}")
    else()
        message(STATUS "Build succeeded: ${SRC_DIR}/analyze_region")
    endif()
endif()
