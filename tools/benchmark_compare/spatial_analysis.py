#!/usr/bin/env python3
"""
點雲空間分佈分析工具

分析 CPU 和 GPU 生成的流體/礦石的空間分佈差異：
1. 局部密度差異 - 比較相同區域內的點數量
2. 點偏移程度 - 使用最近鄰匹配來估計偏移

排除: 空氣 (id=0), 石頭 (id=1)
分析: 流體 (water=86, lava=102) 和礦石
"""

import numpy as np
import os
import sys
from scipy.spatial import cKDTree
from collections import defaultdict

# 方塊 ID 定義
AIR = 0
STONE = 1
WATER = 86
LAVA = 102

# 方塊名稱映射
BLOCK_NAMES = {
    0: "air",
    1: "stone",
    2: "granite",
    85: "bedrock",
    86: "water",
    102: "lava",
    132: "deepslate_iron_ore",
    23250: "tuff",
    25111: "copper_ore",
    27722: "deepslate",
    29375: "raw_iron_block",
    29376: "raw_copper_block",
}


def get_block_name(bid):
    """獲取方塊名稱"""
    return BLOCK_NAMES.get(bid, f"unknown_{bid}")


# 已知礦石 ID (根據實際註冊表調整)
ORE_IDS = set()  # 待從數據中發現


def load_chunk_data(cpu_dir, gpu_dir, chunk_file):
    """載入單個 chunk 的數據"""
    cpu_file = os.path.join(cpu_dir, chunk_file)
    gpu_file = os.path.join(gpu_dir, chunk_file)

    if not os.path.exists(gpu_file):
        return None, None

    cpu = np.fromfile(cpu_file, dtype=np.uint16).reshape(24, 16, 16, 16)
    gpu = np.fromfile(gpu_file, dtype=np.uint16).reshape(24, 16, 16, 16)

    return cpu, gpu


def extract_points(data, chunk_x, chunk_z, block_ids):
    """從數據中提取指定類型方塊的世界座標"""
    points = []
    for section in range(24):
        for ly in range(16):
            for lz in range(16):
                for lx in range(16):
                    block_id = data[section, ly, lz, lx]
                    if block_id in block_ids:
                        world_y = (section - 4) * 16 + ly
                        world_x = chunk_x * 16 + lx
                        world_z = chunk_z * 16 + lz
                        points.append((world_x, world_y, world_z, block_id))
    return points


def compute_local_density(points, grid_size=16):
    """計算局部密度 (每個 grid_size^3 區域的點數)"""
    density = defaultdict(int)
    for x, y, z, _ in points:
        gx = x // grid_size
        gy = y // grid_size
        gz = z // grid_size
        density[(gx, gy, gz)] += 1
    return density


def compute_density_difference(cpu_density, gpu_density):
    """計算密度差異"""
    all_cells = set(cpu_density.keys()) | set(gpu_density.keys())

    total_diff = 0
    max_diff = 0
    diff_cells = 0

    for cell in all_cells:
        cpu_count = cpu_density.get(cell, 0)
        gpu_count = gpu_density.get(cell, 0)
        diff = abs(cpu_count - gpu_count)
        total_diff += diff
        max_diff = max(max_diff, diff)
        if diff > 0:
            diff_cells += 1

    return {
        "total_diff": total_diff,
        "max_diff": max_diff,
        "diff_cells": diff_cells,
        "total_cells": len(all_cells),
    }


