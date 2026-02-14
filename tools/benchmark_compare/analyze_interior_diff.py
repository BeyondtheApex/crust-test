#!/usr/bin/env python3
"""
分析內部差異 (Interior Diff)

目標：
1. 找出內部差異的具體 ID 轉換
2. 分析差異的空間分佈
3. 判斷是否是空洞內部的問題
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
    """計算邊界遮罩"""
    from scipy import ndimage

    ref_edges = find_edges(ref)
    test_edges = find_edges(test)
    combined = ref_edges | test_edges

    if tolerance > 0:
        struct = ndimage.generate_binary_structure(ref.ndim, 1)
        for _ in range(tolerance):
            combined = ndimage.binary_dilation(combined, struct)

    return combined


def analyze_interior_diff(benchmark_dir: str, block_registry_path: str = None):
    """分析內部差異"""

    benchmark_path = Path(benchmark_dir)
    cpu_dir = benchmark_path / "block_results"
    gpu_dir = benchmark_path / "gpu_block_results"

    # 加載方塊註冊表
    block_names = {}
    if block_registry_path:
        with open(block_registry_path) as f:
            registry = json.load(f)
            for name, id_ in registry.get("blockRegistry", {}).items():
                block_names[id_] = name

    def get_name(id_):
        return block_names.get(id_, f"id_{id_}")

    # 統計
    interior_transitions = defaultdict(int)  # {(src, dst): count}
    interior_locations = []  # [(chunk_x, chunk_z, section, local_y, local_z, local_x)]
    total_interior = 0

    # 分析空洞相關
    air_interior = 0  # 涉及空氣的內部差異
    water_interior = 0  # 涉及水的內部差異
    stone_related = 0  # 涉及石頭的內部差異

    # 獲取所有 chunk
    chunks = []
    for f in cpu_dir.glob("chunk_*.bin"):
        parts = f.stem.split("_")
        if len(parts) == 3:
            chunks.append((int(parts[1]), int(parts[2])))

    print(f"分析 {len(chunks)} 個 chunks...")

    for i, (cx, cz) in enumerate(sorted(chunks)):
        cpu_path = cpu_dir / f"chunk_{cx}_{cz}.bin"
        gpu_path = gpu_dir / f"chunk_{cx}_{cz}.bin"

        if not gpu_path.exists():
            continue

        cpu_data = load_block_data(cpu_path)
        gpu_data = load_block_data(gpu_path)

        # 計算遮罩
        mismatch = cpu_data != gpu_data
        if not np.any(mismatch):
            continue

        boundary = compute_boundary_mask(cpu_data, gpu_data)
        interior = mismatch & ~boundary

        if not np.any(interior):
            continue

        # 收集內部差異
        indices = np.where(interior)
        for s, y, z, x in zip(*indices):
            cpu_id = int(cpu_data[s, y, z, x])
            gpu_id = int(gpu_data[s, y, z, x])

            interior_transitions[(cpu_id, gpu_id)] += 1
            total_interior += 1

            # 分類
            if cpu_id == 0 or gpu_id == 0:  # air
                air_interior += 1
            if cpu_id == 86 or gpu_id == 86:  # water (假設)
                water_interior += 1
            if cpu_id == 1 or gpu_id == 1:  # stone
                stone_related += 1

            # 只保存前 100 個位置作為樣例
            if len(interior_locations) < 100:
                interior_locations.append((cx, cz, s, y, z, x))

    # 輸出結果
    print("\n" + "=" * 60)
    print("內部差異分析報告")
    print("=" * 60)

    print(f"\n總內部差異數: {total_interior:,}")

    print(f"\n分類統計:")
    print(
        f"  涉及空氣 (air): {air_interior:,} ({air_interior/total_interior*100:.2f}%)"
    )
    print(
        f"  涉及水 (water): {water_interior:,} ({water_interior/total_interior*100:.2f}%)"
    )
    print(
        f"  涉及石頭 (stone): {stone_related:,} ({stone_related/total_interior*100:.2f}%)"
    )

    print("\n前 20 個最常見的 ID 轉換:")
    sorted_transitions = sorted(interior_transitions.items(), key=lambda x: -x[1])
    for (src, dst), count in sorted_transitions[:20]:
        pct = count / total_interior * 100
        src_name = get_name(src)
        dst_name = get_name(dst)
        print(f"  {src_name:30} -> {dst_name:30}: {count:8,} ({pct:5.2f}%)")

    print("\n樣例位置 (前 10 個):")
    for cx, cz, s, y, z, x in interior_locations[:10]:
        world_y = s * 16 + y - 64  # 假設 minY = -64
        print(f"  chunk({cx}, {cz}) section={s} local=({x}, {y}, {z}) worldY={world_y}")

    # 分析空洞結構
    print("\n" + "-" * 60)
    print("空洞結構分析")
    print("-" * 60)

    # 檢查是否大多數是 air <-> 非 air 的轉換
    air_nonair_count = 0
    for (src, dst), count in interior_transitions.items():
        if (src == 0 and dst != 0) or (src != 0 and dst == 0):
            air_nonair_count += count

    print(
        f"空氣 <-> 非空氣 轉換: {air_nonair_count:,} ({air_nonair_count/total_interior*100:.2f}%)"
    )

    if air_nonair_count > total_interior * 0.5:
        print("\n⚠️ 大部分內部差異是空氣/非空氣的邊界問題")
        print("   建議: 增加 boundary_tolerance 或檢查 GPU 的浮點精度")

    # 檢查礦石相關
    print("\n" + "-" * 60)
    print("礦石相關分析")
    print("-" * 60)

    ore_keywords = [
        "ore",
        "copper",
        "iron",
        "coal",
        "gold",
        "diamond",
        "lapis",
        "redstone",
        "emerald",
    ]
    ore_transitions = defaultdict(int)
    for (src, dst), count in interior_transitions.items():
        src_name = get_name(src).lower()
        dst_name = get_name(dst).lower()
        if any(kw in src_name for kw in ore_keywords) or any(
            kw in dst_name for kw in ore_keywords
        ):
            ore_transitions[(src, dst)] = count

    if ore_transitions:
        print("礦石相關轉換:")
        for (src, dst), count in sorted(ore_transitions.items(), key=lambda x: -x[1])[
            :10
        ]:
            print(f"  {get_name(src):30} -> {get_name(dst):30}: {count:,}")
    else:
        print("沒有礦石相關的內部差異 ✓")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(
            "Usage: python analyze_interior_diff.py <benchmark_dir> [block_registry.json]"
        )
        sys.exit(1)

    benchmark_dir = sys.argv[1]
    registry_path = sys.argv[2] if len(sys.argv) > 2 else None

    analyze_interior_diff(benchmark_dir, registry_path)
