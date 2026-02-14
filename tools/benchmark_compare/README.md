# Benchmark Compare Tool

GPU vs CPU (Java) benchmark result comparison tool.

## Features

- **Block Comparison**: Compare terrain generation with SDF-based boundary tolerance
- **Biome Comparison**: Compare biome placement with boundary tolerance
- **Diff Report**: Generate detailed difference reports

## Data Format

### Block Data (`block_results/`, `gpu_block_results/`)

- File: `chunk_{x}_{z}.bin`
- Size: 196608 bytes
- Format: `uint16_t[24 * 4096]` (24 sections × 4096 blocks)
- Layout: `blockIds[sectionY * 4096 + localY * 256 + localZ * 16 + localX]`

### Biome Data (`biome_results/`, `gpu_biome_results/`)

- File: `chunk_{x}_{z}.bin`
- Size: 3072 bytes
- Format: `uint16_t[24 * 64]` (24 sections × 64 biome quarts)
- Layout: `biomeIds[sectionY * 64 + qy * 16 + qz * 4 + qx]`

## Usage

```bash
python compare.py <benchmark_dir>
```

## Output

- Console summary
- Detailed JSON report
- Optional visualization
