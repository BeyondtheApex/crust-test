#!/usr/bin/env python3
"""分析 IR 文件的節點類型 (Version 6 format)"""

import struct
import sys

NODE_TYPES = {
    0: "Constant",
    1: "YClampedGradient",
    2: "Noise",
    3: "BlendAlpha",
    4: "BlendOffset",
    5: "EndIsland",
    10: "Abs",
    11: "Square",
    12: "Cube",
    13: "HalfNegative",
    14: "QuarterNegative",
    15: "Squeeze",
    16: "Clamp",
    20: "Add",
    21: "Mul",
    22: "Min",
    23: "Max",
    30: "RangeChoice",
    31: "Spline",
    32: "ShiftedNoise",
    33: "Shift",
    34: "ShiftA",
    35: "ShiftB",
    36: "WeirdScaled",
    37: "BlendDensity",
    38: "BlendedNoise",
    40: "Interpolated",
    41: "FlatCache",
    42: "Cache2D",
    43: "CacheOnce",
    44: "CacheAllInCell",
    50: "Beardifier",
    51: "Reference",
    60: "FindTopSurface",
}


def analyze_ir(filepath):
    with open(filepath, "rb") as f:
        data = f.read()

    print(f"File: {filepath}")
    print(f"Size: {len(data)} bytes")

    # Parse extended header (112 bytes for Version 6)
    magic = data[0:4].decode("ascii")
    version = struct.unpack("<I", data[4:8])[0]  # 4 bytes version
    node_count = struct.unpack("<I", data[8:12])[0]
    noise_count = struct.unpack("<I", data[12:16])[0]
    spline_count = struct.unpack("<I", data[16:20])[0]
    total_spline_points = struct.unpack("<I", data[20:24])[0]
    root_idx = struct.unpack("<I", data[24:28])[0]
    noise_data_offset = struct.unpack("<I", data[28:32])[0]
    min_value = struct.unpack("<d", data[32:40])[0]
    max_value = struct.unpack("<d", data[40:48])[0]

    print(f"\nHeader (Version {version}):")
    print(f"  Magic: {magic}")
    print(f"  Nodes: {node_count}, Noises: {noise_count}, Splines: {spline_count}")
    print(f"  Root index: {root_idx}")
    print(f"  Value range: [{min_value:.4f}, {max_value:.4f}]")

    # Header is 112 bytes, node is 48 bytes
    HEADER_SIZE = 112
    NODE_SIZE = 48

    # Count node types
    type_counts = {}
    offset = HEADER_SIZE
    for i in range(node_count):
        if offset + NODE_SIZE > len(data):
            print(f"  Warning: premature end at node {i}")
            break
        node_type = data[offset]
        type_name = NODE_TYPES.get(node_type, f"Unknown({node_type})")
        type_counts[type_name] = type_counts.get(type_name, 0) + 1
        offset += NODE_SIZE

    print(f"\nNode type distribution:")
    for type_name, count in sorted(type_counts.items()):
        print(f"  {type_name}: {count}")

    # Check for important nodes
    has_interpolated = "Interpolated" in type_counts
    has_noise = "Noise" in type_counts
    has_range_choice = "RangeChoice" in type_counts

    print(f"\nKey features:")
    print(f"  Has Interpolated: {has_interpolated}")
    print(f"  Has Noise: {has_noise}")
    print(f"  Has RangeChoice: {has_range_choice}")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("Usage: python analyze_ir.py <ir_file.bin>")
        sys.exit(1)

    for filepath in sys.argv[1:]:
        analyze_ir(filepath)
        print("\n" + "=" * 60 + "\n")
