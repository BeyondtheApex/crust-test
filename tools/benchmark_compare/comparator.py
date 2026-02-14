"""
Benchmark Compare Tool v2 - Unified Comparator

統一的網格對比模組，支持方塊和群系。
"""

import numpy as np
from dataclasses import dataclass, field
from typing import List, Tuple, Set, Dict, Optional, Callable
from scipy import ndimage
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import json


@dataclass
class GridCompareResult:
    """單個 chunk 的對比結果"""

    chunk_x: int
    chunk_z: int

    # 基本統計
    total_cells: int = 0
    exact_match: int = 0
    mismatch: int = 0

    # 分類後的差異
    boundary_diff: int = 0  # 邊界差異（可接受）
    interior_diff: int = 0  # 內部差異（問題）

    # 每個 section 的差異數
    section_mismatches: List[int] = field(default_factory=list)

    # ID 轉換統計 {(src_id, dst_id): count}
    transitions: Dict[Tuple[int, int], int] = field(default_factory=dict)

    @property
    def match_rate(self) -> float:
        return self.exact_match / self.total_cells if self.total_cells > 0 else 0

    @property
    def acceptable_rate(self) -> float:
        return (
            (self.exact_match + self.boundary_diff) / self.total_cells
            if self.total_cells > 0
            else 0
        )


@dataclass
class AggregatedResult:
    """所有 chunk 的匯總結果"""

    total_chunks: int = 0
    compared_chunks: int = 0

    total_cells: int = 0
    exact_match: int = 0
    boundary_diff: int = 0
    interior_diff: int = 0

    # 全局 ID 轉換統計
    transitions: Dict[Tuple[int, int], int] = field(default_factory=dict)

    # 有問題的 chunk 列表
    problem_chunks: List[Tuple[int, int]] = field(default_factory=list)

    # 每個 section 的匯總
    section_totals: List[int] = field(default_factory=list)

    @property
    def match_rate(self) -> float:
        return self.exact_match / self.total_cells if self.total_cells > 0 else 0

    @property
    def acceptable_rate(self) -> float:
        return (
            (self.exact_match + self.boundary_diff) / self.total_cells
            if self.total_cells > 0
            else 0
        )


