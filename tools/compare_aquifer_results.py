#!/usr/bin/env python3
"""
Compare GPU Aquifer Grid results with Vanilla (Java) Aquifer results.

This script compares the Aquifer Grid output from the GPU implementation
with the reference output from the Vanilla Minecraft Java implementation.

Usage:
    python compare_aquifer_results.py <vanilla_dir> <gpu_dir> [--output <report_file>]

Example:
    python compare_aquifer_results.py \
        run/crust_dumps/benchmark/parallel_benchmark_20260208_184142/aquifer_results \
        run/crust_dumps/benchmark/parallel_benchmark_20260208_184142/aquifer_results_gpu \
        --output comparison_report.txt
"""

import os
import sys
import csv
import argparse
from pathlib import Path
from dataclasses import dataclass
from typing import Dict, List, Tuple, Optional
from collections import defaultdict


@dataclass
class AquiferPoint:
    """Represents a single Aquifer grid point."""

    gridX: int
    gridY: int
    gridZ: int
    centerX: int
    centerY: int
    centerZ: int
    fluidLevel: int
    fluidType: int

    @classmethod
    def from_csv_row(cls, row: Dict[str, str]) -> "AquiferPoint":
        return cls(
            gridX=int(row["gridX"]),
            gridY=int(row["gridY"]),
            gridZ=int(row["gridZ"]),
            centerX=int(row["centerX"]),
            centerY=int(row["centerY"]),
            centerZ=int(row["centerZ"]),
            fluidLevel=int(row["fluidLevel"]),
            fluidType=int(row["fluidType"]),
        )

    def grid_key(self) -> Tuple[int, int, int]:
        return (self.gridX, self.gridY, self.gridZ)

    def matches_center(self, other: "AquiferPoint", tolerance: int = 0) -> bool:
        """Check if center coordinates match within tolerance."""
        return (
            abs(self.centerX - other.centerX) <= tolerance
            and abs(self.centerY - other.centerY) <= tolerance
            and abs(self.centerZ - other.centerZ) <= tolerance
        )

    def matches_fluid(self, other: "AquiferPoint") -> bool:
        """Check if fluid level and type match."""
        return self.fluidLevel == other.fluidLevel and self.fluidType == other.fluidType


FLUID_TYPE_NAMES = {0: "WATER", 1: "LAVA", 2: "AIR", 3: "NONE"}


def load_chunk_csv(filepath: Path) -> Dict[Tuple[int, int, int], AquiferPoint]:
    """Load a chunk CSV file and return a dict keyed by (gridX, gridY, gridZ)."""
    points = {}
    with open(filepath, "r", newline="") as f:
        reader = csv.DictReader(f)
        for row in reader:
            point = AquiferPoint.from_csv_row(row)
            points[point.grid_key()] = point
    return points


def find_chunk_files(directory: Path) -> Dict[Tuple[int, int], Path]:
    """Find all chunk CSV files in a directory."""
    chunks = {}
    if not directory.exists():
        return chunks

    for filepath in directory.glob("chunk_*.csv"):
        name = filepath.stem  # e.g., "chunk_-10_-1"
        parts = name.split("_")
        if len(parts) >= 3:
            try:
                chunkX = int(parts[1])
                chunkZ = int(parts[2])
                chunks[(chunkX, chunkZ)] = filepath
            except ValueError:
                continue
    return chunks


@dataclass
class ChunkComparisonResult:
    """Result of comparing a single chunk."""

    chunkX: int
    chunkZ: int
    vanilla_count: int
    gpu_count: int
    matching_grids: int
    center_mismatches: int
    fluid_mismatches: int
    missing_in_gpu: int
    extra_in_gpu: int
    mismatch_details: List[str]