def compute_point_offset(cpu_points, gpu_points, max_distance=5.0):
    """
    計算點偏移程度
    使用 KD-Tree 進行最近鄰匹配

    策略：
    1. 對每個 CPU 點，找 GPU 中最近的同類型點
    2. 如果距離 < max_distance，認為是匹配的
    3. 統計匹配率和平均偏移距離
    """
    if len(cpu_points) == 0 or len(gpu_points) == 0:
        return None

    # 按方塊類型分組
    cpu_by_type = defaultdict(list)
    gpu_by_type = defaultdict(list)

    for x, y, z, bid in cpu_points:
        cpu_by_type[bid].append((x, y, z))
    for x, y, z, bid in gpu_points:
        gpu_by_type[bid].append((x, y, z))

    results = {}

    for bid in set(cpu_by_type.keys()) | set(gpu_by_type.keys()):
        cpu_pts = np.array(cpu_by_type.get(bid, []))
        gpu_pts = np.array(gpu_by_type.get(bid, []))

        if len(cpu_pts) == 0 or len(gpu_pts) == 0:
            results[bid] = {
                "cpu_count": len(cpu_pts),
                "gpu_count": len(gpu_pts),
                "matched": 0,
                "match_rate": 0.0,
                "avg_offset": 0.0,
                "max_offset": 0.0,
            }
            continue

        # 建立 GPU 點的 KD-Tree
        tree = cKDTree(gpu_pts)

        # 查詢每個 CPU 點的最近鄰
        distances, _ = tree.query(cpu_pts, k=1)

        # 統計匹配
        matched = np.sum(distances <= max_distance)
        matched_distances = distances[distances <= max_distance]

        results[bid] = {
            "cpu_count": len(cpu_pts),
            "gpu_count": len(gpu_pts),
            "matched": int(matched),
            "match_rate": matched / len(cpu_pts) if len(cpu_pts) > 0 else 0.0,
            "avg_offset": (
                float(np.mean(matched_distances)) if len(matched_distances) > 0 else 0.0
            ),
            "max_offset": (
                float(np.max(matched_distances)) if len(matched_distances) > 0 else 0.0
            ),
        }

    return results


def find_all_block_ids(data):
    """找出數據中所有出現的方塊 ID"""
    unique_ids = np.unique(data)
    return set(unique_ids.tolist())


def classify_block_ids(all_ids):
    """分類方塊 ID"""
    fluids = {WATER, LAVA} & all_ids

    # 排除空氣、石頭、流體後，剩下的可能是礦石或其他
    excluded = {AIR, STONE, WATER, LAVA}
    potential_ores = all_ids - excluded

    return fluids, potential_ores


def analyze_benchmark(benchmark_dir, max_chunks=None):
    """分析整個 benchmark 目錄"""
    cpu_dir = os.path.join(benchmark_dir, "block_results")
    gpu_dir = os.path.join(benchmark_dir, "gpu_block_results")

    if not os.path.exists(cpu_dir) or not os.path.exists(gpu_dir):
        print(f"錯誤: 找不到 block_results 或 gpu_block_results 目錄")
        return

    # 收集所有 chunk 文件
    chunk_files = [f for f in os.listdir(cpu_dir) if f.endswith(".bin")]
    if max_chunks:
        chunk_files = chunk_files[:max_chunks]

    print(f"分析 {len(chunk_files)} 個 chunk...")

    # 收集所有點
    all_cpu_points = []
    all_gpu_points = []
    all_block_ids = set()

    for i, chunk_file in enumerate(chunk_files):
        # 解析 chunk 座標
        parts = chunk_file.replace(".bin", "").split("_")
        chunk_x = int(parts[1])
        chunk_z = int(parts[2])

        cpu_data, gpu_data = load_chunk_data(cpu_dir, gpu_dir, chunk_file)
        if cpu_data is None:
            continue

        # 收集所有方塊 ID
        all_block_ids |= find_all_block_ids(cpu_data)
        all_block_ids |= find_all_block_ids(gpu_data)

        # 分類方塊
        fluids, potential_ores = classify_block_ids(all_block_ids)
        target_ids = fluids | potential_ores

        # 提取點
        cpu_points = extract_points(cpu_data, chunk_x, chunk_z, target_ids)
        gpu_points = extract_points(gpu_data, chunk_x, chunk_z, target_ids)

        all_cpu_points.extend(cpu_points)
        all_gpu_points.extend(gpu_points)

        if (i + 1) % 100 == 0:
            print(f"  已處理 {i + 1}/{len(chunk_files)} chunks...")

    # 最終分類
    fluids, potential_ores = classify_block_ids(all_block_ids)

    print(f"\n=== 方塊 ID 統計 ===")
    print(f"流體 ID: {fluids}")
    print(f"其他方塊 ID (排除空氣/石頭): {sorted(potential_ores)}")

    # 分別分析流體和其他方塊
    print(f"\n=== 流體分析 (water={WATER}, lava={LAVA}) ===")
    cpu_fluid = [(x, y, z, bid) for x, y, z, bid in all_cpu_points if bid in fluids]
    gpu_fluid = [(x, y, z, bid) for x, y, z, bid in all_gpu_points if bid in fluids]

    analyze_point_set("流體", cpu_fluid, gpu_fluid)

    print(f"\n=== 其他方塊分析 (可能是礦石) ===")
    cpu_other = [
        (x, y, z, bid) for x, y, z, bid in all_cpu_points if bid in potential_ores
    ]
    gpu_other = [
        (x, y, z, bid) for x, y, z, bid in all_gpu_points if bid in potential_ores
    ]

    analyze_point_set("其他方塊", cpu_other, gpu_other)


