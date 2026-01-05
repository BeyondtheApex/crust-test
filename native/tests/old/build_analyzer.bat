@echo off
REM 编译 analyze_region 工具
REM 需要在 Visual Studio Developer Command Prompt 中运行

setlocal

set SRC_DIR=%~dp0
set LZ4_DIR=%SRC_DIR%..\third_party\lz4
set BUILD_DIR=%SRC_DIR%build_analyzer

if not exist "%BUILD_DIR%" mkdir "%BUILD_DIR%"

echo Building analyze_region.exe...

cl /EHsc /std:c++17 /O2 /W3 ^
    /I "%SRC_DIR%..\include" ^
    /I "%LZ4_DIR%" ^
    "%SRC_DIR%analyze_region.cpp" ^
    "%LZ4_DIR%\lz4.c" ^
    /Fe:"%SRC_DIR%analyze_region.exe" ^
    /Fo:"%BUILD_DIR%\\"

if %ERRORLEVEL% == 0 (
    echo.
    echo Build succeeded: %SRC_DIR%analyze_region.exe
    echo.
    echo Usage:
    echo   analyze_region.exe ^<region.crust3^> [registry.crustregistry]
) else (
    echo.
    echo Build failed!
)

endlocal