def compare_chunk(
    vanilla_points: Dict,
    gpu_points: Dict,
    chunkX: int,
    chunkZ: int,
    max_details: int = 10,
) -> ChunkComparisonResult:
    """Compare vanilla and GPU points for a single chunk."""
    details = []
    matching_grids = 0
    center_mismatches = 0
    fluid_mismatches = 0

    vanilla_keys = set(vanilla_points.keys())
    gpu_keys = set(gpu_points.keys())

    common_keys = vanilla_keys & gpu_keys
    missing_in_gpu = vanilla_keys - gpu_keys
    extra_in_gpu = gpu_keys - vanilla_keys

    for key in sorted(common_keys):
        v = vanilla_points[key]
        g = gpu_points[key]

        matches_center = v.matches_center(g)
        matches_fluid = v.matches_fluid(g)

        if matches_center and matches_fluid:
            matching_grids += 1
        else:
            if not matches_center:
                center_mismatches += 1
                if len(details) < max_details:
                    details.append(
                        f"  Center mismatch at grid{key}: "
                        f"vanilla=({v.centerX},{v.centerY},{v.centerZ}) "
                        f"gpu=({g.centerX},{g.centerY},{g.centerZ})"
                    )
            if not matches_fluid:
                fluid_mismatches += 1
                if len(details) < max_details:
                    v_type = FLUID_TYPE_NAMES.get(v.fluidType, str(v.fluidType))
                    g_type = FLUID_TYPE_NAMES.get(g.fluidType, str(g.fluidType))
                    details.append(
                        f"  Fluid mismatch at grid{key}: "
                        f"vanilla=(level={v.fluidLevel}, type={v_type}) "
                        f"gpu=(level={g.fluidLevel}, type={g_type})"
                    )

    # Report missing/extra points
    if missing_in_gpu and len(details) < max_details:
        for key in sorted(missing_in_gpu)[:3]:
            v = vanilla_points[key]
            details.append(
                f"  Missing in GPU: grid{key} (center=({v.centerX},{v.centerY},{v.centerZ}))"
            )

    if extra_in_gpu and len(details) < max_details:
        for key in sorted(extra_in_gpu)[:3]:
            g = gpu_points[key]
            details.append(
                f"  Extra in GPU: grid{key} (center=({g.centerX},{g.centerY},{g.centerZ}))"
            )

    return ChunkComparisonResult(
        chunkX=chunkX,
        chunkZ=chunkZ,
        vanilla_count=len(vanilla_points),
        gpu_count=len(gpu_points),
        matching_grids=matching_grids,
        center_mismatches=center_mismatches,
        fluid_mismatches=fluid_mismatches,
        missing_in_gpu=len(missing_in_gpu),
        extra_in_gpu=len(extra_in_gpu),
        mismatch_details=details,
    )


def compare_directories(
    vanilla_dir: Path, gpu_dir: Path
) -> List[ChunkComparisonResult]:
    """Compare all chunks in two directories."""
    vanilla_chunks = find_chunk_files(vanilla_dir)
    gpu_chunks = find_chunk_files(gpu_dir)

    all_chunk_coords = set(vanilla_chunks.keys()) | set(gpu_chunks.keys())

    results = []
    for coord in sorted(all_chunk_coords):
        chunkX, chunkZ = coord

        if coord not in vanilla_chunks:
            # GPU has chunk but vanilla doesn't
            gpu_points = load_chunk_csv(gpu_chunks[coord])
            results.append(
                ChunkComparisonResult(
                    chunkX=chunkX,
                    chunkZ=chunkZ,
                    vanilla_count=0,
                    gpu_count=len(gpu_points),
                    matching_grids=0,
                    center_mismatches=0,
                    fluid_mismatches=0,
                    missing_in_gpu=0,
                    extra_in_gpu=len(gpu_points),
                    mismatch_details=[f"  Chunk only in GPU (no vanilla reference)"],
                )
            )
            continue

        if coord not in gpu_chunks:
            # Vanilla has chunk but GPU doesn't
            vanilla_points = load_chunk_csv(vanilla_chunks[coord])
            results.append(
                ChunkComparisonResult(
                    chunkX=chunkX,
                    chunkZ=chunkZ,
                    vanilla_count=len(vanilla_points),
                    gpu_count=0,
                    matching_grids=0,
                    center_mismatches=0,
                    fluid_mismatches=0,
                    missing_in_gpu=len(vanilla_points),
                    extra_in_gpu=0,
                    mismatch_details=[f"  Chunk missing in GPU output"],
                )
            )
            continue

        # Both have the chunk
        vanilla_points = load_chunk_csv(vanilla_chunks[coord])
        gpu_points = load_chunk_csv(gpu_chunks[coord])
        result = compare_chunk(vanilla_points, gpu_points, chunkX, chunkZ)
        results.append(result)

    return results