def analyze_point_set(name, cpu_points, gpu_points):
    """分析一組點的密度和偏移"""
    print(f"\n--- {name} 統計 ---")
    print(f"CPU 點數: {len(cpu_points)}")
    print(f"GPU 點數: {len(gpu_points)}")

    if len(cpu_points) == 0 and len(gpu_points) == 0:
        print("無數據")
        return

    # 密度分析
    cpu_density = compute_local_density(cpu_points, grid_size=16)
    gpu_density = compute_local_density(gpu_points, grid_size=16)

    density_diff = compute_density_difference(cpu_density, gpu_density)
    print(f"\n密度分析 (16x16x16 網格):")
    print(f"  有差異的單元: {density_diff['diff_cells']}/{density_diff['total_cells']}")
    print(f"  總差異點數: {density_diff['total_diff']}")
    print(f"  單元最大差異: {density_diff['max_diff']}")

    # 點偏移分析
    offset_results = compute_point_offset(cpu_points, gpu_points, max_distance=5.0)

    if offset_results:
        print(f"\n點偏移分析 (最大匹配距離=5.0):")
        for bid, stats in sorted(offset_results.items()):
            block_name = get_block_name(bid)
            print(f"  {block_name} (ID={bid}):")
            print(f"    CPU: {stats['cpu_count']}, GPU: {stats['gpu_count']}")
            ratio = (
                stats["gpu_count"] / stats["cpu_count"]
                if stats["cpu_count"] > 0
                else float("inf")
            )
            print(f"    比例 GPU/CPU: {ratio:.2f}x")
            print(f"    匹配: {stats['matched']} ({stats['match_rate']*100:.1f}%)")
            if stats["matched"] > 0:
                print(
                    f"    平均偏移: {stats['avg_offset']:.2f}, 最大偏移: {stats['max_offset']:.2f}"
                )


def main():
    """主函數"""
    if len(sys.argv) < 2:
        # 自動查找最新的 benchmark
        run_dir = "/Users/kevin/Documents/code/mc/crust-test/run"
        dumps_dir = os.path.join(run_dir, "crust_dumps", "benchmark")

        if os.path.exists(dumps_dir):
            benchmarks = [
                d for d in os.listdir(dumps_dir) if d.startswith("parallel_benchmark_")
            ]
            if benchmarks:
                benchmarks.sort(reverse=True)
                benchmark_dir = os.path.join(dumps_dir, benchmarks[0])
                print(f"使用最新 benchmark: {benchmarks[0]}")
            else:
                print("找不到 benchmark 目錄")
                return
        else:
            print(f"找不到 dumps 目錄: {dumps_dir}")
            return
    else:
        benchmark_dir = sys.argv[1]

    max_chunks = int(sys.argv[2]) if len(sys.argv) > 2 else None

    analyze_benchmark(benchmark_dir, max_chunks)


if __name__ == "__main__":
    main()
