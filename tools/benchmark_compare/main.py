#!/usr/bin/env python3
"""
Benchmark Compare Tool v2 - Main Entry Point

用法:
    python main.py <benchmark_dir> [options]

示例:
    # 對比所有（方塊和群系）
    python main.py /path/to/benchmark

    # 只對比群系
    python main.py /path/to/benchmark --biome-only

    # 指定方塊分組（將礦石合併為石頭）
    python main.py /path/to/benchmark --block-groups "10:1,11:1,12:1"

    # 輸出詳細 JSON
    python main.py /path/to/benchmark -o report.json
"""

import argparse
import json
import sys
from pathlib import Path
from datetime import datetime
from dataclasses import asdict

from comparator import run_comparison, print_result, AggregatedResult, ChunkDataLoader


def parse_id_groups(groups_str: str) -> dict:
    """
    解析 ID 分組字符串
    格式: "10:1,11:1,12:1" -> {10: 1, 11: 1, 12: 1}
    """
    if not groups_str:
        return {}

    result = {}
    for pair in groups_str.split(","):
        if ":" in pair:
            src, dst = pair.split(":")
            result[int(src.strip())] = int(dst.strip())
    return result


def save_report(
    block_result: AggregatedResult,
    biome_result: AggregatedResult,
    output_path: str,
    benchmark_dir: str,
):
    """保存 JSON 報告"""

    def convert_types(obj):
        if isinstance(obj, dict):
            # 將 tuple key 轉為字符串
            return {
                (f"{k[0]}->{k[1]}" if isinstance(k, tuple) else k): convert_types(v)
                for k, v in obj.items()
            }
        elif isinstance(obj, list):
            return [convert_types(v) for v in obj]
        elif hasattr(obj, "item"):
            return obj.item()
        else:
            return obj

    report = {
        "benchmark_dir": benchmark_dir,
        "timestamp": datetime.now().isoformat(),
        "block": convert_types(asdict(block_result)) if block_result else None,
        "biome": convert_types(asdict(biome_result)) if biome_result else None,
    }

    with open(output_path, "w") as f:
        json.dump(report, f, indent=2)

    print(f"\nReport saved to: {output_path}")


def main():
    parser = argparse.ArgumentParser(
        description="Compare GPU vs CPU benchmark results",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__,
    )

    parser.add_argument("benchmark_dir", help="Path to benchmark directory")

    parser.add_argument("--block-only", action="store_true", help="Only compare blocks")
    parser.add_argument("--biome-only", action="store_true", help="Only compare biomes")

    parser.add_argument(
        "--block-tolerance",
        type=int,
        default=1,
        help="Block boundary tolerance (default: 1)",
    )
    parser.add_argument(
        "--biome-tolerance",
        type=int,
        default=1,
        help="Biome boundary tolerance (default: 1)",
    )

    parser.add_argument(
        "--block-groups",
        type=str,
        default="",
        help="Block ID groups, e.g. '10:1,11:1' merges 10,11 into 1",
    )
    parser.add_argument("--biome-groups", type=str, default="", help="Biome ID groups")

    parser.add_argument(
        "--workers",
        "-j",
        type=int,
        default=8,
        help="Number of worker threads (default: 8)",
    )

    parser.add_argument("--output", "-o", type=str, help="Output JSON report path")

    args = parser.parse_args()

    if not Path(args.benchmark_dir).exists():
        print(f"Error: Directory not found: {args.benchmark_dir}")
        sys.exit(1)

    # 解析 ID 分組
    block_groups = parse_id_groups(args.block_groups)
    biome_groups = parse_id_groups(args.biome_groups)

    block_result = None
    biome_result = None

    # 執行方塊對比
    if not args.biome_only:
        print("Comparing blocks...")
        block_result = run_comparison(
            args.benchmark_dir,
            data_type="block",
            boundary_tolerance=args.block_tolerance,
            id_groups=block_groups,
            max_workers=args.workers,
        )
        print_result(block_result, "BLOCK")

    # 執行群系對比
    if not args.block_only:
        print("Comparing biomes...")
        biome_result = run_comparison(
            args.benchmark_dir,
            data_type="biome",
            boundary_tolerance=args.biome_tolerance,
            id_groups=biome_groups,
            max_workers=args.workers,
        )
        print_result(biome_result, "BIOME")

    # 保存報告
    if args.output:
        save_report(block_result, biome_result, args.output, args.benchmark_dir)
    else:
        default_output = Path(args.benchmark_dir) / "comparison_report_v2.json"
        save_report(block_result, biome_result, str(default_output), args.benchmark_dir)


if __name__ == "__main__":
    main()
