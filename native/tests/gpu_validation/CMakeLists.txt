cmake_minimum_required(VERSION 3.15)

add_executable(gpu_validation
    gpu_validation.cpp
)

set_target_properties(gpu_validation PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}/bin"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}/bin"
)

add_test(
    NAME gpu_validation_overworld_smoke
    COMMAND gpu_validation
        --case "${CMAKE_CURRENT_SOURCE_DIR}/cases/overworld_smoke.json"
        --compare-golden
)

add_test(
    NAME gpu_validation_benchmark_20260404_smoke
    COMMAND gpu_validation
        --case "${CMAKE_CURRENT_SOURCE_DIR}/cases/benchmark_20260404_smoke.json"
        --compare-golden
)

add_test(
    NAME gpu_validation_benchmark_20260408_smoke
    COMMAND gpu_validation
        --case "${CMAKE_CURRENT_SOURCE_DIR}/cases/benchmark_20260408_smoke.json"
        --compare-golden
)
