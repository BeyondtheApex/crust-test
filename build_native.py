#!/usr/bin/env python3
"""
build_native.py — Crust 原生库构建脚本

用法:
  python build_native.py                    # Release 构建 (无测试)
  python build_native.py --tests            # Release 构建 + gtest 测试
  python build_native.py --debug            # Debug 构建 (GPU readback 开启)
  python build_native.py --debug --tests    # Debug + 测试
  python build_native.py --clean            # 清除构建目录后重新构建
  python build_native.py --configure-only   # 仅配置，不构建
  python build_native.py --run-tests        # 构建并运行测试 (隐含 --tests)
  python build_native.py --gui              # 同时构建 GUI (crust_gui)
  python build_native.py --gui --debug      # Debug 构建 + GUI
"""

import argparse
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
NATIVE_DIR = os.path.join(SCRIPT_DIR, "native")
BUILD_DIR = os.path.join(NATIVE_DIR, "build")
GUI_DIR = os.path.join(SCRIPT_DIR, "gui")
GUI_BUILD_DIR = os.path.join(GUI_DIR, "build")

# Windows 使用 VS 2022 (多配置生成器), 其他平台用 Ninja
IS_WINDOWS = sys.platform == "win32"
GENERATOR = "Visual Studio 17 2022" if IS_WINDOWS else "Ninja"


def run(cmd: list[str], cwd: str | None = None) -> subprocess.CompletedProcess:
    print(f"\n>>> {' '.join(cmd)}")
    result = subprocess.run(cmd, cwd=cwd or NATIVE_DIR)
    if result.returncode != 0:
        print(f"\nFAILED (exit {result.returncode})")
        sys.exit(result.returncode)
    return result


def check_tools():
    if shutil.which("cmake") is None:
        print("ERROR: cmake not found in PATH")
        sys.exit(1)
    if not IS_WINDOWS and shutil.which("ninja") is None:
        print("WARNING: ninja not found, falling back to Unix Makefiles")
        global GENERATOR
        GENERATOR = "Unix Makefiles"


def configure(*, debug: bool, tests: bool):
    """运行 cmake 配置"""
    is_debug = debug
    cmake_opts = {
        "ENABLE_ASAN": "OFF",
        "BUILD_TESTS": "ON" if tests else "OFF",
        "CRUST_GPU_DEBUG_READBACK": "ON" if is_debug else "OFF",
        "CRUST_MIN_LOG_LEVEL": "0" if is_debug else "1",
    }
    # 非多配置生成器需要设置 CMAKE_BUILD_TYPE
    if GENERATOR not in ("Visual Studio 17 2022", "Visual Studio 16 2019", "Xcode"):
        cmake_opts["CMAKE_BUILD_TYPE"] = "Debug" if is_debug else "Release"

    print("=" * 60)
    config_name = "Debug" if is_debug else "Release"
    print(f"Configuring {config_name} build" + (" with tests" if tests else ""))
    print("=" * 60)

    cmd = ["cmake", "-B", BUILD_DIR, "-G", GENERATOR]
    if IS_WINDOWS and GENERATOR.startswith("Visual Studio"):
        cmd += ["-A", "x64"]
    for k, v in cmake_opts.items():
        cmd.append(f"-D{k}={v}")
    run(cmd, cwd=NATIVE_DIR)


def build(*, debug: bool, target: str = "crust_native"):
    """运行 cmake 构建"""
    config = "Debug" if debug else "Release"
    print("=" * 60)
    print(f"Building target '{target}' ({config})")
    print("=" * 60)
    cmd = ["cmake", "--build", BUILD_DIR, "--config", config, "--target", target]
    # 并行构建
    cmd += ["--", "/m"] if IS_WINDOWS and GENERATOR.startswith("Visual Studio") else []
    run(cmd)


def run_ctest(*, debug: bool):
    """运行 ctest"""
    config = "Debug" if debug else "Release"
    print("=" * 60)
    print(f"Running tests ({config})")
    print("=" * 60)
    run(["ctest", "--build-config", config, "--output-on-failure", "--test-dir", BUILD_DIR])


