#!/usr/bin/env python3
"""
CPU vs GPU 礦脈噪聲網格比較工具

比較 Java (CPU) 和 GPU 生成的 veinToggle / veinRidged / veinGap 噪聲值，
找出在採樣網格層級就已經存在的差異。

使用方式:
  python compare_vein_noise.py <benchmark_dir>
  python compare_vein_noise.py  # 自動使用最新 benchmark

輸入:
  - <benchmark_dir>/vein_noise_grid/chunk_X_Z.txt  (Java CPU 端)
  - <benchmark_dir>/vein_results_*.txt              (GPU 端)

輸出: 逐 section、逐 channel 的數值差異統計
"""

import os
import re
import sys
import numpy as np
from collections import defaultdict


def parse_gpu_vein_results(filepath):
    """
    解析 GPU vein_results 文件

    返回: dict[section_idx][channel_name] = np.array of shape (pointsZ, pointsY, pointsX)
    """
    data = {}
    current_section = None
    current_channel = None
    grid_values = []

    with open(filepath, "r") as f:
        for line in f:
            line = line.rstrip()

            # Section header: "--- Section 0 (Y=-64~-49) ---"
            m = re.match(r"--- Section (\d+) \(Y=(-?\d+)~(-?\d+)\) ---", line)
            if m:
                # Save previous channel data
                if (
                    current_section is not None
                    and current_channel is not None
                    and grid_values
                ):
                    _save_channel(data, current_section, current_channel, grid_values)
                current_section = int(m.group(1))
                current_channel = None
                grid_values = []
                if current_section not in data:
                    data[current_section] = {}
                continue

            # Channel header: "  [veinToggle] Min: ..."
            m = re.match(r"\s+\[(\w+)\] Min:", line)
            if m:
                # Save previous channel
                if current_channel is not None and grid_values:
                    _save_channel(data, current_section, current_channel, grid_values)
                current_channel = m.group(1)
                grid_values = []
                continue

            # Sample grid line: "      Z=0,Y=0:   0.0000   0.0000 ..."
            m = re.match(r"\s+Z=\d+,Y=\d+:\s+(.+)", line)
            if m:
                values = [float(v) for v in m.group(1).split()]
                grid_values.append(values)
                continue

    # Save last channel
    if current_section is not None and current_channel is not None and grid_values:
        _save_channel(data, current_section, current_channel, grid_values)

    return data


def _save_channel(data, section, channel, grid_values):
    """將 grid_values 轉為 numpy array 並存入 data"""
    if section not in data:
        data[section] = {}
    data[section][channel] = np.array(grid_values)


def parse_java_vein_grid(filepath):
    """
    解析 Java vein noise grid 文件
    格式與 GPU 類似

    返回: dict[section_idx][channel_name] = np.array
    """
    # 格式幾乎一樣，可以共用解析器
    return parse_gpu_vein_results(filepath)


def compare_grids(cpu_data, gpu_data, max_sections=24):
    """
    比較 CPU 和 GPU 的噪聲網格

    返回詳細的差異統計
    """
    channels = ["veinToggle", "veinRidged", "veinGap"]

    results = {}

    for sec_idx in range(max_sections):
        if sec_idx not in cpu_data and sec_idx not in gpu_data:
            continue

        sec_results = {}

        for ch_name in channels:
            cpu_grid = cpu_data.get(sec_idx, {}).get(ch_name)
            gpu_grid = gpu_data.get(sec_idx, {}).get(ch_name)

            if cpu_grid is None or gpu_grid is None:
                sec_results[ch_name] = {
                    "status": "missing",
                    "cpu_available": cpu_grid is not None,
                    "gpu_available": gpu_grid is not None,
                }
                continue

            if cpu_grid.shape != gpu_grid.shape:
                sec_results[ch_name] = {
                    "status": "shape_mismatch",
                    "cpu_shape": cpu_grid.shape,
                    "gpu_shape": gpu_grid.shape,
                }
                continue

            diff = np.abs(cpu_grid - gpu_grid)

            sec_results[ch_name] = {
                "status": "ok",
                "max_diff": float(np.max(diff)),
                "mean_diff": float(np.mean(diff)),
                "rms_diff": float(np.sqrt(np.mean(diff**2))),
                "cpu_range": (float(np.min(cpu_grid)), float(np.max(cpu_grid))),
                "gpu_range": (float(np.min(gpu_grid)), float(np.max(gpu_grid))),
                "cpu_mean": float(np.mean(cpu_grid)),
                "gpu_mean": float(np.mean(gpu_grid)),
                "num_exact": int(np.sum(diff == 0)),
                "num_close_1e4": int(np.sum(diff < 1e-4)),
                "num_close_1e3": int(np.sum(diff < 1e-3)),
                "num_close_1e2": int(np.sum(diff < 1e-2)),
                "total_samples": int(diff.size),
            }

        results[sec_idx] = sec_results

    return results