class GridComparator:
    """
    統一的網格對比器

    支持任意大小的網格（方塊 16x16x16，群系 4x4x4）
    支持自定義 ID 分組來合併某些 ID 的對比
    """

    def __init__(
        self, boundary_tolerance: int = 1, id_groups: Optional[Dict[int, int]] = None
    ):
        """
        Args:
            boundary_tolerance: 邊界容差（格數）
            id_groups: ID 映射表 {原ID: 組ID}，用於合併對比
                       例如 {10: 1, 11: 1, 12: 1} 將 10,11,12 都視為 1
        """
        self.boundary_tolerance = boundary_tolerance
        self.id_groups = id_groups or {}

    def _map_ids(self, data: np.ndarray) -> np.ndarray:
        """將 ID 映射到組 ID"""
        if not self.id_groups:
            return data

        result = data.copy()
        for src_id, group_id in self.id_groups.items():
            result[data == src_id] = group_id
        return result

    def _compute_boundary_mask(
        self, ref_data: np.ndarray, test_data: np.ndarray
    ) -> np.ndarray:
        """
        計算邊界遮罩

        邊界定義：在 ref 或 test 中，相鄰格子的 ID 不同的位置
        """
        # 找出兩組數據中的邊界
        ref_edges = self._find_edges(ref_data)
        test_edges = self._find_edges(test_data)

        # 合併邊界
        combined = ref_edges | test_edges

        # 擴展邊界區域
        if self.boundary_tolerance > 0:
            struct = ndimage.generate_binary_structure(ref_data.ndim, 1)
            for _ in range(self.boundary_tolerance):
                combined = ndimage.binary_dilation(combined, struct)

        return combined

    def _find_edges(self, data: np.ndarray) -> np.ndarray:
        """找出 ID 變化的位置（邊界）"""
        edges = np.zeros_like(data, dtype=bool)

        # 檢查每個維度的相鄰變化
        for axis in range(data.ndim):
            # 沿 axis 方向的變化
            slices_before = [slice(None)] * data.ndim
            slices_after = [slice(None)] * data.ndim
            slices_before[axis] = slice(None, -1)
            slices_after[axis] = slice(1, None)

            diff = data[tuple(slices_before)] != data[tuple(slices_after)]

            # 標記變化的兩側
            edges[tuple(slices_before)] |= diff
            edges[tuple(slices_after)] |= diff

        return edges

    def compare(
        self,
        ref_data: np.ndarray,
        test_data: np.ndarray,
        chunk_x: int = 0,
        chunk_z: int = 0,
        num_sections: int = 24,
    ) -> GridCompareResult:
        """
        對比兩組網格數據

        Args:
            ref_data: 參考數據 (shape: sections × cells_per_section)
            test_data: 測試數據
            chunk_x, chunk_z: chunk 座標
            num_sections: section 數量
        """
        result = GridCompareResult(chunk_x=chunk_x, chunk_z=chunk_z)
        result.total_cells = ref_data.size

        # 映射 ID（如果有分組）
        ref_mapped = self._map_ids(ref_data)
        test_mapped = self._map_ids(test_data)

        # 找出不匹配
        mismatch_mask = ref_mapped != test_mapped
        result.mismatch = int(np.sum(mismatch_mask))
        result.exact_match = result.total_cells - result.mismatch

        if result.mismatch == 0:
            result.section_mismatches = [0] * num_sections
            return result

        # 計算邊界遮罩
        boundary_mask = self._compute_boundary_mask(ref_mapped, test_mapped)

        # 分類差異
        boundary_mismatch = mismatch_mask & boundary_mask
        interior_mismatch = mismatch_mask & ~boundary_mask

        result.boundary_diff = int(np.sum(boundary_mismatch))
        result.interior_diff = int(np.sum(interior_mismatch))

        # 每個 section 的統計
        cells_per_section = result.total_cells // num_sections
        flat_mismatch = mismatch_mask.reshape(num_sections, -1)
        result.section_mismatches = [
            int(np.sum(flat_mismatch[s])) for s in range(num_sections)
        ]

        # ID 轉換統計（用原始 ID，不是映射後的）
        ref_vals = ref_data[mismatch_mask]
        test_vals = test_data[mismatch_mask]
        for r, t in zip(ref_vals.flat, test_vals.flat):
            key = (int(r), int(t))
            result.transitions[key] = result.transitions.get(key, 0) + 1

        return result


class ChunkDataLoader:
    """Chunk 數據加載器"""

    def __init__(self, benchmark_dir: str):
        self.benchmark_dir = Path(benchmark_dir)

    def get_chunk_list(self) -> List[Tuple[int, int]]:
        """獲取所有可用的 chunk 座標"""
        block_dir = self.benchmark_dir / "block_results"
        chunks = []
        if block_dir.exists():
            for f in block_dir.glob("chunk_*.bin"):
                parts = f.stem.split("_")
                if len(parts) == 3:
                    chunks.append((int(parts[1]), int(parts[2])))
        return sorted(chunks)

    def load_blocks(self, x: int, z: int, source: str) -> Optional[np.ndarray]:
        """加載方塊數據，返回 (24, 16, 16, 16) 的數組"""
        if source == "cpu":
            path = self.benchmark_dir / "block_results" / f"chunk_{x}_{z}.bin"
        else:
            path = self.benchmark_dir / "gpu_block_results" / f"chunk_{x}_{z}.bin"

        if not path.exists():
            return None

        data = np.fromfile(path, dtype="<u2")
        if len(data) != 24 * 4096:
            return None
        return data.reshape(24, 16, 16, 16)

    def load_biomes(self, x: int, z: int, source: str) -> Optional[np.ndarray]:
        """加載群系數據，返回 (24, 4, 4, 4) 的數組"""
        if source == "cpu":
            path = self.benchmark_dir / "biome_results" / f"chunk_{x}_{z}.bin"
        else:
            path = self.benchmark_dir / "gpu_biome_results" / f"chunk_{x}_{z}.bin"

        if not path.exists():
            return None

        data = np.fromfile(path, dtype="<u2")
        if len(data) != 24 * 64:
            return None
        return data.reshape(24, 4, 4, 4)