def _find_vcpkg_root() -> str | None:
    """查找 vcpkg 根目录"""
    # 1. 环境变量
    env_root = os.environ.get("VCPKG_ROOT")
    if env_root and os.path.isdir(env_root):
        return env_root
    # 2. PATH 中的 vcpkg
    vcpkg_path = shutil.which("vcpkg")
    if vcpkg_path:
        return os.path.dirname(os.path.realpath(vcpkg_path))
    # 3. Visual Studio 自带 vcpkg (常见 Windows 路径)
    if IS_WINDOWS:
        for drive in ("C", "D", "E"):
            vs_vcpkg = os.path.join(
                f"{drive}:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\VC\\vcpkg"
            )
            if os.path.isfile(os.path.join(vs_vcpkg, "vcpkg.exe")):
                return vs_vcpkg
    return None


def configure_gui(*, debug: bool):
    """运行 cmake 配置 (GUI)"""
    # 确保 VCPKG_ROOT 已设置 (CMakePresets.json 依赖此环境变量)
    if not os.environ.get("VCPKG_ROOT"):
        vcpkg_root = _find_vcpkg_root()
        if vcpkg_root:
            os.environ["VCPKG_ROOT"] = vcpkg_root
            print(f"Auto-detected VCPKG_ROOT: {vcpkg_root}")
        else:
            print("ERROR: VCPKG_ROOT not set and vcpkg not found")
            sys.exit(1)

    preset = "vcpkg-x64-windows-debug" if debug else "vcpkg-x64-windows"
    config_name = "Debug" if debug else "Release"
    print("=" * 60)
    print(f"Configuring GUI {config_name} build (preset: {preset})")
    print("=" * 60)
    run(["cmake", "--preset", preset], cwd=GUI_DIR)


def build_gui(*, debug: bool):
    """运行 cmake 构建 (GUI)"""
    config = "Debug" if debug else "Release"
    print("=" * 60)
    print(f"Building GUI ({config})")
    print("=" * 60)
    cmd = ["cmake", "--build", GUI_BUILD_DIR, "--config", config, "--target", "crust_gui"]
    cmd += ["--", "/m"] if IS_WINDOWS and GENERATOR.startswith("Visual Studio") else []
    run(cmd)


def main():
    parser = argparse.ArgumentParser(description="Crust native library build script")
    parser.add_argument("--debug", action="store_true",
                        help="Debug 构建 (开启 GPU readback, log level=DEBUG)")
    parser.add_argument("--tests", action="store_true",
                        help="启用 gtest 测试构建")
    parser.add_argument("--run-tests", action="store_true",
                        help="构建并运行测试 (隐含 --tests)")
    parser.add_argument("--clean", action="store_true",
                        help="清除构建目录后重新配置")
    parser.add_argument("--configure-only", action="store_true",
                        help="仅运行 cmake 配置，不构建")
    parser.add_argument("--target", default="crust_native",
                        help="构建目标 (默认: crust_native)")
    parser.add_argument("--gui", action="store_true",
                        help="同时构建 GUI (crust_gui)")
    args = parser.parse_args()

    if args.run_tests:
        args.tests = True

    check_tools()

    if args.clean and os.path.isdir(BUILD_DIR):
        print(f"Cleaning build directory: {BUILD_DIR}")
        shutil.rmtree(BUILD_DIR)
    if args.clean and args.gui and os.path.isdir(GUI_BUILD_DIR):
        print(f"Cleaning GUI build directory: {GUI_BUILD_DIR}")
        shutil.rmtree(GUI_BUILD_DIR)

    configure(debug=args.debug, tests=args.tests)
    if args.gui:
        configure_gui(debug=args.debug)

    if args.configure_only:
        print("\nConfiguration complete. Skipping build.")
        return

    build(debug=args.debug, target=args.target)

    if args.gui:
        build_gui(debug=args.debug)

    if args.run_tests:
        run_ctest(debug=args.debug)

    print("\n" + "=" * 60)
    dll_dir = os.path.join(SCRIPT_DIR, "run", "native")
    config_name = "Debug" if args.debug else "Release"
    print(f"BUILD SUCCESSFUL ({config_name})")
    if os.path.isdir(dll_dir):
        dlls = [f for f in os.listdir(dll_dir) if f.endswith((".dll", ".so", ".dylib"))]
        if dlls:
            print(f"Output: {dll_dir}")
            for d in dlls:
                print(f"  - {d}")
    if args.gui:
        gui_bin_dir = os.path.join(GUI_BUILD_DIR, "bin", config_name)
        if os.path.isdir(gui_bin_dir):
            exes = [f for f in os.listdir(gui_bin_dir) if f.endswith((".exe", ""))]
            if exes:
                print(f"GUI Output: {gui_bin_dir}")
                for e in exes:
                    print(f"  - {e}")
    print("=" * 60)


if __name__ == "__main__":
    main()