def print_comparison(results, verbose=False):
    """打印比較結果"""
    channels = ["veinToggle", "veinRidged", "veinGap"]

    print("=" * 80)
    print("CPU vs GPU 礦脈噪聲網格比較")
    print("=" * 80)

    # 彙總統計
    total_samples = 0
    total_exact = 0
    max_diffs = {ch: 0.0 for ch in channels}
    mean_diffs = {ch: [] for ch in channels}

    for sec_idx in sorted(results.keys()):
        sec_results = results[sec_idx]

        # 計算 Y 範圍
        y_min = -64 + sec_idx * 16
        y_max = y_min + 15

        has_diff = False
        for ch in channels:
            r = sec_results.get(ch, {})
            if r.get("status") == "ok" and r["max_diff"] > 1e-4:
                has_diff = True
                break

        # 如果有差異或 verbose 模式，輸出詳情
        if has_diff or verbose:
            print(f"\n--- Section {sec_idx} (Y={y_min}~{y_max}) ---")

            for ch in channels:
                r = sec_results.get(ch, {})
                if r.get("status") == "missing":
                    print(
                        f"  [{ch}] 缺少數據 (CPU={r['cpu_available']}, GPU={r['gpu_available']})"
                    )
                elif r.get("status") == "shape_mismatch":
                    print(
                        f"  [{ch}] 形狀不匹配: CPU={r['cpu_shape']}, GPU={r['gpu_shape']}"
                    )
                elif r.get("status") == "ok":
                    max_d = r["max_diff"]
                    mean_d = r["mean_diff"]
                    rms_d = r["rms_diff"]

                    exact_pct = r["num_exact"] / r["total_samples"] * 100
                    close_pct = r["num_close_1e4"] / r["total_samples"] * 100

                    status = "✓" if max_d < 1e-4 else ("⚠" if max_d < 0.01 else "✗")

                    print(
                        f"  [{ch}] {status} max={max_d:.6f}, mean={mean_d:.6f}, rms={rms_d:.6f}"
                    )
                    print(
                        f"    CPU range=[{r['cpu_range'][0]:.4f}, {r['cpu_range'][1]:.4f}] mean={r['cpu_mean']:.4f}"
                    )
                    print(
                        f"    GPU range=[{r['gpu_range'][0]:.4f}, {r['gpu_range'][1]:.4f}] mean={r['gpu_mean']:.4f}"
                    )
                    print(
                        f"    exact={r['num_exact']}/{r['total_samples']} ({exact_pct:.1f}%), <1e-4={close_pct:.1f}%"
                    )

                    # 更新彙總
                    total_samples += r["total_samples"]
                    total_exact += r["num_exact"]
                    max_diffs[ch] = max(max_diffs[ch], max_d)
                    mean_diffs[ch].append(mean_d)

    # 打印彙總
    print("\n" + "=" * 80)
    print("彙總統計")
    print("=" * 80)

    for ch in channels:
        if mean_diffs[ch]:
            overall_mean = np.mean(mean_diffs[ch])
            print(f"  [{ch}] 最大差異={max_diffs[ch]:.6f}, 平均差異={overall_mean:.6f}")
        else:
            print(f"  [{ch}] 無數據")

    if total_samples > 0:
        print(
            f"\n  總樣本數: {total_samples}, 完全匹配: {total_exact} ({total_exact/total_samples*100:.1f}%)"
        )

    # 重點分析: 礦脈活躍區域 (Y: -60 to 50)
    print("\n" + "=" * 80)
    print("礦脈活躍區域分析 (Y: -60 to 50, Section 0-7)")
    print("=" * 80)

    for sec_idx in range(8):
        if sec_idx not in results:
            continue
        sec_results = results[sec_idx]
        y_min = -64 + sec_idx * 16
        y_max = y_min + 15

        print(f"\n  Section {sec_idx} (Y={y_min}~{y_max}):")
        for ch in channels:
            r = sec_results.get(ch, {})
            if r.get("status") == "ok":
                # 分析哪些點有顯著差異
                if r["max_diff"] > 0.01:
                    print(
                        f"    [{ch}] *** 顯著差異 *** max={r['max_diff']:.4f}, mean={r['mean_diff']:.4f}"
                    )
                elif r["max_diff"] > 1e-4:
                    print(f"    [{ch}] 小差異: max={r['max_diff']:.6f}")
                else:
                    print(f"    [{ch}] 匹配良好: max={r['max_diff']:.8f}")


