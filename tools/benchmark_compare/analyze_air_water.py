#!/usr/bin/env python3
"""
詳細分析 air <-> water 差異

目標：
1. 確定差異的空間分佈
2. 分析是否在水面邊界
3. 檢查是否是 Aquifer 判斷邏輯的問題
"""

import numpy as np
from pathlib import Path
from collections import defaultdict
import json
import sys


def load_block_data(path: Path) -> np.ndarray:
    """加載方塊數據，返回 (24, 16, 16, 16) 的數組"""
    data = np.fromfile(path, dtype=np.uint16)
    return data.reshape(24, 16, 16, 16)


def find_edges(data: np.ndarray) -> np.ndarray:
    """找出 ID 變化的位置（邊界）"""
    edges = np.zeros_like(data, dtype=bool)
    for axis in range(data.ndim):
        slices_before = [slice(None)] * data.ndim
        slices_after = [slice(None)] * data.ndim
        slices_before[axis] = slice(None, -1)
        slices_after[axis] = slice(1, None)
        diff = data[tuple(slices_before)] != data[tuple(slices_after)]
        edges[tuple(slices_before)] |= diff
        edges[tuple(slices_after)] |= diff
    return edges


def compute_boundary_mask(
    ref: np.ndarray, test: np.ndarray, tolerance: int = 1
) -> np.ndarray:
    from scipy import ndimage

    ref_edges = find_edges(ref)
    test_edges = find_edges(test)
    combined = ref_edges | test_edges
    if tolerance > 0:
        struct = ndimage.generate_binary_structure(ref.ndim, 1)
        for _ in range(tolerance):
            combined = ndimage.binary_dilation(combined, struct)
    return combined


def analyze_air_water_diff(benchmark_dir: str):
    """詳細分析 air/water 差異"""

    benchmark_path = Path(benchmark_dir)
    cpu_dir = benchmark_path / "block_results"
    gpu_dir = benchmark_path / "gpu_block_results"

    AIR_ID = 0
    WATER_ID = 86  # 從之前的分析得知
    SEA_LEVEL = 63

    # 統計
    y_distribution = defaultdict(int)  # worldY -> count
    chunk_distribution = defaultdict(int)  # (cx, cz) -> count

    # 邊界類型分析
    at_air_boundary = 0  # 在 CPU 數據中靠近 air
    at_water_boundary = 0  # 在 CPU 數據中靠近 water
    at_solid_boundary = 0  # 在 CPU 數據中靠近固體
    isolated = 0  # 完全孤立（周圍全是相同方塊）

    # 獲取所有 chunk
    chunks = []
    for f in cpu_dir.glob("chunk_*.bin"):
        parts = f.stem.split("_")
        if len(parts) == 3:
            chunks.append((int(parts[1]), int(parts[2])))

    print(f"分析 {len(chunks)} 個 chunks 的 air/water 差異...")

    total_diff = 0

    for cx, cz in sorted(chunks):
        cpu_path = cpu_dir / f"chunk_{cx}_{cz}.bin"
        gpu_path = gpu_dir / f"chunk_{cx}_{cz}.bin"

        if not gpu_path.exists():
            continue

        cpu_data = load_block_data(cpu_path)
        gpu_data = load_block_data(gpu_path)

        # 只關注 air -> water 的差異
        diff_mask = (cpu_data == AIR_ID) & (gpu_data == WATER_ID)

        if not np.any(diff_mask):
            continue

        count = int(np.sum(diff_mask))
        total_diff += count
        chunk_distribution[(cx, cz)] = count

        # 分析每個差異點
        indices = np.where(diff_mask)
        for s, y, z, x in zip(*indices):
            world_y = s * 16 + y - 64
            y_distribution[world_y] += 1

            # 分析周圍方塊（在 CPU 數據中）
            neighbors = []
            for ds, dy, dz, dx in [
                (0, 0, 0, 1),
                (0, 0, 0, -1),
                (0, 0, 1, 0),
                (0, 0, -1, 0),
                (0, 1, 0, 0),
                (0, -1, 0, 0),
            ]:
                ns, ny, nz, nx = s + ds, y + dy, z + dz, x + dx
                if 0 <= ns < 24 and 0 <= ny < 16 and 0 <= nz < 16 and 0 <= nx < 16:
                    neighbors.append(int(cpu_data[ns, ny, nz, nx]))

            has_air = AIR_ID in neighbors
            has_water = WATER_ID in neighbors
            has_solid = any(
                n not in [AIR_ID, WATER_ID, 102] for n in neighbors
            )  # 102 = lava

            if has_air:
                at_air_boundary += 1
            if has_water:
                at_water_boundary += 1
            if has_solid:
                at_solid_boundary += 1
            if not has_air and not has_water and not has_solid:
                isolated += 1

    # 輸出結果
    print("\n" + "=" * 60)
    print("AIR -> WATER 差異詳細分析")
    print("=" * 60)

    print(f"\n總差異數: {total_diff:,}")
    print(f"海平面: Y = {SEA_LEVEL}")

    print("\n高度分佈 (Y 坐標):")
    sorted_y = sorted(y_distribution.items())
    for y, count in sorted_y:
        bar = "█" * (count // 100 + 1)
        rel_sea = "水下" if y < SEA_LEVEL else "水上" if y > SEA_LEVEL else "海平面"
        print(f"  Y={y:4d} ({rel_sea:4s}): {count:6,} {bar}")

    print("\n邊界類型分析 (在 CPU 數據中的周圍):")
    print(f"  靠近 air:   {at_air_boundary:6,} ({at_air_boundary/total_diff*100:.1f}%)")
    print(
        f"  靠近 water: {at_water_boundary:6,} ({at_water_boundary/total_diff*100:.1f}%)"
    )
    print(
        f"  靠近 solid: {at_solid_boundary:6,} ({at_solid_boundary/total_diff*100:.1f}%)"
    )
    print(f"  孤立:       {isolated:6,} ({isolated/total_diff*100:.1f}%)")

    print("\n前 10 個差異最多的 chunks:")
    sorted_chunks = sorted(chunk_distribution.items(), key=lambda x: -x[1])
    for (cx, cz), count in sorted_chunks[:10]:
        print(f"  chunk({cx:3d}, {cz:3d}): {count:,}")

    # 判斷問題類型
    print("\n" + "-" * 60)
    print("診斷結論")
    print("-" * 60)

    y_below_sea = sum(c for y, c in y_distribution.items() if y < SEA_LEVEL)
    y_at_or_above_sea = sum(c for y, c in y_distribution.items() if y >= SEA_LEVEL)

    if y_below_sea > y_at_or_above_sea * 10:
        print("✓ 差異主要在海平面以下 - 這是海洋/含水層底部的精度問題")
        print("  建議: 這些差異通常是可接受的浮點精度誤差")
    elif at_water_boundary > total_diff * 0.8:
        print("✓ 差異都在水邊界 - 這是水面判斷的精度問題")
        print("  建議: 增加 boundary_tolerance 到 2 可以消除這些")
    else:
        print("⚠️ 需要進一步調查 Aquifer 邏輯")

    print("\n如果這些差異都在水/空氣邊界，它們應該被邊界容差接受。")
    print("當前 boundary_tolerance=1 可能不夠，試試 tolerance=2")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: python analyze_air_water.py <benchmark_dir>")
        sys.exit(1)

    analyze_air_water_diff(sys.argv[1])
