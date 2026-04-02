@echo off
REM Crust Native - Java FFM 绑定生成脚本
REM 
REM 自动化流程:
REM 1. 运行 generate_c_header.py 从 crust_api.h 生成 crust_api_c.h
REM 2. 使用 jextract 从 crust_api_c.h 生成 Java 代码

setlocal

REM 配置路径
set JEXTRACT=..\game\jextract-25\bin\jextract.bat
set API_HEADER=include\crust_api_c.h
set OUTPUT_DIR=..\crust-bridge\src\main\java
set PACKAGE=com.beyondtheapex.crust.bridge.generated

echo ========================================
echo Crust FFM Binding Generator
echo ========================================
echo.

REM Step 1: 生成 C 头文件
echo [Step 1] Generating C header from crust_api.h...
python generate_c_header.py
if %ERRORLEVEL% neq 0 (
    echo [ERROR] Failed to generate C header
    exit /b %ERRORLEVEL%
)
echo.

REM 检查 jextract 是否存在
if not exist "%JEXTRACT%" (
    echo [ERROR] jextract not found at: %JEXTRACT%
    exit /b 1
)

REM 检查头文件
if not exist "%API_HEADER%" (
    echo [ERROR] API header not found at: %API_HEADER%
    exit /b 1
)

echo jextract: %JEXTRACT%
echo Header:   %API_HEADER%
echo Output:   %OUTPUT_DIR%
echo Package:  %PACKAGE%
echo.

REM Step 2: 清理旧的生成文件
echo [Step 2] Cleaning old generated files...
if exist "%OUTPUT_DIR%\com\beyondtheapex\crust\bridge\generated" (
    rmdir /s /q "%OUTPUT_DIR%\com\beyondtheapex\crust\bridge\generated"
)
echo.

REM Step 3: 运行 jextract
echo [Step 3] Running jextract...
echo.

REM Note: jextract 25 no longer supports glob patterns in --include-function.
REM We generate all bindings and rely on merge_generated.py to select relevant ones.
call %JEXTRACT% ^
    --target-package %PACKAGE% ^
    --output %OUTPUT_DIR% ^
    --library crust_native ^
    --use-system-load-library ^
    --include-dir include ^
    --header-class-name CrustNativeFFM ^
    %API_HEADER%

if %ERRORLEVEL% neq 0 (
    echo.
    echo [ERROR] jextract failed with error code %ERRORLEVEL%
    exit /b %ERRORLEVEL%
)

echo.

REM Step 4: 合并生成的文件为单个文件
echo [Step 4] Merging generated files into single CrustNative.java...
python merge_generated.py
if %ERRORLEVEL% neq 0 (
    echo [ERROR] Failed to merge generated files
    exit /b %ERRORLEVEL%
)
echo.

echo ========================================
echo Generation complete!
echo ========================================
echo.
echo Generated file: %OUTPUT_DIR%\com\beyondtheapex\crust\generated\CrustNative.java
echo.
echo Usage in Java:
echo   import com.beyondtheapex.crust.generated.CrustNative;
echo   
echo   // Load library
echo   System.loadLibrary("crust_native");
echo   
echo   // Call functions
echo   var world = CrustNative.crust_createWorld(0, 0);
echo   CrustNative.crust_setBlock(0, 10, 64, 10, (short)1);
echo.

endlocal
