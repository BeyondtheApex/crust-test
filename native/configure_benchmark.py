#!/usr/bin/env python3
"""
configure_benchmark.py — 配置 Release 構建用於基準測試

使用方式:
  python3 configure_benchmark.py          # 配置 + 構建 gpu_tests
  python3 configure_benchmark.py --clean  # 清除 build 目錄後重新配置
  python3 configure_benchmark.py --configure-only  # 只配置不構建
"""

import argparse
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
BUILD_DIR = os.path.join(SCRIPT_DIR, "build")

CMAKE_OPTIONS = {
    "CMAKE_BUILD_TYPE": "Release",
    "ENABLE_ASAN": "OFF",
    "CRUST_GPU_DEBUG_READBACK": "OFF",
    "BUILD_TESTS": "ON",
    # 關閉 debug 日誌 (compile-time)
    "CRUST_MIN_LOG_LEVEL": "1",  # 0=DEBUG, 1=INFO, 2=WARN, 3=ERROR
}

GENERATOR = "Ninja"
BUILD_TARGET = "gpu_tests"


def run(cmd, **kwargs):
    print(f"\n>>> {' '.join(cmd)}")
    result = subprocess.run(cmd, **kwargs)
    if result.returncode != 0:
        print(f"FAILED (exit {result.returncode})")
        sys.exit(result.returncode)
    return result


def check_ninja():
    if shutil.which("ninja") is None:
        print("ERROR: ninja not found in PATH")
        print("  Install: brew install ninja  /  apt install ninja-build")
        sys.exit(1)


def check_cmake():
    if shutil.which("cmake") is None:
        print("ERROR: cmake not found in PATH")
        sys.exit(1)


def configure():
    print("=" * 60)
    print("Configuring Release build for benchmarks")
    print("=" * 60)

    cmd = ["cmake", "-B", BUILD_DIR, "-G", GENERATOR]
    for key, val in CMAKE_OPTIONS.items():
        cmd.append(f"-D{key}={val}")

    run(cmd, cwd=SCRIPT_DIR)
    print("\nConfiguration complete.")


def build(target=BUILD_TARGET):
    print("=" * 60)
    print(f"Building {target} (Release)")
    print("=" * 60)

    cmd = ["cmake", "--build", BUILD_DIR, "--target", target]
    run(cmd, cwd=SCRIPT_DIR)
    print(f"\nBuild complete: {target}")


def clean():
    if os.path.exists(BUILD_DIR):
        print(f"Removing {BUILD_DIR}...")
        shutil.rmtree(BUILD_DIR)
        print("Clean done.")
    else:
        print("Build directory does not exist, nothing to clean.")


def main():
    parser = argparse.ArgumentParser(description="Configure and build for benchmarks")
    parser.add_argument(
        "--clean", action="store_true", help="Clean build directory first"
    )
    parser.add_argument(
        "--configure-only", action="store_true", help="Only configure, don't build"
    )
    parser.add_argument(
        "--target", default=BUILD_TARGET, help=f"Build target (default: {BUILD_TARGET})"
    )
    args = parser.parse_args()

    check_cmake()
    check_ninja()

    if args.clean:
        clean()

    configure()

    if not args.configure_only:
        build(args.target)

    # Print summary
    print("\n" + "=" * 60)
    print("BENCHMARK BUILD SUMMARY")
    print("=" * 60)
    for k, v in CMAKE_OPTIONS.items():
        print(f"  {k}: {v}")
    print(f"  Generator: {GENERATOR}")
    print(f"  Target: {args.target}")

    # Find the built binary
    binary = os.path.join(BUILD_DIR, "bin", args.target)
    if os.path.exists(binary):
        size_mb = os.path.getsize(binary) / (1024 * 1024)
        print(f"\n  Binary: {binary} ({size_mb:.1f} MB)")
    print("=" * 60)


if __name__ == "__main__":
    main()