def compare_chunk_worker(args: tuple) -> Optional[GridCompareResult]:
    """多線程 worker 函數"""
    loader, comparator, x, z, data_type = args

    if data_type == "block":
        ref = loader.load_blocks(x, z, "cpu")
        test = loader.load_blocks(x, z, "gpu")
    else:
        ref = loader.load_biomes(x, z, "cpu")
        test = loader.load_biomes(x, z, "gpu")

    if ref is None or test is None:
        return None

    return comparator.compare(ref, test, x, z)


def run_comparison(
    benchmark_dir: str,
    data_type: str = "block",
    boundary_tolerance: int = 1,
    id_groups: Optional[Dict[int, int]] = None,
    max_workers: int = 8,
) -> AggregatedResult:
    """
    執行對比

    Args:
        benchmark_dir: benchmark 目錄
        data_type: "block" 或 "biome"
        boundary_tolerance: 邊界容差
        id_groups: ID 分組映射
        max_workers: 線程數
    """
    loader = ChunkDataLoader(benchmark_dir)
    comparator = GridComparator(
        boundary_tolerance=boundary_tolerance, id_groups=id_groups
    )

    chunks = loader.get_chunk_list()
    agg = AggregatedResult()
    agg.total_chunks = len(chunks)
    agg.section_totals = [0] * 24

    # 準備任務
    tasks = [(loader, comparator, x, z, data_type) for x, z in chunks]

    # 多線程執行
    results = []
    with ThreadPoolExecutor(max_workers=max_workers) as executor:
        futures = {executor.submit(compare_chunk_worker, t): t for t in tasks}
        for future in as_completed(futures):
            result = future.result()
            if result:
                results.append(result)

    # 匯總結果
    for r in results:
        agg.compared_chunks += 1
        agg.total_cells += r.total_cells
        agg.exact_match += r.exact_match
        agg.boundary_diff += r.boundary_diff
        agg.interior_diff += r.interior_diff

        # 匯總轉換
        for key, count in r.transitions.items():
            agg.transitions[key] = agg.transitions.get(key, 0) + count

        # 問題 chunk
        if r.interior_diff > 0:
            agg.problem_chunks.append((r.chunk_x, r.chunk_z))

        # Section 匯總
        for s, count in enumerate(r.section_mismatches):
            agg.section_totals[s] += count

    return agg


def print_result(result: AggregatedResult, data_type: str):
    """格式化輸出結果"""
    print()
    print("=" * 60)
    print(f"{data_type.upper()} COMPARISON RESULT")
    print("=" * 60)
    print(f"Chunks: {result.compared_chunks} / {result.total_chunks}")
    print(f"Total cells: {result.total_cells:,}")
    print()
    print(f"Exact match:   {result.exact_match:>12,} ({result.match_rate*100:6.2f}%)")
    print(f"Boundary diff: {result.boundary_diff:>12,} (acceptable)")
    print(f"Interior diff: {result.interior_diff:>12,} (PROBLEM)")
    print(f"Acceptable:    {result.acceptable_rate*100:6.2f}%")

    if result.transitions:
        print()
        print("Top 15 ID transitions:")
        sorted_trans = sorted(result.transitions.items(), key=lambda x: -x[1])
        for (src, dst), count in sorted_trans[:15]:
            pct = count * 100 / sum(result.transitions.values())
            print(f"  {src:5d} -> {dst:5d}: {count:10,} ({pct:5.2f}%)")

    if result.section_totals:
        print()
        print("Per-section mismatches:")
        for s, count in enumerate(result.section_totals):
            if count > 0:
                y_min = -64 + s * 16
                print(f"  Section {s:2d} (Y={y_min:4d}~{y_min+15:4d}): {count:10,}")

    if result.problem_chunks:
        print()
        print(f"Problem chunks ({len(result.problem_chunks)}):")
        shown = result.problem_chunks[:10]
        print(f"  {', '.join(f'({x},{z})' for x,z in shown)}")
        if len(result.problem_chunks) > 10:
            print(f"  ... and {len(result.problem_chunks) - 10} more")

    print()
    if result.interior_diff == 0:
        print("✅ PASS: All differences at boundaries")
    else:
        print("❌ FAIL: Interior differences detected")
    print("=" * 60)