def print_summary(results: List[ChunkComparisonResult], output=None):
    """Print a summary of comparison results."""

    def out(line=""):
        print(line)
        if output:
            output.write(line + "\n")

    total_chunks = len(results)
    perfect_matches = sum(
        1
        for r in results
        if r.matching_grids == r.vanilla_count == r.gpu_count > 0
        and r.center_mismatches == 0
        and r.fluid_mismatches == 0
    )

    total_vanilla_points = sum(r.vanilla_count for r in results)
    total_gpu_points = sum(r.gpu_count for r in results)
    total_matching = sum(r.matching_grids for r in results)
    total_center_mismatches = sum(r.center_mismatches for r in results)
    total_fluid_mismatches = sum(r.fluid_mismatches for r in results)
    total_missing = sum(r.missing_in_gpu for r in results)
    total_extra = sum(r.extra_in_gpu for r in results)

    out("=" * 80)
    out("AQUIFER GRID COMPARISON SUMMARY")
    out("=" * 80)
    out()
    out(f"Total chunks compared: {total_chunks}")
    out(
        f"Perfect matches: {perfect_matches} / {total_chunks} ({100*perfect_matches/max(1,total_chunks):.1f}%)"
    )
    out()
    out("Point Statistics:")
    out(f"  Vanilla total points:  {total_vanilla_points}")
    out(f"  GPU total points:      {total_gpu_points}")
    out(f"  Matching grid points:  {total_matching}")
    out()
    out("Mismatches:")
    out(f"  Center mismatches:     {total_center_mismatches}")
    out(f"  Fluid mismatches:      {total_fluid_mismatches}")
    out(f"  Missing in GPU:        {total_missing}")
    out(f"  Extra in GPU:          {total_extra}")
    out()

    if (
        total_center_mismatches == 0
        and total_fluid_mismatches == 0
        and total_missing == 0
    ):
        out("✅ GPU output matches vanilla perfectly!")
    else:
        out("❌ Differences detected. See details below.")

    # Show problematic chunks
    problematic = [
        r
        for r in results
        if r.center_mismatches > 0 or r.fluid_mismatches > 0 or r.missing_in_gpu > 0
    ]
    if problematic:
        out()
        out("-" * 80)
        out(f"PROBLEMATIC CHUNKS ({len(problematic)}):")
        out("-" * 80)

        for r in problematic[:20]:  # Limit to first 20
            out()
            out(f"Chunk ({r.chunkX}, {r.chunkZ}):")
            out(f"  Vanilla: {r.vanilla_count} points, GPU: {r.gpu_count} points")
            out(
                f"  Matching: {r.matching_grids}, Center mismatch: {r.center_mismatches}, Fluid mismatch: {r.fluid_mismatches}"
            )
            out(f"  Missing: {r.missing_in_gpu}, Extra: {r.extra_in_gpu}")
            for detail in r.mismatch_details:
                out(detail)

        if len(problematic) > 20:
            out(f"\n... and {len(problematic) - 20} more problematic chunks")


def main():
    parser = argparse.ArgumentParser(
        description="Compare GPU and Vanilla Aquifer Grid results"
    )
    parser.add_argument(
        "vanilla_dir", help="Directory containing vanilla aquifer CSV files"
    )
    parser.add_argument("gpu_dir", help="Directory containing GPU aquifer CSV files")
    parser.add_argument("--output", "-o", help="Output report file")
    args = parser.parse_args()

    vanilla_dir = Path(args.vanilla_dir)
    gpu_dir = Path(args.gpu_dir)

    if not vanilla_dir.exists():
        print(f"Error: Vanilla directory not found: {vanilla_dir}")
        sys.exit(1)

    if not gpu_dir.exists():
        print(f"Error: GPU directory not found: {gpu_dir}")
        sys.exit(1)

    print(f"Comparing:")
    print(f"  Vanilla: {vanilla_dir}")
    print(f"  GPU:     {gpu_dir}")
    print()

    results = compare_directories(vanilla_dir, gpu_dir)

    output_file = None
    if args.output:
        output_file = open(args.output, "w")

    print_summary(results, output_file)

    if output_file:
        output_file.close()
        print(f"\nReport saved to: {args.output}")


if __name__ == "__main__":
    main()
