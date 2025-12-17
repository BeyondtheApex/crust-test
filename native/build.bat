@echo off
REM Crust Native Library 编译脚本 (Windows)

echo === Building Crust Native Library ===

REM 创建 build 目录
if not exist build mkdir build
cd build

REM 使用 CMake 配置
cmake .. -G "Visual Studio 17 2022" -A x64

REM 编译 Release 版本
cmake --build . --config Release

echo === Build Complete ===
echo DLL location: ..\run\native\crust_native.dll

pause