def find_benchmark_dir():
    """自動查找最新的 benchmark 目錄"""
    run_dir = "/Users/kevin/Documents/code/mc/crust-test/run"
    dumps_dir = os.path.join(run_dir, "crust_dumps", "benchmark")

    if not os.path.exists(dumps_dir):
        return None

    benchmarks = [
        d for d in os.listdir(dumps_dir) if d.startswith("parallel_benchmark_")
    ]
    if not benchmarks:
        return None

    benchmarks.sort(reverse=True)
    return os.path.join(dumps_dir, benchmarks[0])


def find_gpu_vein_file(benchmark_dir):
    """查找 GPU vein_results 文件"""
    for f in os.listdir(benchmark_dir):
        if f.startswith("vein_results_") and f.endswith(".txt"):
            return os.path.join(benchmark_dir, f)
    return None


def find_java_vein_files(benchmark_dir):
    """查找 Java vein noise grid 文件"""
    vein_dir = os.path.join(benchmark_dir, "vein_noise_grid")
    if not os.path.exists(vein_dir):
        return []
    return [
        os.path.join(vein_dir, f) for f in os.listdir(vein_dir) if f.endswith(".txt")
    ]


def main():
    if len(sys.argv) >= 2:
        benchmark_dir = sys.argv[1]
    else:
        benchmark_dir = find_benchmark_dir()
        if not benchmark_dir:
            print("找不到 benchmark 目錄，請指定路徑")
            return

    print(f"Benchmark 目錄: {benchmark_dir}")

    # 查找 GPU 結果
    gpu_file = find_gpu_vein_file(benchmark_dir)
    if gpu_file:
        print(f"GPU 結果: {os.path.basename(gpu_file)}")
        gpu_data = parse_gpu_vein_results(gpu_file)
        print(f"  解析了 {len(gpu_data)} 個 section")

        # 從 GPU 文件提取 chunk 坐標
        with open(gpu_file, "r") as f:
            for line in f:
                m = re.search(r"First Chunk: \((-?\d+), (-?\d+)\)", line)
                if m:
                    gpu_chunk_x, gpu_chunk_z = int(m.group(1)), int(m.group(2))
                    print(f"  GPU chunk: ({gpu_chunk_x}, {gpu_chunk_z})")
                    break
    else:
        print("未找到 GPU vein_results 文件")
        gpu_data = None

    # 查找 Java 結果
    java_files = find_java_vein_files(benchmark_dir)
    if java_files:
        print(f"Java vein grid 文件: {len(java_files)} 個")

        # 如果有 GPU 數據，匹配對應的 chunk
        if gpu_data is not None:
            target_file = None
            for jf in java_files:
                basename = os.path.basename(jf)
                m = re.match(r"chunk_(-?\d+)_(-?\d+)\.txt", basename)
                if m:
                    jx, jz = int(m.group(1)), int(m.group(2))
                    if jx == gpu_chunk_x and jz == gpu_chunk_z:
                        target_file = jf
                        break

            if target_file:
                print(
                    f"  匹配 chunk ({gpu_chunk_x}, {gpu_chunk_z}): {os.path.basename(target_file)}"
                )
                java_data = parse_java_vein_grid(target_file)
                print(f"  解析了 {len(java_data)} 個 section")

                # 比較
                results = compare_grids(java_data, gpu_data)
                print_comparison(
                    results, verbose="--verbose" in sys.argv or "-v" in sys.argv
                )
            else:
                print(
                    f"  未找到匹配 GPU chunk ({gpu_chunk_x}, {gpu_chunk_z}) 的 Java 文件"
                )
                print(f"  可用的 Java 文件:")
                for jf in java_files[:10]:
                    print(f"    {os.path.basename(jf)}")
        else:
            # 沒有 GPU 數據，只顯示 Java 結果概要
            for jf in java_files[:3]:
                print(f"\n  {os.path.basename(jf)}:")
                java_data = parse_java_vein_grid(jf)
                for sec_idx in sorted(java_data.keys())[:8]:
                    sec = java_data[sec_idx]
                    for ch, grid in sec.items():
                        print(
                            f"    Section {sec_idx} [{ch}]: range=[{np.min(grid):.4f}, {np.max(grid):.4f}]"
                        )
    else:
        print("未找到 Java vein noise grid 文件")
        print(
            "提示: 需要先在遊戲中運行 benchmark 來生成 Java 端的 vein_noise_grid 數據"
        )


if __name__ == "__main__":
    main()
