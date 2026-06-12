#!/usr/bin/env python3
"""Archive a small GPU worldgen validation case from a benchmark dump.

The source dump under run/crust_dumps is treated as an immutable local cache.
This script copies the minimal validation closure into native/tests/gpu_validation:

  data/<case_id>/ir/
  data/<case_id>/gpu_block_results/
  data/<case_id>/gpu_biome_results/
  data/<case_id>/manifest.json
  cases/<case_id>.json

Only selected chunk columns are copied, so the archived data can be committed
without pulling in a full benchmark output directory.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
from pathlib import Path


DEFAULT_MIN_Y = -64
DEFAULT_MAX_Y = 320
DEFAULT_HEIGHT = 384
DEFAULT_SEA_LEVEL = 63
DEFAULT_LAVA_LEVEL = -54
DEFAULT_WORKGROUP_SIZE = 64
DEFAULT_MAX_COLUMNS_PER_BATCH = 64
DEFAULT_REGION_POOL_CAPACITY = 384


def parse_chunk(value: str) -> tuple[int, int]:
    try:
        x_text, z_text = value.split(",", 1)
        return int(x_text), int(z_text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError("chunk must be formatted as x,z") from exc


def repo_root_from_script() -> Path:
    return Path(__file__).resolve().parents[3]


def relpath_posix(path: Path, start: Path) -> str:
    return Path(*path.resolve().relative_to(start.resolve()).parts).as_posix()


def relpath_between(path: Path, start: Path) -> str:
    return Path(os.path.relpath(path.resolve(), start.resolve())).as_posix()


def copy_file(src: Path, dst: Path, *, overwrite: bool) -> None:
    if not src.exists():
        raise FileNotFoundError(src)
    if dst.exists() and not overwrite:
        raise FileExistsError(f"{dst} already exists; pass --overwrite to replace it")
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def copy_ir(source_ir_dir: Path, archive_ir_dir: Path, *, overwrite: bool) -> list[str]:
    copied: list[str] = []
    archive_ir_dir.mkdir(parents=True, exist_ok=True)
    for src in sorted(source_ir_dir.iterdir()):
        if src.is_file() and src.suffix in {".bin", ".json"}:
            copy_file(src, archive_ir_dir / src.name, overwrite=overwrite)
            copied.append(src.name)
    if not copied:
        raise RuntimeError(f"no .bin/.json IR inputs found in {source_ir_dir}")
    return copied


def copy_gpu_outputs(source_dir: Path, archive_dir: Path, chunks: list[tuple[int, int]], *, overwrite: bool) -> list[str]:
    copied: list[str] = []
    archive_dir.mkdir(parents=True, exist_ok=True)
    for x, z in chunks:
        name = f"chunk_{x}_{z}.bin"
        copy_file(source_dir / name, archive_dir / name, overwrite=overwrite)
        copied.append(name)
    return copied


def default_chunks(metadata: dict) -> list[tuple[int, int]]:
    center_x = int(metadata["centerX"])
    center_z = int(metadata["centerZ"])
    radius = int(metadata["radius"])
    return [
        (center_x, center_z),
        (center_x - radius, center_z - radius),
        (center_x + radius, center_z + radius),
        (-16, -16),
        (0, 0),
    ]


def write_json(path: Path, value: dict, *, overwrite: bool) -> None:
    if path.exists() and not overwrite:
        raise FileExistsError(f"{path} already exists; pass --overwrite to replace it")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def make_case(case_id: str,
              case_dir: Path,
              archive_dir: Path,
              metadata: dict,
              chunks: list[tuple[int, int]],
              include_beardifier: bool,
              args: argparse.Namespace) -> dict:
    archive_rel = relpath_between(archive_dir, case_dir)
    return {
        "id": case_id,
        "version": args.case_version,
        "benchmarkDir": archive_rel,
        "irDir": f"{archive_rel}/ir",
        "config": {
            "minY": args.min_y,
            "maxY": args.max_y,
            "height": args.height,
            "seaLevel": args.sea_level,
            "lavaLevel": args.lava_level,
            "noiseSizeHorizontal": args.noise_size_horizontal,
            "noiseSizeVertical": args.noise_size_vertical,
            "worldSeed": int(metadata["seed"]),
        },
        "options": {
            "enableAquifer": True,
            "enableOreVein": True,
            "enableBiomeOutput": True,
            "enableBlockGeneration": True,
            "enableBeardifier": include_beardifier,
            "enableTransferQueue": False,
            "enableTimelineSemaphore": False,
            "enableShaderCache": False,
            "phase3Variant": "current",
            "workgroupSize": args.workgroup_size,
            "maxColumnsPerBatch": args.max_columns_per_batch,
            "regionPoolCapacity": args.region_pool_capacity,
        },
        "chunkColumns": [{"x": x, "z": z} for x, z in chunks],
    }


def main() -> int:
    repo_root = repo_root_from_script()
    validation_dir = repo_root / "native" / "tests" / "gpu_validation"

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", required=True, type=Path, help="Benchmark dump directory under run/crust_dumps/benchmark")
    parser.add_argument("--case-id", required=True, help="Validation case id and archive directory name")
    parser.add_argument("--chunk", action="append", type=parse_chunk, default=[],
                        help="Chunk column to archive, formatted x,z. Repeat for multiple chunks.")
    parser.add_argument("--output-root", type=Path, default=validation_dir / "data")
    parser.add_argument("--case-dir", type=Path, default=validation_dir / "cases")
    parser.add_argument("--case-version", type=int, default=1)
    parser.add_argument("--overwrite", action="store_true")
    parser.add_argument("--include-beardifier", action="store_true",
                        help="Copy selected beardifier_data chunk files when present and enableBeardifier in the case.")
    parser.add_argument("--min-y", type=int, default=DEFAULT_MIN_Y)
    parser.add_argument("--max-y", type=int, default=DEFAULT_MAX_Y)
    parser.add_argument("--height", type=int, default=DEFAULT_HEIGHT)
    parser.add_argument("--sea-level", type=int, default=DEFAULT_SEA_LEVEL)
    parser.add_argument("--lava-level", type=int, default=DEFAULT_LAVA_LEVEL)
    parser.add_argument("--noise-size-horizontal", type=int, default=1)
    parser.add_argument("--noise-size-vertical", type=int, default=2)
    parser.add_argument("--workgroup-size", type=int, default=DEFAULT_WORKGROUP_SIZE)
    parser.add_argument("--max-columns-per-batch", type=int, default=DEFAULT_MAX_COLUMNS_PER_BATCH)
    parser.add_argument("--region-pool-capacity", type=int, default=DEFAULT_REGION_POOL_CAPACITY)
    args = parser.parse_args()

    source = args.source.resolve()
    if not source.exists():
        raise FileNotFoundError(source)

    metadata_path = source / "metadata.json"
    metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    chunks = args.chunk or default_chunks(metadata)

    archive_dir = args.output_root.resolve() / args.case_id
    if archive_dir.exists() and not args.overwrite:
        raise FileExistsError(f"{archive_dir} already exists; pass --overwrite to replace it")

    copied_ir = copy_ir(source / "ir", archive_dir / "ir", overwrite=args.overwrite)
    copied_blocks = copy_gpu_outputs(source / "gpu_block_results", archive_dir / "gpu_block_results", chunks, overwrite=args.overwrite)
    copied_biomes = copy_gpu_outputs(source / "gpu_biome_results", archive_dir / "gpu_biome_results", chunks, overwrite=args.overwrite)

    copied_beardifier: list[str] = []
    if args.include_beardifier:
        beardifier_dir = source / "beardifier_data"
        for x, z in chunks:
            src = beardifier_dir / f"chunk_{x}_{z}.bin"
            if src.exists():
                copy_file(src, archive_dir / "beardifier_data" / src.name, overwrite=args.overwrite)
                copied_beardifier.append(src.name)

    manifest = {
        "archiveFormat": 1,
        "caseId": args.case_id,
        "sourceDumpName": source.name,
        "sourceMode": metadata.get("mode"),
        "sourceSeed": int(metadata["seed"]),
        "sourceCenter": {"x": int(metadata["centerX"]), "z": int(metadata["centerZ"])},
        "sourceRadius": int(metadata["radius"]),
        "sourceChunkCount": int(metadata["chunkCount"]),
        "selectedChunks": [{"x": x, "z": z} for x, z in chunks],
        "copiedIrFiles": copied_ir,
        "copiedBlockResultFiles": copied_blocks,
        "copiedBiomeResultFiles": copied_biomes,
        "copiedBeardifierFiles": copied_beardifier,
    }
    write_json(archive_dir / "manifest.json", manifest, overwrite=args.overwrite)

    case = make_case(args.case_id, args.case_dir.resolve(), archive_dir, metadata, chunks, args.include_beardifier, args)
    case_path = args.case_dir.resolve() / f"{args.case_id}.json"
    write_json(case_path, case, overwrite=args.overwrite)

    print(f"Archived validation data: {archive_dir}")
    print(f"Wrote case: {case_path}")
    print(f"Chunks: {', '.join(f'{x},{z}' for x, z in chunks)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
